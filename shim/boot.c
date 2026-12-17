// SPDX-License-Identifier: GPL-2.0
/*
 * The shim's C part: picks the board's DTB and fills it in from the DTB
 * S-Boot hands over (at SBOOT_DTB in shim.S).
 *
 * dtb_select():
 *   the payload carries one DTB per board (dtbs.inc, made by the Makefile),
 *   which shim.S has copied to its slots; this returns the board's entry of
 *   dtb_table. The board is the model prefix of S-Boot's own version string
 *   in its bootargs, "androidboot.bootloader=G955FXXU..." (S-Boot sets that
 *   whichever DTB of the boot image it picked). The first DTB is the
 *   default.
 *
 * dtb_fill():
 *   - /chosen/samsung,sboot-mode: S-Boot's androidboot.mode ("charger"
 *     when a cable powered the phone on), "none", or "no-dtb";
 *   - /memory: the RAM banks S-Boot found (6 GB on the Note 8, 4 GB on the
 *     S8/S8+) into the slots of our memory node, unused ones size 0;
 *   - linux,initrd-start/-end: S-Boot's ramdisk, when the boot.img has a
 *     real one (boot images without a ramdisk carry a zero-filled dummy,
 *     which is left alone, so the kernel only uses its built-in initramfs).
 *
 * Runs with the MMU off: memory is Device memory, so no unaligned accesses
 * (-mstrict-align) and byte-wise big-endian reads.
 */

#define FDT_MAGIC	0xd00dfeed
#define FDT_BEGIN_NODE	1
#define FDT_END_NODE	2
#define FDT_PROP	3
#define FDT_NOP		4

#define MAX_BANKS	8

typedef unsigned char u8;
typedef unsigned int u32;
typedef unsigned long u64;

/* start and end: offsets from dtb_table (the shim is not run where linked) */
struct dtb_entry {
	char key[8];
	long start, end;
};

/* dtbs.inc: one entry per board, the default first, then an empty key */
extern const struct dtb_entry dtb_table[];

/* GCC zeroes the larger structs with memset(); byte-wise, as -mstrict-align */
void *memset(void *d, int c, unsigned long n)
{
	volatile u8 *p = d;

	while (n--)
		*p++ = c;
	return d;
}

static u32 be32(const volatile u8 *p)
{
	return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

static u32 slen(const volatile u8 *s)
{
	u32 n = 0;

	while (s[n])
		n++;
	return n;
}

/* does @s start with @prefix */
static int starts(const volatile u8 *s, const char *prefix)
{
	while (*prefix)
		if (*s++ != (u8)*prefix++)
			return 0;
	return 1;
}

static int streq(const volatile u8 *a, const char *b)
{
	return starts(a, b) && !a[slen((const volatile u8 *)b)];
}

/* the text after @key in the @len bytes at @p, or 0 */
static const volatile u8 *find(const volatile u8 *p, u32 len, const char *key)
{
	u32 klen = slen((const volatile u8 *)key), i;

	for (i = 0; i + klen <= len; i++)
		if (starts(p + i, key))
			return p + i + klen;
	return 0;
}

static int fdt_ok(const volatile u8 *fdt)
{
	return be32(fdt) == FDT_MAGIC;
}

/*
 * Walk the structure block: calls @fn for every property with the depth
 * and name of its node; stops when @fn returns non-zero.
 */
typedef int (*prop_fn)(void *ctx, int depth, const volatile u8 *node,
		       const volatile u8 *name, volatile u8 *val, u32 len);

static void fdt_walk(volatile u8 *fdt, prop_fn fn, void *ctx)
{
	volatile u8 *p = fdt + be32(fdt + 8);		/* off_dt_struct */
	const volatile u8 *strings = fdt + be32(fdt + 12);
	const volatile u8 *node[4] = { 0 };
	int depth = 0;

	for (;;) {
		u32 tag = be32(p), plen;

		p += 4;
		switch (tag) {
		case FDT_BEGIN_NODE:
			depth++;
			if (depth < 4)
				node[depth] = p;
			p += (slen(p) + 4) & ~3u;
			break;
		case FDT_END_NODE:
			depth--;
			break;
		case FDT_PROP:
			plen = be32(p);
			if (depth > 0 && depth < 4 &&
			    fn(ctx, depth, node[depth], strings + be32(p + 4),
			       p + 8, plen))
				return;
			p += 8 + ((plen + 3) & ~3u);
			break;
		case FDT_NOP:
			break;
		default:	/* FDT_END or garbage */
			return;
		}
	}
}

/* everything the shim needs from one DTB, found in a single walk */
struct dtb_info {
	u32 acells, scells;		/* of the root node */
	volatile u8 *bootargs, *istart, *iend, *mode, *mem;
	u32 bootargs_len, istart_len, iend_len, mode_len, mem_len;
	u32 nbanks;			/* MAX_BANKS + 1: too many */
	u64 base[MAX_BANKS], size[MAX_BANKS];
};

static int is_memory(const volatile u8 *node)
{
	return streq(node, "memory") || starts(node, "memory@");
}

static u64 read_cells(const volatile u8 *v, u32 cells)
{
	return cells == 2 ? (u64)be32(v) << 32 | be32(v + 4) : be32(v);
}

static void write_cells(volatile u8 *v, u32 cells, u64 val)
{
	u32 i, len = 4 * cells;

	for (i = 0; i < len; i++)
		v[i] = val >> (8 * (len - 1 - i));
}

static void add_banks(struct dtb_info *in, const volatile u8 *val, u32 len)
{
	u32 entry = 4 * (in->acells + in->scells), off;
	u64 size;

	if (in->acells < 1 || in->acells > 2 || in->scells < 1 ||
	    in->scells > 2)
		return;
	for (off = 0; off + entry <= len; off += entry) {
		size = read_cells(val + off + 4 * in->acells, in->scells);
		if (!size)
			continue;
		if (in->nbanks >= MAX_BANKS) {
			in->nbanks = MAX_BANKS + 1;
			return;
		}
		in->base[in->nbanks] = read_cells(val + off, in->acells);
		in->size[in->nbanks] = size;
		in->nbanks++;
	}
}

/* the root's properties come before its subnodes, so the cells are known */
static int info_fn(void *c, int depth, const volatile u8 *node,
		   const volatile u8 *name, volatile u8 *val, u32 len)
{
	struct dtb_info *in = c;

	if (depth == 1) {
		if (len == 4 && streq(name, "#address-cells"))
			in->acells = be32(val);
		else if (len == 4 && streq(name, "#size-cells"))
			in->scells = be32(val);
	} else if (depth == 2 && streq(node, "chosen")) {
		if (streq(name, "bootargs")) {
			in->bootargs = val;
			in->bootargs_len = len;
		} else if (streq(name, "linux,initrd-start")) {
			in->istart = val;
			in->istart_len = len;
		} else if (streq(name, "linux,initrd-end")) {
			in->iend = val;
			in->iend_len = len;
		} else if (streq(name, "samsung,sboot-mode")) {
			in->mode = val;
			in->mode_len = len;
		}
	} else if (depth == 2 && is_memory(node) && streq(name, "reg")) {
		if (!in->mem) {
			in->mem = val;
			in->mem_len = len;
		}
		add_banks(in, val, len);
	}
	return 0;
}

static void dtb_info(volatile u8 *fdt, struct dtb_info *in)
{
	memset(in, 0, sizeof(*in));
	in->acells = 2;
	in->scells = 1;
	if (fdt_ok(fdt))
		fdt_walk(fdt, info_fn, in);
}

static const struct dtb_entry *pick_board(struct dtb_info *sb)
{
	const struct dtb_entry *e;
	const volatile u8 *ver;

	ver = sb->bootargs ? find(sb->bootargs, sb->bootargs_len,
				  "androidboot.bootloader=") : 0;
	if (ver)
		for (e = dtb_table; e->key[0]; e++)
			if (starts(ver, e->key))
				return e;
	return dtb_table;
}

static void set_mode(struct dtb_info *our, struct dtb_info *sb, int sboot_ok)
{
	const volatile u8 *mode = (const volatile u8 *)"none";
	const volatile u8 *m;
	u32 i;

	if (!our->mode || !our->mode_len)
		return;
	if (!sboot_ok) {
		mode = (const volatile u8 *)"no-dtb";
	} else if (sb->bootargs) {
		m = find(sb->bootargs, sb->bootargs_len, "androidboot.mode=");
		if (m)
			mode = m;
	}

	/* up to a space or NUL, then a NUL */
	for (i = 0; i < our->mode_len - 1 && mode[i] > ' '; i++)
		our->mode[i] = mode[i];
	our->mode[i] = 0;
}

static void set_memory(struct dtb_info *our, struct dtb_info *sb)
{
	u32 entry = 4 * (our->acells + our->scells), i;

	if (!sb->nbanks || sb->nbanks > MAX_BANKS || !our->mem ||
	    sb->nbanks * entry > our->mem_len)
		return;		/* keep the default layout */

	for (i = 0; i < our->mem_len / entry; i++) {
		write_cells(our->mem + i * entry, our->acells,
			    i < sb->nbanks ? sb->base[i] : 0);
		write_cells(our->mem + i * entry + 4 * our->acells,
			    our->scells, i < sb->nbanks ? sb->size[i] : 0);
	}
}

static void set_initrd(struct dtb_info *our, struct dtb_info *sb)
{
	u64 start, end;

	if (!sb->istart || !sb->iend || !our->istart || !our->iend ||
	    our->istart_len != 8 || our->iend_len != 8 ||
	    (sb->istart_len != 4 && sb->istart_len != 8) ||
	    (sb->iend_len != 4 && sb->iend_len != 8))
		return;

	start = read_cells(sb->istart, sb->istart_len / 4);
	end = read_cells(sb->iend, sb->iend_len / 4);
	/* no ramdisk, or the zero-filled dummy */
	if (end <= start || !*(volatile u8 *)start)
		return;

	write_cells(our->istart, 2, start);
	write_cells(our->iend, 2, end);
}

/* S-Boot's DTB: the x0 it entered the shim with, if that holds one */
volatile u8 *sboot_dtb(u64 x0, u64 fallback)
{
	if (x0 >= 0x80000000ULL && x0 < 0x100000000ULL && !(x0 & 7) &&
	    fdt_ok((const volatile u8 *)x0))
		return (volatile u8 *)x0;
	return (volatile u8 *)fallback;
}

/* the dtb_table entry of the board S-Boot was built for */
const struct dtb_entry *dtb_select(volatile u8 *sboot)
{
	struct dtb_info sb;

	dtb_info(sboot, &sb);
	return pick_board(&sb);
}

/* fill in our DTB at @ours from S-Boot's */
void dtb_fill(volatile u8 *ours, volatile u8 *sboot)
{
	struct dtb_info sb, our;

	dtb_info(sboot, &sb);
	dtb_info(ours, &our);
	set_mode(&our, &sb, fdt_ok(sboot));
	set_memory(&our, &sb);
	set_initrd(&our, &sb);
}

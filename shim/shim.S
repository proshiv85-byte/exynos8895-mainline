/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Minimal boot shim for the Samsung Galaxy S8, S8+ and Note 8 (Exynos 8895).
 *
 * S-Boot copies the boot.img "kernel" to RAM and jumps to it with the MMU
 * off. A mainline arm64 Image must sit on a 2 MiB boundary, so this shim
 * is what S-Boot loads; it carries the real Image and one DTB per board.
 * S-Boot runs it at 0x800c0000 on the S8+, not at 0x80080000 where it is
 * linked: the shim has to be position independent (PC-relative addressing
 * only; dtb_table holds offsets). It:
 *
 *   1. sets the DECON-F HW/SW trigger control so the bootloader framebuffer
 *      (simple-framebuffer at 0xcc000000) keeps being scanned out,
 *   2. optionally (DEV_RECOVERY) presets the Samsung reboot reason to
 *      "recovery", so any reset of the new kernel lands in TWRP,
 *   3. copies each DTB to its slot at DTB_DEST,
 *   4. copies the Image to IMAGE_DEST (with LZ4_IMAGE, the Image is
 *      LZ4-compressed: moved to LZ4_SCRATCH first, then decompressed to
 *      IMAGE_DEST by lz4.c),
 *   5. picks the DTB of the board S-Boot was built for (dtb_select() in
 *      boot.c) and fills it in from the one S-Boot hands over at
 *      SBOOT_DTB (dtb_fill()): the boot mode for the initramfs, the RAM
 *      banks, S-Boot's ramdisk,
 *   6. enters the kernel per Documentation/arch/arm64/booting.rst.
 *
 * The rest of S-Boot's DTB (a vendor 4.4 one) is ignored.
 */

#define IMAGE_DEST		0x80200000
#define DTB_DEST		0x8b000000
/* above the decompressed Image and its BSS, below S-Boot's ramdisk */
#define LZ4_SCRATCH		0x84000000

#define DECON_F_HW_SW_TRIG	0x12860070
#define DECON_TRIG_VAL		0x1281

#define PMU_INFORM2		0x16480808
#define PMU_INFORM3		0x1648080c
#define SEC_POWER_RESET		0x12345678
#define SEC_REASON_RECOVERY	0x12345674
#define SEC_WATCHDOG_MAGIC	0xac9e		/* INFORM2: S-Boot treats the reset as a crash */

#define SBOOT_DTB		0x8a000000
/* the DTBs' slots at DTB_DEST, room for 4 */
#define DTB_SLOT_SHIFT		18
#define DTB_SLOT		(1 << DTB_SLOT_SHIFT)
#define DTB_MAX			(4 * DTB_SLOT)

	.text
	.globl	_head
_head:
	/* arm64 Image header, so S-Boot treats us like any other kernel */
	b	start			/* code0 */
	.long	0			/* code1 */
	.quad	0x80000			/* text_offset */
	.quad	_end - _head		/* image_size */
	.quad	0xa			/* flags: LE, 4K pages */
	.quad	0, 0, 0			/* res2-res4 */
	.ascii	"ARM\x64"		/* magic */
	.long	0			/* res5 */

start:
	mov	x20, x0			/* S-Boot's DTB pointer, per the arm64 boot protocol */
	/* a stack for boot.c, inside the shim below IMAGE_DEST */
	adrp	x4, stack_top
	add	x4, x4, :lo12:stack_top
	mov	sp, x4

	ldr	x4, =DECON_F_HW_SW_TRIG
	ldr	w5, =DECON_TRIG_VAL
	str	w5, [x4]

#ifdef UPLOAD_ON_CRASH
	/*
	 * A clean reboot rewrites INFORM2 (reboot-mode-inform2 in the DT);
	 * any other reset finds this and S-Boot enters upload mode.
	 */
	ldr	x4, =PMU_INFORM2
	ldr	w5, =SEC_WATCHDOG_MAGIC
	str	w5, [x4]
#endif

#ifdef DEV_RECOVERY
#ifndef UPLOAD_ON_CRASH
	ldr	x4, =PMU_INFORM2
	ldr	w5, =SEC_POWER_RESET
	str	w5, [x4]
#endif
	ldr	x4, =PMU_INFORM3
	ldr	w5, =SEC_REASON_RECOVERY
	str	w5, [x4]
#endif

	/*
	 * Every DTB -> its slot at DTB_DEST + n * DTB_SLOT, before the Image
	 * copy can overwrite the payload; afterwards they are only patched in
	 * place.
	 */
	adrp	x9, dtb_table
	add	x9, x9, :lo12:dtb_table
	mov	x11, x9
	ldr	x6, =DTB_DEST
1:	ldp	x4, x5, [x9, #8]	/* offsets from dtb_table */
	cbz	x4, 3f
	add	x4, x4, x11
	add	x5, x5, x11
	mov	x10, x6
2:	ldp	x7, x8, [x4], #16
	stp	x7, x8, [x10], #16
	cmp	x4, x5
	b.lo	2b
	add	x6, x6, #DTB_SLOT
	add	x9, x9, #24
	b	1b
3:

#ifdef LZ4_IMAGE
	/* compressed Image -> LZ4_SCRATCH (disjoint, forward copy) */
	adrp	x4, image_start
	add	x4, x4, :lo12:image_start
	adrp	x5, image_end
	add	x5, x5, :lo12:image_end
	ldr	x6, =LZ4_SCRATCH
2:	ldp	x7, x8, [x4], #16
	stp	x7, x8, [x6], #16
	cmp	x4, x5
	b.lo	2b

	/* lz4_unpack(LZ4_SCRATCH, length, IMAGE_DEST); hang if not LZ4 */
	adrp	x4, image_start
	add	x4, x4, :lo12:image_start
	sub	x1, x5, x4
	ldr	x0, =LZ4_SCRATCH
	ldr	x2, =IMAGE_DEST
	bl	lz4_unpack
5:	cbz	x0, 5b
#else
	/*
	 * Image -> IMAGE_DEST.  The destination lies above the source and
	 * the two may overlap, so copy backwards.
	 */
	adrp	x4, image_start
	add	x4, x4, :lo12:image_start
	adrp	x5, image_end
	add	x5, x5, :lo12:image_end
	ldr	x6, =IMAGE_DEST
	sub	x7, x5, x4
	add	x6, x6, x7
2:	ldp	x7, x8, [x5, #-16]!
	stp	x7, x8, [x6, #-16]!
	cmp	x5, x4
	b.hi	2b
#endif

	/* S-Boot's DTB: x0 at entry if it holds one, else SBOOT_DTB: x20 */
	mov	x0, x20
	ldr	x1, =SBOOT_DTB
	bl	sboot_dtb
	mov	x20, x0

	/* the slot of the board's DTB (dtb_select() in boot.c): x19 */
	bl	dtb_select
	adrp	x1, dtb_table
	add	x1, x1, :lo12:dtb_table
	sub	x0, x0, x1
	mov	x1, #24
	udiv	x0, x0, x1
	ldr	x19, =DTB_DEST
	add	x19, x19, x0, lsl #DTB_SLOT_SHIFT

	/* filled in from S-Boot's */
	mov	x0, x19
	mov	x1, x20
	bl	dtb_fill

	/*
	 * The Image and the DTB were written with the MMU off, straight to
	 * memory: drop any lines that came back into the D-cache for them,
	 * or the kernel reads those once it turns its caches on.
	 */
	ldr	x0, =IMAGE_DEST
	adrp	x1, image_end
	add	x1, x1, :lo12:image_end
	adrp	x2, image_start
	add	x2, x2, :lo12:image_start
	sub	x1, x1, x2
	add	x1, x1, x0
	bl	dcache_inval
	ldr	x0, =DTB_DEST
	ldr	x1, =(DTB_DEST + DTB_MAX)
	bl	dcache_inval

	/* The copied code must not be fetched through stale I-cache lines */
	dsb	sy
	ic	iallu
	dsb	sy
	isb

	mov	x0, x19
	mov	x1, xzr
	mov	x2, xzr
	mov	x3, xzr
	ldr	x4, =IMAGE_DEST
	br	x4

/* invalidate the D-cache lines of [x0, x1) to the PoC; uses x2-x4 */
dcache_inval:
	mrs	x3, ctr_el0
	ubfx	x3, x3, #16, #4		/* DminLine: log2(words) */
	mov	x2, #4
	lsl	x2, x2, x3		/* line size in bytes */
	sub	x4, x2, #1
	bic	x0, x0, x4
1:	dc	ivac, x0
	add	x0, x0, x2
	cmp	x0, x1
	b.lo	1b
	dsb	sy
	ret

	.ltorg

	.balign	16
stack:
	.space	4096
stack_top:

	/* the payload goes after all code, boot.c included: the DTBs and their
	 * table (made by the Makefile), then the Image */
#include "dtbs.inc"

	.balign	4096
image_start:
	.incbin	IMAGE_PATH
	.balign	16
image_end:
_end:

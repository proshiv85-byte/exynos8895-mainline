/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The companion chip (S5C73C3) as the 3A library sees it: it computes the focus
 * statistics (contrast and phase) from the sensor's data and raises an
 * interrupt per frame, the library then reads them over SPI. Windows and
 * filters are registers, over I2C. The image path is s5c73c3.c's.
 */
#include <linux/i2c.h>
#include <linux/spi/spi.h>
#include <linux/debugfs.h>
#include <linux/vmalloc.h>
#include <linux/crc32.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/unaligned.h>
#include "c3_regs.h"

#define C3_MAGIC		0x9FEDCBA8
#define C3_NUM_AF		ARRAY_SIZE(c3_af_regs)
#define C3_REG_PAF_BYPASS	0x0be4
#define C3_REG_CAF_BYPASS	0x0c2e
#define C3_REG_CHANGE_CONFIG	0x6802
#define C3_REG_STAT_HI		0x642c	/* read address of the data port */
#define C3_REG_STAT_LO		0x642e
#define C3_REG_DATA_PORT	0x6f12
#define C3_STAT_ADDR		0x2001fa00
#define C3_STAT_MAX		(2336 + 8)
#define C3_STAT_MIN		8
#define C3_SPI_CHUNK		32	/* fits the controller's FIFO */

struct c3_af { u32 *set, *update; u32 size; bool every_frame, burst; };
struct c3_stat { u8 *data; u32 size; bool crc_ok, valid; u32 position; };
struct c3_block { u32 update, on, mode; };
struct c3_change { u32 delay; };
struct c3_regs { u16 page, *addr, *buf, n; };
struct c3_ae { struct { u32 lines, fine, again, dgain, c3_dgain; } l, s; };	/* long, short */

struct c3_itf {
	u32 magic;
	int (*set_af)(struct c3_itf *itf, struct c3_af *p);
	int (*enable_block)(struct c3_itf *itf, struct c3_block *p);
	int (*set_lsc_3aa)(struct c3_itf *itf, void *p);
	int (*set_wdr_ae)(struct c3_itf *itf, void *p);
	int (*set_motion)(struct c3_itf *itf, void *p);
	int (*set_bypass)(struct c3_itf *itf, void *p);
	int (*set_seamless_mode)(struct c3_itf *itf, void *p);
	int (*set_drc)(struct c3_itf *itf, void *p);
	int (*set_ir)(struct c3_itf *itf, void *p);
	int (*set_roi)(struct c3_itf *itf, void *p);
	int (*set_power_mode)(struct c3_itf *itf, void *p);
	int (*change_config)(struct c3_itf *itf, struct c3_change *p);
	int (*read_af_stat)(struct c3_itf *itf, struct c3_stat *p);
	int (*read_af_reg)(struct c3_itf *itf, struct c3_regs *p);
	int (*get_ae_gains)(struct c3_itf *itf, u32 **p);
	int (*set_hist_roi)(struct c3_itf *itf, void *p);
};

static int pdaf = 1;	/* 0: own contrast focus, 1: contrast statistics, 2: and phase */
module_param(pdaf, int, 0644);
static bool c3_use = true;	/* focus with the companion's statistics, not the ISP's */
module_param(c3_use, bool, 0644);

static struct {
	struct spi_device *spi;
	struct i2c_adapter *i2c;
	u16 addr;
	int irq;
	int (*handler)(void);
	struct mutex lock;
	bool on;		/* streaming: takes writes */
	u32 set[C3_NUM_AF];	/* the library sends changes only: kept for a restart */
	bool have[C3_NUM_AF];
	u8 stat[4][C3_STAT_MAX + 8] __aligned(8);
	u32 n_stat, n_irq, n_bad, n_af, last_size, last_frame;
	int n_log;
	struct cam *cam;	/* whose lens follows the statistics */
	u32 sharp;
	struct c3_ae ae[4];
} c3;

/* test: the statistics of the first frames with the lens position */
#define C3_LOG_N	300
#define C3_LOG_REC	2400
static struct debugfs_blob_wrapper c3_log, c3_regdump;

static void c3_curve_reset(void);

static int c3_i2c(const u8 *buf, int len)
{
	struct i2c_msg m = { .addr = c3.addr, .len = len, .buf = (u8 *)buf };
	int ret = i2c_transfer(c3.i2c, &m, 1);

	return ret == 1 ? 0 : ret < 0 ? ret : -EIO;
}

static int c3_write(u16 reg, u16 val)
{
	u8 b[4] = { reg >> 8, reg, val >> 8, val };

	return c3_i2c(b, 4);
}

/* what is marked, in as few transfers as the register map allows */
static int c3_send_af(const bool *mark)
{
	u8 b[2 + 2 * 32];
	int i, n, ret = 0;

	for (i = 0; i < C3_NUM_AF && !ret; i += n ?: 1) {
		for (n = 0; i + n < C3_NUM_AF && n < 32 && mark[i + n] &&
		     c3_af_regs[i + n] == c3_af_regs[i] + 2 * n; n++) {
			b[2 + 2 * n] = c3.set[i + n] >> 8;
			b[3 + 2 * n] = c3.set[i + n];
		}
		if (!n)
			continue;
		b[0] = c3_af_regs[i] >> 8;
		b[1] = c3_af_regs[i];
		ret = c3_i2c(b, 2 + 2 * n);
	}
	return ret ?: c3_write(C3_REG_CHANGE_CONFIG, 1);
}

static int c3_set_af(struct c3_itf *itf, struct c3_af *p)
{
	static bool mark[C3_NUM_AF];
	int i, n = 0, ret = 0;

	if (show_af && p->size == C3_NUM_AF)
		for (i = 0; i < C3_NUM_AF; i++)
			if (p->update[i])
				pr_info("isp-m2m: set_af %u: %d %x = %u\n", c3.n_af, i,
					c3_af_regs[i], p->set[i]);
	mutex_lock(&c3.lock);
	for (i = 0; i < C3_NUM_AF; i++) {
		mark[i] = p->update[i] == 1 &&
			  (p->every_frame || !c3.have[i] || c3.set[i] != p->set[i]);
		if (!mark[i])
			continue;
		c3.set[i] = p->set[i];
		c3.have[i] = true;
		n++;
	}
	if (n && c3.on) {
		ret = c3_send_af(mark);
		c3_curve_reset();
	}
	c3.n_af++;
	mutex_unlock(&c3.lock);
	if (verbose || ret)
		pr_info("isp-m2m: companion: set_af %d of %u registers: %d\n", n, p->size, ret);
	return ret;
}

/* the companion stops with the sensor and forgets everything */
static void c3_start(void)
{
	int ret;

	if (!c3.spi || !pdaf)
		return;
	mutex_lock(&c3.lock);
	c3.on = true;
	ret = c3_write(C3_REG_CAF_BYPASS, 0) ?: c3_write(C3_REG_PAF_BYPASS, pdaf < 2) ?:
	      c3_send_af(c3.have);
	mutex_unlock(&c3.lock);
	c3.n_irq = c3.n_bad = c3.n_stat = c3.n_log = 0;
	pr_info("isp-m2m: companion: statistics on: %d\n", ret);
}

static void c3_stop(void)
{
	mutex_lock(&c3.lock);
	c3.on = false;
	mutex_unlock(&c3.lock);
	if (c3.irq)
		synchronize_irq(c3.irq);
}

static int c3_spi_write(u16 reg, u16 val)
{
	u8 b[5] = { 0x02, reg >> 8, reg, val >> 8, val };

	return spi_write(c3.spi, b, 5);
}

static int c3_spi_read(u8 *buf, int len)
{
	static const u8 cmd[4] = { 0x03, C3_REG_DATA_PORT >> 8, C3_REG_DATA_PORT & 0xff, 0xff };
	int n, ret = 0;

	for (; len > 0 && !ret; len -= n, buf += n) {
		n = min(len, C3_SPI_CHUNK);
		ret = spi_write_then_read(c3.spi, cmd, 4, buf, n);
	}
	return ret;
}

static u32 c3_lens(void);

/* the first window's contrast over the lens positions of a scan */
#define C3_CURVE_N	64
static struct {
	u32 last;		/* of the frame that was just read, 0 if bad */
	int skip, n;
	u32 pos[C3_CURVE_N], val[C3_CURVE_N];
} c3_curve;

static void c3_curve_add(u32 pos)
{
	int n = c3_curve.n;

	if (c3_curve.skip) {
		c3_curve.skip--;
		return;
	}
	if (!c3_curve.last || n >= C3_CURVE_N)
		return;
	c3_curve.pos[n] = pos;
	c3_curve.val[n] = c3_curve.last;
	c3_curve.n = n + 1;
}

static void c3_curve_reset(void)
{
	c3_curve.skip = 2;	/* new windows take that long */
	c3_curve.n = 0;
}

/* the middle of what is nearly as good as the best, or -1 without a clear peak */
static int c3_curve_peak(void)
{
	u32 lo = U32_MAX, hi = 0, sum = 0;
	int i, k = 0, n = min(READ_ONCE(c3_curve.n), C3_CURVE_N);

	for (i = 0; i < n; i++) {
		lo = min(lo, c3_curve.val[i]);
		hi = max(hi, c3_curve.val[i]);
	}
	if (n < 8 || (u64)hi * 4 < (u64)lo * 5)
		return -1;
	for (i = 0; i < n; i++)
		if (c3_curve.val[i] >= hi - (hi - lo) / 16) {
			sum += c3_curve.pos[i];
			k++;
		}
	return sum / k;
}

static int c3_read_af_stat(struct c3_itf *itf, struct c3_stat *p)
{
	u8 *d = c3.stat[c3.n_stat++ % 4], head[4];
	u32 size, crc;
	int ret;

	memset(d, 0, C3_STAT_MAX + 8);
	p->data = d;
	p->size = 0;
	p->crc_ok = false;
	p->valid = true;
	p->position = SENSOR_POSITION_REAR;

	ret = c3_spi_write(C3_REG_STAT_HI, C3_STAT_ADDR >> 16) ?:
	      c3_spi_write(C3_REG_STAT_LO, C3_STAT_ADDR & 0xffff) ?: c3_spi_read(head, 4);
	size = get_unaligned_be32(head);
	c3.last_size = size;
	p->size = size;
	if (ret || size > C3_STAT_MAX || size < C3_STAT_MIN) {
		c3.n_bad++;
		pr_err_ratelimited("isp-m2m: companion: statistics: %d, size %x\n", ret, size);
		return 0;
	}
	ret = c3_spi_read(d, size + 4);
	crc = ~crc32_le(crc32_le(~0, head, 4), d, size);
	p->crc_ok = !ret && crc == get_unaligned_be32(d + size);
	c3.last_frame = get_unaligned_be32(d + size - 8);
	c3_curve.last = p->crc_ok ? get_unaligned_le32(d) : 0;
	if (!p->crc_ok) {
		c3.n_bad++;
		pr_err_ratelimited("isp-m2m: companion: statistics: %d, crc %x, not %x\n", ret,
				   get_unaligned_be32(d + size), crc);
	}
	if (c3_log.data && c3.n_log < C3_LOG_N) {
		u8 *l = c3_log.data + c3.n_log++ * C3_LOG_REC;

		*(u32 *)l = c3.last_frame;
		*(u32 *)(l + 4) = c3.cam ? c3_lens() : 0;
		*(u32 *)(l + 8) = size;
		*(u32 *)(l + 12) = c3.sharp;
		memcpy(l + 16, d, size);
	}
	if (verbose || c3.n_stat == 30)
		pr_info("isp-m2m: companion: frame %u: %u bytes, crc %s: %16ph\n", c3.last_frame,
			size, p->crc_ok ? "ok" : "bad", d);
	return 0;
}

static int c3_enable_block(struct c3_itf *itf, struct c3_block *p)
{
	pr_info_once("isp-m2m: companion: enable_block %x %x %x\n", p->update, p->on, p->mode);
	return 0;
}

static int c3_change_config(struct c3_itf *itf, struct c3_change *p)
{
	int ret = 0;

	mutex_lock(&c3.lock);
	if (c3.on)
		ret = c3_write(C3_REG_CHANGE_CONFIG, p->delay);
	mutex_unlock(&c3.lock);
	return ret;
}

/* as the vendor: the gains are not told */
static int c3_get_ae_gains(struct c3_itf *itf, u32 **p) { *p = (u32 *)c3.ae; return 0; }

static void c3_exposure(u32 lines)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(c3.ae); i++) {
		c3.ae[i].l.lines = c3.ae[i].s.lines = lines;
		c3.ae[i].l.again = c3.ae[i].s.again = 1000;
		c3.ae[i].l.dgain = c3.ae[i].s.dgain = 1000;
	}
}

#define C3_NOP(n) static int c3_##n(struct c3_itf *itf, void *p)			\
{ if (verbose) pr_info_once("isp-m2m: companion: " #n "\n"); return 0; }
C3_NOP(set_lsc_3aa) C3_NOP(set_wdr_ae) C3_NOP(set_motion) C3_NOP(set_bypass)
C3_NOP(set_seamless) C3_NOP(set_drc) C3_NOP(set_ir) C3_NOP(set_roi)
C3_NOP(set_power) C3_NOP(set_hist_roi)
static int c3_read_af_reg(struct c3_itf *itf, struct c3_regs *p) { memset(p->buf, 0, 2 * p->n); return 0; }

static struct c3_itf c3_itf = {
	.magic = C3_MAGIC, .set_af = c3_set_af, .enable_block = c3_enable_block,
	.set_lsc_3aa = c3_set_lsc_3aa, .set_wdr_ae = c3_set_wdr_ae, .set_motion = c3_set_motion,
	.set_bypass = c3_set_bypass, .set_seamless_mode = c3_set_seamless, .set_drc = c3_set_drc,
	.set_ir = c3_set_ir, .set_roi = c3_set_roi, .set_power_mode = c3_set_power,
	.change_config = c3_change_config, .read_af_stat = c3_read_af_stat,
	.read_af_reg = c3_read_af_reg, .get_ae_gains = c3_get_ae_gains,
	.set_hist_roi = c3_set_hist_roi,
};

/* statistics of a frame are ready; the handler reads them over SPI */
static void c3_frame(bool end);

static irqreturn_t c3_isr(int irq, void *data)
{
	int (*h)(void) = READ_ONCE(c3.handler);

	c3.n_irq++;
	if (h && c3.on) {
		c3_frame(false);
		LIB(h());
		c3_frame(true);
	}
	return IRQ_HANDLED;
}

struct general_intr { int irq, id; int (*func)(void); };

static int os_register_general_intr(struct general_intr info)
{
	pr_info("isp-m2m: companion: statistics handler %d\n", info.id);
	WRITE_ONCE(c3.handler, info.func);
	return 0;
}

static int os_unregister_general_intr(struct general_intr info)
{
	WRITE_ONCE(c3.handler, NULL);
	return 0;
}

static void c3_exit(void)
{
	if (c3.irq) {
		free_irq(c3.irq, &c3);
		irq_dispose_mapping(c3.irq);
		c3.irq = 0;
	}
	if (c3.i2c)
		i2c_put_adapter(c3.i2c);
	if (c3.spi)
		put_device(&c3.spi->dev);
	c3.i2c = NULL;
	c3.spi = NULL;
}

static int c3_init(void)
{
	struct device_node *np = of_find_compatible_node(NULL, NULL, "samsung,s5c73c3");
	struct irq_fwspec f = { .param_count = 2, .param = { 0, IRQ_TYPE_EDGE_RISING } };
	struct of_phandle_args bus;
	struct device_node *gpio;
	struct device *dev;
	int ret;

	mutex_init(&c3.lock);
	if (!np)
		return -ENODEV;
	dev = bus_find_device_by_of_node(&spi_bus_type, np);
	ret = of_parse_phandle_with_fixed_args(np, "samsung,i2c-bus", 1, 0, &bus);
	of_node_put(np);
	if (!dev || ret) {
		put_device(dev);
		return ret ?: -ENODEV;
	}
	c3.spi = to_spi_device(dev);
	c3.addr = bus.args[0];
	c3.i2c = of_get_i2c_adapter_by_node(bus.np);
	of_node_put(bus.np);
	gpio = of_find_node_by_name(NULL, "gpc0-gpio-bank");
	if (!c3.i2c || !gpio) {
		of_node_put(gpio);
		ret = -ENODEV;
		goto err;
	}
	f.fwnode = of_fwnode_handle(gpio);
	c3.irq = irq_create_fwspec_mapping(&f);
	of_node_put(gpio);
	ret = c3.irq ? request_threaded_irq(c3.irq, NULL, c3_isr,
					    IRQF_TRIGGER_RISING | IRQF_ONESHOT,
					    "isp-companion", &c3) : -ENXIO;
	if (!ret)
		return 0;
	c3.irq = 0;
err:
	c3_exit();
	return ret;
}

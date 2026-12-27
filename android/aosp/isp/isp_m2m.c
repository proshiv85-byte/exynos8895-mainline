// SPDX-License-Identifier: GPL-2.0
/*
 * Exynos 8895 ISP as a V4L2 memory-to-memory device: Bayer frames of the camera
 * in, NV12 out. 3AA (Bayer DMA in, statistics) -> memory -> ISPHQ -> MCSC
 * (crop, scale, NV12), run by Samsung's FIMC-IS libraries (DDK + RTA). Their
 * 3A sets exposure, gain and focus of the sensor the frames come from.
 */
#include <asm/simd.h>
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/dma-buf.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/genalloc.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irqdomain.h>
#include <linux/kernel_read_file.h>
#include <linux/kprobes.h>
#include <linux/kthread.h>
#include <linux/mfd/syscon.h>
#include <linux/mm.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/module.h>
#include <linux/mtd/mtd.h>
#include <linux/mutex.h>
#include <linux/random.h>
#include <linux/regmap.h>
#include <linux/sched/clock.h>
#include <linux/semaphore.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/timer.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>
#include <asm/cacheflush.h>
#include <asm/neon.h>
#include <asm/tlbflush.h>
#include <media/media-device.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-mem2mem.h>
#include <media/v4l2-subdev.h>
#include <media/videobuf2-dma-contig.h>
#include <media/videobuf2-vmalloc.h>

#include "fimc-is-metadata.h"
#include "fimc-is-param.h"
#include "ddk.h"
#include "sensor_itf.h"
#include "mcsc/fimc-is-hw.h"

/* the library reads the word before a callback: see isp_run.c */
asm(".text\n.balign 64\nisp_m2m_text_pad:\n.rept 16\nnop\n.endr\n");

#define LIB_START	0xffffff80fa000000UL	/* VRA lib; DDK at +512K */
#define LIB_MAP_SIZE	(SZ_512K + SZ_4M + SZ_1M + SZ_2M)	/* VRA + DDK + RTA */
#define DDK_ADDR	(LIB_START + SZ_512K)
#define RTA_ADDR	(DDK_ADDR + SZ_4M)
#define DDK_GET_FUNC	(DDK_ADDR + 0x80)
#define CHAIN		1	/* 3AA + ISPHQ */
#define IDLE_CAM	630000000UL	/* as exynos8895-csis leaves them */
#define IDLE_INTCAM	640000000UL	/* as exynos8895-csis leaves them */

static char *fw = "/vendor/firmware";
module_param(fw, charp, 0444);
static int verbose;
module_param(verbose, int, 0644);
static int af = 1;
module_param(af, int, 0644);
static int ae = 1;	/* let the 3A set the sensor */
module_param(ae, int, 0644);
static uint max_exp_us = 66000;
module_param(max_exp_us, uint, 0644);

static int gap_ms;	/* test: pause before each frame */
module_param(gap_ms, int, 0644);
static int file_cam;	/* test: whose tuning frames from a file get */
module_param(file_cam, int, 0644);
static int skip_isp;	/* test: 3AA only */
module_param(skip_isp, int, 0644);

static int show_af;
module_param(show_af, int, 0644);

#include "isp_os.h"

#define STEP(name, expr)						\
({									\
	long __ret;							\
	__ret = LIB(expr);						\
	if (verbose || __ret)						\
		pr_info("isp-m2m: %s = %ld\n", name, __ret);		\
	__ret;								\
})

/* ---- cameras ------------------------------------------------------------ */

struct ae_set { u64 t; u32 exp, again, dgain; };

/* contrast autofocus, in the lens driver's positions */
struct own_af {
	enum { AF_SETTLE, AF_COARSE, AF_FINE, AF_HOLD } state;
	int pan, macro;		/* calibrated: far and near end */
	int pos, end, step, best_pos;
	u64 ready;		/* frames that ended before still show the lens moving */
	u64 best, worst, ref;
	u32 mean, ref_mean, stable, changed;
};

struct cam {
	struct fimc_is_sensor_interface itf;	/* first: the ops get it */
	const char *drv, *setf;
	u32 module_id, inst, cal_w, cal_h, position;
	const char *lens_drv;

	struct v4l2_subdev *sd, *lens;
	struct v4l2_ctrl *exposure, *gain, *vblank, *hblank, *pixrate, *focus, *black;
	bool lens_on;
	void *cal;		/* the module's calibration, from its flash or EEPROM */
	size_t cal_size;
	u32 pos_table[ACTUATOR_MAX_FOCUS_POSITIONS];	/* 10 bit, from the library */
	bool pos_table_ok;
	bool own_af;	/* the library's focus needs the companion's statistics */
	struct own_af a;
	s32 vblank_def;

	void *setfile;
	size_t setfile_size;
	u32 sets;
	ulong entries;
	const u32 *table, *scen;

	void *o3aa, *oisp;
	bool failed;
	u32 fcount, width, height;
	u32 line_ns, period_us, pclk, llp, fll;

	spinlock_t lock;	/* what the 3A asked for */
	struct ae_set req, hist[16], cur;
	u32 n_hist;
	bool req_new;
	int req_pos, pos;
	bool hold;	/* focus locked */
	int lens_hist[16];	/* where the lens was, frame by frame */
	u32 n_lens;
	int last_pos;
	bool scanning;
	u32 af_last;		/* focus state of the last frame, and when */
	u64 af_last_ns;
	int peak, peak_req;	/* where the lens is instead of where the library left it */

	struct camera2_shot *shot;
};

static struct cam cams[2] = {
	{
		.drv = "s5k2l2", .setf = "setfile_2l2.bin", .module_id = 32,
		.inst = 0, .cal_w = 4032, .cal_h = 3024,
		.position = SENSOR_POSITION_REAR, .cal_size = SZ_64K, .own_af = true, .lens_drv = "ak7375",
	}, {
		.drv = "s5k3h1", .setf = "setfile_3h1.bin", .module_id = 31,
		.inst = 1, .cal_w = 3264, .cal_h = 2448,
		.position = SENSOR_POSITION_FRONT, .cal_size = SZ_16K, .lens_drv = "ak7375",
	},
};

#define SD(n)								\
static long sd_##n(ulong a, ulong b, ulong c, ulong d)			\
{									\
	static bool once;						\
	if (!once && verbose)						\
		pr_info("isp-m2m: sensor op %s(%lx %lx %lx)\n", #n, b, c, d); \
	once = true;							\
	return 0;							\
}
#include "sensor_defaults.h"

#define ITF struct fimc_is_sensor_interface *itf
#define CAM container_of(itf, struct cam, itf)
static int s_cal_size(ITF, u32 *w, u32 *h) { *w = CAM->cal_w; *h = CAM->cal_h; return 0; }
static u32 s_min_exp(ITF) { return max(16U, CAM->line_ns * 4 / 1000); }
static u32 s_max_exp(ITF) { return max_exp_us; }
static u32 s_min_gain(ITF) { return 1000; }
static u32 s_max_dgain(ITF) { return 1000; }

static u32 s_max_again(ITF)
{
	struct v4l2_ctrl *g = CAM->gain;

	return g ? (u32)g->maximum * 1000 / 32 : 16000;
}

static u32 s_count(ITF) { return CAM->fcount; }
static bool s_false(ITF) { return false; }
static bool s_has_c3(ITF) { return CAM->own_af && c3.spi && pdaf; }
/* the library's focus needs the calibration, that of the rear camera the companion's statistics too */
static bool s_has_lens(ITF)
{ return af && CAM->focus && CAM->cal && (!CAM->own_af || s_has_c3(itf)); }

static int s_adj(ITF, u32 l, u32 s, u32 *al, u32 *as, fimc_is_sensor_adjust_direction d)
{ *al = l; *as = s; return 0; }

/* of the frame in the ISP */
static int s_timing(ITF, u32 *l, u32 *s, u32 *period, u64 *line)
{
	struct cam *c = CAM;

	*l = *s = c->cur.exp;
	*period = c->period_us;
	*line = c->line_ns;
	return 0;
}

static int s_again(ITF, u32 *l, u32 *s) { *l = *s = CAM->cur.again; return 0; }
static int s_dgain(ITF, u32 *l, u32 *s) { *l = *s = 1000; return 0; }

static int s_frame_timing(ITF, u32 *pclk, u32 *llp, u32 *fll, u32 *margin)
{
	struct cam *c = CAM;

	*pclk = c->pclk;
	*llp = c->llp;
	*fll = c->fll;
	*margin = 16;
	return 0;
}

static int s_cur_size(ITF, u32 *w, u32 *h) { *w = CAM->width; *h = CAM->height; return 0; }
static int s_fps(ITF, u32 *v) { *v = 30; return 0; }
static int s_zero(ITF, u32 *v) { *v = 0; return 0; }
static int s_one(ITF, u32 *v) { *v = 1; return 0; }
static int s_fnum(ITF, u32 *v) { *v = 2; return 0; }	/* code 2 = F1.9 */
static int s_module_id(ITF, u32 *v) { *v = CAM->module_id; return 0; }
static int s_position(ITF, enum exynos_sensor_position *v) { *v = CAM->position; return 0; }

static int s_3a_mode(ITF, u32 mode)
{
	itf->otf_flag_3aa = mode == 0;
	itf->diff_bet_sen_isp = itf->otf_flag_3aa ? DIFF_OTF_DELAY : DIFF_M2M_DELAY;
	return 0;
}

static int s_init_exp(ITF, u32 *le, u32 *la, u32 *ld, u32 *se, u32 *sa, u32 *sd)
{ *le = *la = *ld = *se = *sa = *sd = 0; return 0; }
static int s_hdr_stat(ITF, enum itf_cis_hdr_stat_status *v) { *v = SENSOR_STAT_STATUS_NO_DATA; return 0; }

static int s_static_mem(int id, void **mem, int *size)
{
	static u8 data[2][100] __aligned(16);

	if (id < 0 || id > 1)
		return -EINVAL;
	*mem = data[id];
	*size = sizeof(data[id]);
	return 0;
}

/* the 3A's results: kept, the frame thread writes them to the sensor */
static int s_req_exp(ITF, u32 l, u32 s)
{
	struct cam *c = CAM;
	ulong flags;

	spin_lock_irqsave(&c->lock, flags);
	c->req.exp = l;
	c->req_new = true;
	spin_unlock_irqrestore(&c->lock, flags);
	return 0;
}

static int s_req_gain(ITF, u32 lt, u32 la, u32 ld, u32 st, u32 sa, u32 sd)
{
	struct cam *c = CAM;
	ulong flags;

	spin_lock_irqsave(&c->lock, flags);
	c->req.again = la;
	c->req.dgain = ld;
	c->req_new = true;
	spin_unlock_irqrestore(&c->lock, flags);
	return 0;
}

static int s_reset_exp(ITF, u32 le, u32 lt, u32 la, u32 ld, u32 se, u32 st, u32 sa, u32 sd)
{
	s_req_exp(itf, le, se);
	return s_req_gain(itf, lt, la, ld, st, sa, sd);
}

/* the library's lens positions are 10 bit, the AK737x driver's 9 */
static int s_set_pos(ITF, u32 pos) { WRITE_ONCE(CAM->req_pos, min(pos, 1023U)); return 0; }
static int s_lens_prev(ITF, u32 *pos, u32 diff)
{
	struct cam *c = CAM;
	u32 n = READ_ONCE(c->n_lens);

	*pos = n ? c->lens_hist[(n - 1 - min(diff, min(n, 16U) - 1)) % 16] : c->pos;
	return 0;
}
static int s_lens(ITF, u32 *pos) { return s_lens_prev(itf, pos, 0); }
static int s_lens_now(ITF, u32 *pos) { *pos = CAM->pos; return 0; }
static int s_lens_status(ITF, u32 *st) { *st = 0; return 0; }
static int s_pos_table(ITF, u32 *table)
{
	struct cam *c = CAM;
	int i;

	for (i = 0; i < ARRAY_SIZE(c->pos_table); i++)
		c->pos_table[i] = min(table[i], 1023U);
	c->pos_table_ok = true;
	return 0;
}
static int s_soft_landing(ITF, u32 delay, u32 num, u32 *table) { return 0; }
static int s_af_window(ITF, u32 l, u32 t, u32 r, u32 b) { return 0; }
static int s_vc_size(ITF, enum itf_vc_buf_data_type t, u32 *w, u32 *h, u32 *e)
{ *w = *h = *e = 0; return 0; }
static int s_no_buf(ITF, enum itf_vc_buf_data_type t, u32 *i, u64 *addr, u32 *fc)
{ *i = 0; *addr = 0; *fc = 0; return -EINVAL; }
static int s_reuse(ITF, u32 *p, u32 *e, u32 *d, bool clear)
{ if (p) *p = 0; if (e) *e = 0; if (d) *d = 0; return 0; }

static void sensor_setup(struct cam *cam)
{
	struct fimc_is_sensor_interface *itf = &cam->itf;
	struct fimc_is_cis_interface_ops *c = &itf->cis_itf_ops;

	spin_lock_init(&cam->lock);
	itf->magic = SENSOR_INTERFACE_MAGIC;
	itf->otf_flag_3aa = false;
	itf->diff_bet_sen_isp = DIFF_M2M_DELAY;
	itf->cis_mode = ITF_CIS_SMIA;
	sensor_defaults(itf);
	c->get_calibrated_size = s_cal_size;
	c->get_bayer_order = s_zero;		/* GRBG */
	c->get_min_exposure_time = s_min_exp;
	c->get_max_exposure_time = s_max_exp;
	c->get_min_analog_gain = s_min_gain;
	c->get_max_analog_gain = s_max_again;
	c->get_min_digital_gain = s_min_gain;
	c->get_max_digital_gain = s_max_dgain;
	c->get_vsync_count = s_count;
	c->get_vblank_count = s_count;
	c->is_vvalid_period = s_false;
	c->request_exposure = s_req_exp;
	c->request_gain = s_req_gain;
	c->request_reset_expo_gain = s_reset_exp;
	c->adjust_exposure = s_adj;
	c->get_next_frame_timing = s_timing;
	c->get_frame_timing = s_timing;
	c->adjust_analog_gain = s_adj;
	c->get_next_analog_gain = s_again;
	c->get_analog_gain = s_again;
	c->get_next_digital_gain = s_dgain;
	c->get_digital_gain = s_dgain;
	c->is_actuator_available = s_has_lens;
	c->is_flash_available = s_false;
	c->is_companion_available = s_has_c3;
	c->is_ois_available = s_false;
	c->get_sensor_frame_timing = s_frame_timing;
	c->get_sensor_cur_size = s_cur_size;
	c->get_sensor_max_fps = s_fps;
	c->get_sensor_cur_fps = s_fps;
	c->get_hdr_ratio_ctl_by_again = s_zero;
	c->get_sensor_use_dgain = s_zero;
	c->get_sensor_fnum = s_fnum;
	c->get_num_of_frame_per_one_3aa = s_one;
	c->get_offset_from_cur_result = s_zero;
	c->get_module_id = s_module_id;
	c->get_module_position = s_position;
	c->set_sensor_3a_mode = s_3a_mode;
	c->get_initial_exposure_gain_of_sensor = s_init_exp;
	itf->cis_ext_itf_ops.get_sensor_hdr_stat = s_hdr_stat;
	itf->cis_ext2_itf_ops.get_static_mem = s_static_mem;
	itf->actuator_itf_ops.set_actuator_position_table = s_pos_table;
	itf->actuator_itf_ops.set_soft_landing_config = s_soft_landing;
	itf->actuator_itf_ops.set_af_window_position = s_af_window;
	itf->actuator_itf_ops.set_position = s_set_pos;
	itf->actuator_itf_ops.get_cur_frame_position = s_lens;
	itf->actuator_itf_ops.get_applied_actual_position = s_lens_now;
	itf->actuator_itf_ops.get_prev_frame_position = s_lens_prev;
	itf->actuator_itf_ops.get_status = s_lens_status;
	itf->csi_itf_ops.get_vc_dma_buf = s_no_buf;
	itf->csi_itf_ops.get_vc_dma_buf_size = s_vc_size;
	itf->csi_itf_ops.get_vc_dma_buf_max_size = s_vc_size;
	itf->dual_itf_ops.get_reuse_3a_state = s_reuse;
}

/* the sensor and lens drivers of the running kernel, by driver name */
struct find_i2c { const char *drv; struct device_node *np; };

static int match_i2c(struct device *dev, const void *data)
{
	const struct find_i2c *f = data;

	return dev->driver && !strcmp(dev->driver->name, f->drv) &&
	       (!f->np || dev->of_node == f->np);
}

static struct v4l2_subdev *find_subdev(const char *drv, struct device_node *np)
{
	struct find_i2c f = { drv, np };
	struct device *dev = bus_find_device(&i2c_bus_type, NULL, &f, match_i2c);

	/* the reference is kept: the drivers are built in */
	return dev ? i2c_get_clientdata(to_i2c_client(dev)) : NULL;
}

static void cam_find(struct cam *c)
{
	struct v4l2_ctrl_handler *h;
	struct device_node *np;

	c->sd = find_subdev(c->drv, NULL);
	if (!c->sd)
		return;
	h = c->sd->ctrl_handler;
	c->exposure = v4l2_ctrl_find(h, V4L2_CID_EXPOSURE);
	c->gain = v4l2_ctrl_find(h, V4L2_CID_ANALOGUE_GAIN);
	c->vblank = v4l2_ctrl_find(h, V4L2_CID_VBLANK);
	c->hblank = v4l2_ctrl_find(h, V4L2_CID_HBLANK);
	c->pixrate = v4l2_ctrl_find(h, V4L2_CID_PIXEL_RATE);
	np = of_parse_phandle(c->sd->dev->of_node, "lens-focus", 0);
	if (np)
		c->lens = find_subdev(c->lens_drv, np);
	of_node_put(np);
	if (c->lens)
		c->focus = v4l2_ctrl_find(c->lens->ctrl_handler, V4L2_CID_FOCUS_ABSOLUTE);
	/* the library takes the data as without an offset: none while loaded */
	c->black = v4l2_ctrl_find(c->sd->ctrl_handler, V4L2_CID_BLACK_LEVEL);
	if (c->black)
		v4l2_ctrl_s_ctrl(c->black, 0);
	pr_info("isp-m2m: %s: sensor %s lens %s\n", c->drv, c->sd->name,
		c->focus ? c->lens->name : "none");
}

/* the camera the frames come from: the one that is powered */
/* the streaming one; the other may still have its power on after a switch */
static struct cam *cam_active(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(cams); i++)
		if (cams[i].sd && READ_ONCE(cams[i].sd->enabled_pads))
			return &cams[i];
	return NULL;
}

/* sensor timing as programmed */
static void cam_timing(struct cam *c)
{
	u64 rate = v4l2_ctrl_g_ctrl_int64(c->pixrate);

	c->llp = c->width + v4l2_ctrl_g_ctrl(c->hblank);
	c->fll = c->height + v4l2_ctrl_g_ctrl(c->vblank);
	c->pclk = rate;
	c->line_ns = div64_u64((u64)c->llp * NSEC_PER_SEC, rate ?: 1);
	c->period_us = div_u64((u64)c->line_ns * c->fll, 1000);
}

static void cam_hist_add(struct cam *c, struct ae_set *s)
{
	s->t = ktime_get_ns();
	c->hist[c->n_hist++ % ARRAY_SIZE(c->hist)] = *s;
}

static void cam_session(struct cam *c, u32 w, u32 h)
{
	struct ae_set s;

	c->width = w;
	c->height = h;
	c->vblank_def = c->vblank->default_value;
	cam_timing(c);
	s.exp = div_u64((u64)v4l2_ctrl_g_ctrl(c->exposure) * c->line_ns, 1000);
	s.again = v4l2_ctrl_g_ctrl(c->gain) * 1000 / 32;
	s.dgain = 1000;
	c->n_hist = 0;
	cam_hist_add(c, &s);
	c->hist[0].t = 0;
	c->cur = s;
	c->req_pos = -1;
	c->n_lens = 0;
	c->last_pos = c->pos;
	c->peak = -1;
	c->scanning = false;
	c->a.state = AF_SETTLE;
	c->a.stable = c->a.mean = 0;
	c->a.ready = 0;
	pr_info("isp-m2m: %s %ux%u: line %u ns, frame %u us, exposure %u us gain %u\n",
		c->drv, w, h, c->line_ns, c->period_us, s.exp, s.again);
}

/* settings written at t show in frames that end two frame times later */
static void cam_frame_settings(struct cam *c, u64 ts)
{
	u64 delay = (u64)c->period_us * 2000;
	int i;

	for (i = c->n_hist - 1; i >= 0 && i + (int)ARRAY_SIZE(c->hist) > (int)c->n_hist; i--)
		if (c->hist[i % ARRAY_SIZE(c->hist)].t + delay <= ts) {
			c->cur = c->hist[i % ARRAY_SIZE(c->hist)];
			return;
		}
}

static void cam_lens(struct cam *c);
static bool c3_drives(struct cam *c);

static void cam_apply(struct cam *c)
{
	struct ae_set s;
	ulong flags;
	bool new;
	s32 lines, vbl;

	if (!pm_runtime_active(c->sd->dev))
		return;
	spin_lock_irqsave(&c->lock, flags);
	s = c->req;
	new = c->req_new && ae;
	c->req_new = false;
	spin_unlock_irqrestore(&c->lock, flags);
	if (new && s.exp && s.again) {
		s.exp = min(s.exp, max_exp_us);
		lines = div_u64((u64)s.exp * 1000, c->line_ns ?: 1);
		vbl = max_t(s32, c->vblank_def, lines + 32 - (s32)c->height);
		if (vbl != v4l2_ctrl_g_ctrl(c->vblank)) {
			v4l2_ctrl_s_ctrl(c->vblank, vbl);
			cam_timing(c);
		}
		v4l2_ctrl_s_ctrl(c->exposure, lines);
		v4l2_ctrl_s_ctrl(c->gain, s.again * 32 / 1000);
		cam_hist_add(c, &s);
	}
	if (!c3_drives(c))
		cam_lens(c);
}

/* a frame ended that was taken with the lens at pos */
static void cam_lens_frame(struct cam *c, int pos)
{
	c->lens_hist[c->n_lens % 16] = pos;
	WRITE_ONCE(c->n_lens, c->n_lens + 1);
}

/*
 * The companion's statistics are ready when the frame has been read out: a lens
 * moved right after the library has seen them is there for the next frame.
 */
static bool c3_drives(struct cam *c)
{
	return s_has_c3(&c->itf) && c3_use;
}

/* for the log: the position the statistics belong to */
static u32 c3_lens(void)
{
	u32 pos;

	s_lens(&c3.cam->itf, &pos);
	return pos;
}

static void c3_frame(bool end)
{
	struct cam *c = READ_ONCE(c3.cam);

	if (!c || !c3_drives(c))
		return;
	if (end) {
		c3_curve_add(c3_lens());
		cam_lens(c);
	} else {
		cam_lens_frame(c, c->pos);
	}
}

static void cam_lens(struct cam *c)
{
	s32 pos = READ_ONCE(c->req_pos), peak = READ_ONCE(c->peak);

	/* until the library wants to go somewhere else */
	if (peak >= 0 && pos == c->peak_req)
		pos = peak;
	else if (peak >= 0)
		WRITE_ONCE(c->peak, -1);
	if (s_has_lens(&c->itf) && !c->hold && c->lens_on && pos >= 0 && pos != c->pos) {
		v4l2_ctrl_s_ctrl(c->focus, (c->pos_table_ok ? c->pos_table[pos] : pos) *
					   c->focus->maximum / 1023);
		if (show_af)
			pr_info("isp-m2m: lens %d -> %d, frame %u\n", c->pos, pos, c->fcount);
		c->pos = pos;
	}
}

/* ---- autofocus for the rear camera --------------------------------------- */

static void af_move(struct cam *c, int pos)
{
	struct own_af *a = &c->a;

	a->pos = clamp_t(int, pos, c->focus->minimum, c->focus->maximum);
	v4l2_ctrl_s_ctrl(c->focus, a->pos);
	c->pos = a->pos * 1023 / (int)c->focus->maximum;
	/* the lens settles, then a whole frame is exposed and read out */
	a->ready = ktime_get_ns() + 20 * NSEC_PER_MSEC +
		   ((u64)c->period_us + c->cur.exp) * 1000;
}

/* contrast of the picture's centre, independent of the brightness */
static u64 af_contrast(const u8 *y, u32 w, u32 h, u32 stride, u32 *mean)
{
	u64 sum = 0, n = 0, light = 0;
	u32 r, x;

	for (r = h / 4; r < h * 3 / 4; r += 4) {
		const u8 *p = y + r * stride;
		u32 rs = 0, rl = 0;

		for (x = w / 4; x < w * 3 / 4; x += 2) {
			int dx = p[x + 2] - p[x], dy = p[x + 2 * stride] - p[x];

			if (abs(dx) > 3)
				rs += dx * dx;
			if (abs(dy) > 3)
				rs += dy * dy;
			rl += p[x];
			n++;
		}
		sum += rs;
		light += rl;
	}
	*mean = div64_u64(light, n ?: 1);
	return div64_u64(sum << 10, n * (*mean * *mean + 64) ?: 1);
}

static void af_scan(struct cam *c, int from, int to, int step, int state)
{
	struct own_af *a = &c->a;

	a->state = state;
	a->end = to;
	a->step = step;
	a->best = 0;
	a->worst = U64_MAX;
	af_move(c, max(from, 0));
	a->best_pos = a->pos;
}

/* a coarse scan over the calibrated range, a fine one, then hold until the scene changes */
static void af_run(struct cam *c, u64 ts, const u8 *y, u32 w, u32 h, u32 stride)
{
	struct own_af *a = &c->a;
	u32 mean, diff;
	u64 m;

	if (!af || !c->own_af || s_has_c3(&c->itf) || !c->focus || !c->lens_on || ts < a->ready)
		return;
	m = af_contrast(y, w, h, stride, &mean);
	diff = abs_diff(mean, a->mean);

	switch (a->state) {
	case AF_SETTLE:		/* until the exposure is */
		a->stable = diff * 20 <= mean + 20 ? a->stable + 1 : 0;
		a->mean = mean;
		if (a->stable >= 5)
			af_scan(c, a->pan - 60, a->macro + 30, 28, AF_COARSE);
		return;
	case AF_COARSE:
	case AF_FINE:
		a->worst = min(a->worst, m);
		/* below its far end the lens sits at its stop: the nearer of equals */
		if (m * 100 > a->best * 98) {
			a->best = max(a->best, m);
			a->best_pos = a->pos;
		}
		if (a->pos + a->step <= a->end &&
		    !(m * 2 < a->best && a->pos - a->best_pos >= 2 * a->step)) {
			af_move(c, a->pos + a->step);
			return;
		}
		if (a->best * 10 < a->worst * 11 && a->state == AF_COARSE) {
			af_move(c, a->pan);	/* nothing to focus on */
		} else if (a->state == AF_COARSE) {
			af_scan(c, max(a->best_pos - 21, a->pan - 60), a->best_pos + 21, 7, AF_FINE);
			return;
		} else {
			af_move(c, a->best_pos);
		}
		if (verbose)
			pr_info("isp-m2m: focus %d, contrast %llu (%llu..)\n", a->pos, a->best,
				a->worst);
		a->state = AF_HOLD;
		a->ref = 0;
		a->changed = 0;
		return;
	case AF_HOLD:
		if (!a->ref) {
			a->ref = m ?: 1;
			a->ref_mean = mean;
		}
		if (m * 10 < a->ref * 6 || m * 10 > a->ref * 17 ||
		    abs_diff(mean, a->ref_mean) * 10 > a->ref_mean * 3 + 20)
			a->changed++;
		else
			a->changed = 0;
		if (a->changed >= 15) {
			a->state = AF_SETTLE;
			a->stable = 0;
		}
		return;
	}
}

/* ---- library objects ---------------------------------------------------- */

static const struct lib_interface_func *f_3aa, *f_isp;
static struct kthread_worker *worker;

/* setfile v3: header, scenario table [ip][scenario], count[ip], {offset,size}[] */
static int cam_setfile(struct cam *c)
{
	const u32 *h, *counts;
	char p[128];
	u32 i;
	int ret;

	snprintf(p, sizeof(p), "%s/%s", fw, c->setf);
	ret = load_file(p, &c->setfile, &c->setfile_size);
	if (ret)
		return ret;
	h = c->setfile;
	if (c->setfile_size < 28 || h[0] != 0x12345679)
		return -EINVAL;
	c->scen = h + 7;
	counts = c->scen + h[5] * h[4];
	c->table = counts + h[5];
	c->entries = (ulong)c->setfile + h[6];
	c->sets = counts[0];	/* IP 0 is 3AA + ISP */
	for (i = 0; i < c->sets; i++)
		if (c->entries + c->table[2 * i] + c->table[2 * i + 1] >
		    (ulong)c->setfile + c->setfile_size)
			return -EINVAL;
	return 0;
}

/*
 * The rear module's flash answers with the module's power only, so that its
 * driver fails to probe at boot: once more now.
 */
static int cal_read_flash(void *buf, size_t size)
{
	struct device *dev = bus_find_device_by_name(&spi_bus_type, NULL, "spi0.0");
	struct mtd_info *mtd;
	size_t n = 0;
	int i, ret;

	if (!dev)
		return -ENODEV;
	/* it takes its time after power on, and gives a wrong ID until then */
	for (i = 0; i < 5 && !dev->driver; i++) {
		msleep(100);
		ret = device_attach(dev);
	}
	mtd = get_mtd_device_nm("spi0.0");
	put_device(dev);
	if (IS_ERR(mtd))
		return PTR_ERR(mtd);
	ret = mtd_read(mtd, 0, size, &n, buf);
	put_mtd_device(mtd);
	return ret ?: n == size ? 0 : -EIO;
}

/* the front module's EEPROM, on the bus of its lens */
static int cal_read_eeprom(struct i2c_adapter *a, u8 *buf, size_t size)
{
	u8 reg[2];
	struct i2c_msg m[2] = {
		{ .addr = 0x51, .len = 2, .buf = reg },
		{ .addr = 0x51, .flags = I2C_M_RD, .len = 128 },
	};
	size_t i;
	int ret;

	for (i = 0; i < size; i += 128) {
		reg[0] = i >> 8;
		reg[1] = i;
		m[1].buf = buf + i;
		ret = i2c_transfer(a, m, 2);
		if (ret != 2)
			return ret < 0 ? ret : -EIO;
	}
	/* the header and the focus data carry a checksum */
	if (~crc32_le(~0, buf, 0xc0) != get_unaligned_le32(buf + 0xfc) ||
	    ~crc32_le(~0, buf + 0x100, 0x50) != get_unaligned_le32(buf + 0x1fc))
		return -EBADMSG;
	return 0;
}

/* without it the focus code of the library follows NULL pointers: no focus then */
static void cam_cal(struct cam *c)
{
	int ret = -ENODEV;

	if (c->sd && c->lens && !pm_runtime_resume_and_get(c->sd->dev)) {
		if (!pm_runtime_resume_and_get(c->lens->dev)) {
			msleep(20);
			c->cal = vzalloc(c->cal_size);
			ret = !c->cal ? -ENOMEM :
			      c->own_af ? cal_read_flash(c->cal, c->cal_size) :
			      cal_read_eeprom(to_i2c_client(c->lens->dev)->adapter, c->cal,
					      c->cal_size);
			pm_runtime_put(c->lens->dev);
		}
		pm_runtime_put(c->sd->dev);
	}
	if (ret) {
		pr_warn("isp-m2m: %s: no calibration (%d), no autofocus\n", c->drv, ret);
		vfree(c->cal);
		c->cal = NULL;
	} else {
		pr_info("isp-m2m: %s: calibration %08x\n", c->drv,
			~crc32_le(~0, c->cal, c->cal_size));
	}
	c->a.pan = 100;
	c->a.macro = 270;
	if (c->own_af && c->cal && c->cal_size > 0x3c34) {
		u32 pan = *(u32 *)(c->cal + 0x3c24), macro = *(u32 *)(c->cal + 0x3c30);

		if (pan < macro && macro < 512) {
			c->a.pan = pan;
			c->a.macro = macro;
		}
	}
}

static struct taa_param_set p_3aa;
static struct isp_param_set p_isp;

static int cam_open(struct cam *c)
{
	u32 info = CHAIN | (c->inst << 4) | (1 << 12) | (c->module_id << 16);
	u32 i;

	if (c->o3aa)
		return 0;
	if (STEP("3aa object_create", f_3aa->object_create(&c->o3aa, info, &hw_3aa)) ||
	    STEP("isp object_create", f_isp->object_create(&c->oisp, info, &hw_isp)) ||
	    STEP("3aa set_param", f_3aa->set_param(c->o3aa, &p_3aa)))
		goto err;
	for (i = 0; i < c->sets; i++) {
		struct lib_tune_set ts = {
			.index = i, .addr = c->entries + c->table[2 * i],
			.size = c->table[2 * i + 1], .decrypt_flag = 1,
		};

		if (STEP("create_tune_set", f_3aa->create_tune_set(c->o3aa, c->inst, &ts)))
			goto err;
	}
	if (STEP("apply_tune_set", f_3aa->apply_tune_set(c->o3aa, c->inst, c->scen[0])))
		goto err;
	if (c->cal && STEP("load_cal_data", f_3aa->load_cal_data(c->o3aa, c->inst, (ulong)c->cal)))
		goto err;
	return 0;
err:
	c->failed = true;
	return -EIO;
}

typedef u32 (*start_up_t)(void **funcs);

static int lib_boot(void)
{
	struct lib_system_config cfg = { .overflow_recovery = 1 };
	int i;

	if (STEP("DDK start_up", ((start_up_t)DDK_ADDR)((void **)os_funcs)) ||
	    STEP("RTA start_up", ((u32 (*)(void *, void **))RTA_ADDR)(NULL, (void **)rta_funcs)) ||
	    STEP("3AA functions", ((get_lib_func_t)DDK_GET_FUNC)(1, (void **)&f_3aa)) ||
	    STEP("ISP functions", ((get_lib_func_t)DDK_GET_FUNC)(2, (void **)&f_isp)))
		return -EIO;
	for (i = 0; i < ARRAY_SIZE(cams); i++) {
		if (!cams[i].sd)
			continue;
		sensor_setup(&cams[i]);
		STEP("DDK sensor", ((int (*)(void *))(DDK_ADDR + 0x40))(&cams[i].itf));
		STEP("RTA sensor", ((int (*)(void *))(RTA_ADDR + 0x40))(&cams[i].itf));
		if (s_has_c3(&cams[i].itf))
			STEP("RTA companion", ((int (*)(void *))(RTA_ADDR + 0xc0))(&c3_itf));
	}
	if (STEP("3aa chain_create", f_3aa->chain_create(CHAIN, (ulong)regs[CHAIN], 0, &lib_cb)) ||
	    STEP("3aa set_system_config", f_3aa->set_system_config(&cfg)) ||
	    STEP("isp chain_create", f_isp->chain_create(CHAIN, (ulong)regs[2 + CHAIN], 0, &lib_cb)) ||
	    STEP("isp set_system_config", f_isp->set_system_config(&cfg)))
		return -EIO;
	return 0;
}

/* ---- MCSC: source 1 (ISPHQ), output 0 ------------------------------------ */

#include "mcsc/fimc-is-hw-api-mcscaler-v2.h"

extern void fimc_is_scaler_start(void __iomem *, u32);
extern void fimc_is_scaler_stop(void __iomem *, u32);
extern u32 fimc_is_scaler_sw_reset(void __iomem *, u32, u32, u32);
extern void fimc_is_scaler_clear_intr_all(void __iomem *, u32);
extern void fimc_is_scaler_disable_intr(void __iomem *, u32);
extern void fimc_is_scaler_mask_intr(void __iomem *, u32, u32);
extern void fimc_is_scaler_clear_intr_src(void __iomem *, u32, u32);
extern u32 fimc_is_scaler_get_intr_mask(void __iomem *, u32);
extern u32 fimc_is_scaler_get_intr_status(void __iomem *, u32);
extern void fimc_is_scaler_get_input_status(void __iomem *, u32, u32 *, u32 *);

#define M	DEV_HW_MCSC1
#define OUT	0
#define MCSC_INTR_MASK	0x34	/* WDMA finish, shadow triggers */

static void __iomem *mcsc, *cam_sysreg;
static int mcsc_irq;
static atomic_t mcsc_fs, mcsc_fe, mcsc_err;

static irqreturn_t mcsc_isr(int irq, void *data)
{
	u32 st = fimc_is_scaler_get_intr_status(mcsc, M) &
		 ~fimc_is_scaler_get_intr_mask(mcsc, M);

	if (!st)
		return IRQ_NONE;
	fimc_is_scaler_clear_intr_src(mcsc, M, st);
	if (st & 0x1f80) {	/* over- and underflows, output stall */
		u32 hl = 0, vl = 0;

		fimc_is_scaler_get_input_status(mcsc, M, &hl, &vl);
		atomic_inc(&mcsc_err);
		pr_err_ratelimited("isp-m2m: scaler status %x at %u,%u\n", st, hl, vl);
	}
	if (st & BIT(1)) {
		atomic_inc(&mcsc_fs);
		fimc_is_scaler_stop(mcsc, M);	/* one frame per start */
	}
	if (st & BIT(0)) {
		atomic_inc(&mcsc_fe);
		wake_up_all(&hw_wait);
	}
	return IRQ_HANDLED;
}

static int mcsc_reset(void)
{
	int i;
	u32 v = readl(cam_sysreg + 0x1004);

	/* ISPHQ straight into scaler source 1 */
	writel((v & ~(3U << 21)) | (1U << 21), cam_sysreg + 0x1004);
	if (fimc_is_scaler_sw_reset(mcsc, M, 0, 0)) {
		pr_err("isp-m2m: scaler reset failed\n");
		return -EIO;
	}
	for (i = 0; i < 5; i++) {
		fimc_is_scaler_set_poly_scaler_enable(mcsc, M, i, 0);
		fimc_is_scaler_set_post_scaler_enable(mcsc, i, 0);
		fimc_is_scaler_set_otf_out_enable(mcsc, i, false);
		fimc_is_scaler_set_dma_out_enable(mcsc, i, false);
		fimc_is_scaler_set_wdma_pri(mcsc, i, 0);
		fimc_is_scaler_set_wdma_sram_base(mcsc, i);
	}
	fimc_is_scaler_set_wdma_axi_pri(mcsc);
	fimc_is_scaler_set_wdma_sram_base(mcsc, MCSC_OUTPUT_SSB);
	fimc_is_scaler_set_stop_req_post_en_ctrl(mcsc, M, 0);
	fimc_is_scaler_set_input_source(mcsc, M, 0);
	fimc_is_scaler_clear_intr_all(mcsc, M);
	fimc_is_scaler_disable_intr(mcsc, M);
	fimc_is_scaler_mask_intr(mcsc, M, MCSC_INTR_MASK);
	return 0;
}

/* centre crop to the shape of the output, scale, write NV12 */
static void mcsc_setup(u32 iw, u32 ih, u32 ow, u32 oh, u32 stride, dma_addr_t dva)
{
	u32 cw = iw, ch = ih, pw = ow, ph = oh, hr, vr;

	if ((u64)iw * oh > (u64)ow * ih)
		cw = min(iw, (u32)DIV_ROUND_CLOSEST_ULL((u64)ih * ow, oh)) & ~1;
	else
		ch = min(ih, (u32)DIV_ROUND_CLOSEST_ULL((u64)iw * oh, ow)) & ~1;
	/* the polyphase scaler does 1/4, the post scaler the rest */
	if (cw > ow * 4)
		pw = ALIGN(cw / 4, 2);
	if (ch > oh * 4)
		ph = ch / 4;

	fimc_is_scaler_set_input_img_size(mcsc, M, iw, ih);
	fimc_is_scaler_set_poly_scaler_enable(mcsc, M, OUT, 1);
	fimc_is_scaler_set_poly_src_size(mcsc, OUT, ((iw - cw) / 2) & ~1,
					 ((ih - ch) / 2) & ~1, cw, ch);
	fimc_is_scaler_set_poly_dst_size(mcsc, OUT, pw, ph);
	hr = (u32)(((u64)cw << 20) / pw);
	vr = (u32)(((u64)ch << 20) / ph);
	fimc_is_scaler_set_poly_scaling_ratio(mcsc, OUT, hr, vr);
	fimc_is_scaler_set_poly_scaler_coef(mcsc, OUT, hr, vr);
	fimc_is_scaler_set_post_scaler_enable(mcsc, OUT, pw != ow || ph != oh);
	fimc_is_scaler_set_post_img_size(mcsc, OUT, pw, ph);
	fimc_is_scaler_set_post_dst_size(mcsc, OUT, ow, oh);
	fimc_is_scaler_set_post_scaling_ratio(mcsc, OUT, (u32)(((u64)pw << 20) / ow),
					      (u32)(((u64)ph << 20) / oh));
	fimc_is_scaler_set_wdma_format(mcsc, OUT, 7);	/* NV12 */
	fimc_is_scaler_set_420_conversion(mcsc, OUT, 0, 1);
	fimc_is_scaler_set_wdma_size(mcsc, OUT, ow, oh);
	fimc_is_scaler_set_wdma_stride(mcsc, OUT, stride, stride);
	fimc_is_scaler_set_wdma_pri(mcsc, OUT, 2);
	fimc_is_scaler_set_dma_out_enable(mcsc, OUT, true);
	fimc_is_scaler_set_wdma_frame_seq(mcsc, OUT, 1);
	fimc_is_scaler_set_wdma_addr(mcsc, OUT, dva, dva + stride * oh, 0, 0);
}

/* ---- one frame ---------------------------------------------------------- */

struct isp_ctx {
	struct isp_dev *dev;
	struct v4l2_fh fh;
	struct v4l2_pix_format in, out;
	struct kthread_work work;
	struct dma_buf_s b3ap;
	void *nv12;
	dma_addr_t nv12_dva;
	size_t nv12_size;
	struct cam *cam;
	u32 frames, errors;
	u64 t3aa, tisp, tcopy;

	struct v4l2_ctrl_handler ctrls;
	struct v4l2_ctrl *af_status;
	spinlock_t af_lock;
	u32 af_reset;		/* frames until the continuous focus starts */
	bool af_begun;
	bool af_auto, af_start;	/* continuous; a scan was asked for */
	enum { AF_NONE, AF_WAIT, AF_SCAN, AF_DONE } af_single;
	bool af_ok;
	u32 af_area[4];		/* left, top, width, height in 1/65536 of the input */
	u64 af_since;
	u32 af_state;		/* of the library */
};

/* where to focus: left, top, width, height in 1/65536 of the input; width 0: the centre */
#define V4L2_CID_EXYNOS_ISP_AF_AREA	(V4L2_CID_USER_BASE + 0x1280)

/* one device per camera, as libcamera gives each its own; they share the hardware */
static struct isp_dev {
	struct v4l2_device v4l2;
	struct media_device mdev;
	struct video_device vdev;
	struct v4l2_m2m_dev *m2m;
	struct mutex lock;
} isps[2];
static int n_isps;

/* the focus controls, for the library */
static void af_request(struct isp_ctx *ctx, struct cam *c, u32 w, u32 h)
{
	struct camera2_aa_ctl *aa = &c->shot->ctl.aa;
	u32 *r = aa->afRegions, *a = ctx->af_area;

	if (!s_has_lens(&c->itf)) {
		aa->afMode = AA_AFMODE_OFF;
		return;
	}
	/*
	 * The library keeps the state of the previous stream and then does not
	 * look for the focus: off for some frames makes it start over. Not when
	 * a focused stream ended just now (a recording starts).
	 */
	if (!ctx->af_begun) {
		ctx->af_begun = true;
		if (c->af_last != AA_AFSTATE_PASSIVE_FOCUSED ||
		    ktime_get_ns() - c->af_last_ns > 2 * NSEC_PER_SEC)
			ctx->af_reset = 10;
	}
	spin_lock(&ctx->af_lock);
	if (ctx->af_start) {
		aa->afTrigger = AA_AF_TRIGGER_START;
		ctx->af_start = false;
		ctx->af_single = AF_WAIT;
		ctx->af_since = ktime_get_ns();
	}
	if (ctx->af_single != AF_NONE) {
		aa->afMode = AA_AFMODE_AUTO;
		if (a[2] && a[3]) {
			r[0] = (u64)a[0] * w >> 16;
			r[1] = (u64)a[1] * h >> 16;
			r[2] = min_t(u32, (u64)(a[0] + a[2]) * w >> 16, w - 1);
			r[3] = min_t(u32, (u64)(a[1] + a[3]) * h >> 16, h - 1);
			r[4] = 1000;
		}
	} else {
		aa->afMode = ctx->af_reset ? AA_AFMODE_OFF : AA_AFMODE_CONTINUOUS_PICTURE;
	}
	if (ctx->af_reset)
		ctx->af_reset--;
	/* locked: the lens stays, whatever the library wants */
	c->hold = !ctx->af_auto && ctx->af_single == AF_NONE;
	spin_unlock(&ctx->af_lock);
}

/* test: what the library makes of the companion's statistics */
static void c3_lib_state(struct cam *c)
{
	const u8 *s = (u8 *)0xffffff80fa5800e8UL + 64 * c->position;
	const u8 *q = (u8 *)0xffffff80fa5801a8UL;
	static u32 last;
	u32 v = *(u32 *)s << 16 | s[32] << 12 | s[33] << 8 | s[44] << 4 | s[45];

	if (v == last)
		return;
	last = v;
	pr_info("isp-m2m: library: flags %x companion %d %d, PAF %d CAF %d; queue valid %d size %u, frame %u, companion frame %u\n",
		*(u32 *)s, s[32], s[33], s[44], s[45], q[24], *(u32 *)(q + 40), c->fcount, c3.last_frame);
}

static void af_result(struct isp_ctx *ctx, struct cam *c)
{
	u32 st = c->shot->dm.aa.afState;
	bool scan = st == AA_AFSTATE_ACTIVE_SCAN || st == AA_AFSTATE_PASSIVE_SCAN;

	/*
	 * The library gives up on some scans that went over a clear peak, and
	 * leaves the lens at its default position. The peak is better.
	 */
	if (scan && !c->scanning) {
		c3_curve_reset();
	} else if (!scan && c->scanning && c3_drives(c) &&
		   (st == AA_AFSTATE_NOT_FOCUSED_LOCKED || st == AA_AFSTATE_PASSIVE_UNFOCUSED)) {
		int peak = c3_curve_peak();

		if (show_af)
			pr_info("isp-m2m: focus given up, peak %d\n", peak);
		c->peak_req = READ_ONCE(c->req_pos);
		WRITE_ONCE(c->peak, peak);
	}
	c->scanning = scan;
	if (READ_ONCE(c->peak) >= 0)
		st = st == AA_AFSTATE_NOT_FOCUSED_LOCKED ? AA_AFSTATE_FOCUSED_LOCKED :
		     st == AA_AFSTATE_PASSIVE_UNFOCUSED ? AA_AFSTATE_PASSIVE_FOCUSED : st;

	if (show_af && st != ctx->af_state)
		pr_info("isp-m2m: focus state %u -> %u, mode %u, lens %d, frame %u\n", ctx->af_state,
			st, c->shot->ctl.aa.afMode, c->pos, c->fcount);
	if (show_af && c->own_af)
		c3_lib_state(c);
	spin_lock(&ctx->af_lock);
	ctx->af_state = st;
	c->af_last = st;
	c->af_last_ns = ktime_get_ns();
	/* the state before the scan does not count, and a scan has an end */
	if (ctx->af_single == AF_WAIT && scan)
		ctx->af_single = AF_SCAN;
	if ((ctx->af_single == AF_SCAN && !scan) ||
	    ((ctx->af_single == AF_WAIT || ctx->af_single == AF_SCAN) &&
	     ktime_get_ns() - ctx->af_since > 3 * NSEC_PER_SEC)) {
		ctx->af_ok = st == AA_AFSTATE_FOCUSED_LOCKED || st == AA_AFSTATE_PASSIVE_FOCUSED;
		ctx->af_single = AF_DONE;
	}
	spin_unlock(&ctx->af_lock);
}

static void fill_params(struct isp_ctx *ctx, struct cam *c, dma_addr_t raw)
{
	const u32 w = ctx->in.width, h = ctx->in.height;
	struct camera2_shot *shot = c->shot;

	p_3aa = (struct taa_param_set) {
		.sensor_config = {
			.frametime = c->period_us, .min_target_fps = 15, .max_target_fps = 30,
			.width = w, .height = h,
			.sensor_binning_ratio_x = 1000 * c->cal_w / w,
			.sensor_binning_ratio_y = 1000 * c->cal_h / h,
			.bns_binning_ratio_x = 1000, .bns_binning_ratio_y = 1000,
			.bns_output_width = w, .bns_output_height = h,
			.calibrated_width = c->cal_w, .calibrated_height = c->cal_h,
		},
		.otf_input = {
			.cmd = OTF_INPUT_COMMAND_DISABLE, .format = OTF_INPUT_FORMAT_BAYER,
			.bitwidth = OTF_INPUT_BIT_WIDTH_12BIT, .order = OTF_INPUT_ORDER_BAYER_GR_BG,
			.width = w, .height = h, .bayer_crop_width = w, .bayer_crop_height = h,
		},
		.dma_input = {
			.cmd = DMA_INPUT_COMMAND_ENABLE, .format = DMA_INPUT_FORMAT_BAYER,
			.bitwidth = DMA_INPUT_BIT_WIDTH_16BIT, .msb = 9,
			.order = DMA_INPUT_ORDER_GR_BG, .plane = 1,
			.width = w, .height = h, .dma_crop_width = w, .dma_crop_height = h,
			.bayer_crop_width = w, .bayer_crop_height = h,
		},
		.otf_output = {
			.cmd = OTF_OUTPUT_COMMAND_DISABLE, .format = OTF_OUTPUT_FORMAT_BAYER,
			.bitwidth = OTF_OUTPUT_BIT_WIDTH_12BIT, .width = w, .height = h,
		},
		.dma_output_after_bds = {
			.cmd = DMA_OUTPUT_COMMAND_ENABLE, .format = DMA_OUTPUT_FORMAT_BAYER_PACKED,
			.bitwidth = DMA_OUTPUT_BIT_WIDTH_12BIT, .msb = 9,
			.order = DMA_OUTPUT_ORDER_GB_BG, .plane = 1, .width = w, .height = h,
			.dma_crop_width = w, .dma_crop_height = h,
		},
		.input_dva[0] = raw,
		.output_dva_after_bds[0] = ctx->b3ap.dva,
		.instance_id = c->inst,
		.fcount = c->fcount,
	};
	p_isp = (struct isp_param_set) {
		.taa_param = &p_3aa,
		.otf_input = p_3aa.otf_input,
		.dma_input = p_3aa.dma_input,
		.otf_output = {
			.cmd = OTF_OUTPUT_COMMAND_ENABLE, .format = OTF_OUTPUT_FORMAT_YUV422,
			.bitwidth = OTF_OUTPUT_BIT_WIDTH_12BIT, .width = w, .height = h,
		},
		.dma_output_yuv = {
			.cmd = DMA_OUTPUT_COMMAND_DISABLE, .format = DMA_OUTPUT_FORMAT_YUV422,
			.bitwidth = DMA_OUTPUT_BIT_WIDTH_8BIT, .order = DMA_OUTPUT_ORDER_YCbYCr,
			.plane = 1, .width = w, .height = h,
			.dma_crop_width = w, .dma_crop_height = h,
		},
		.input_dva[0] = ctx->b3ap.dva,
		.instance_id = c->inst,
		.fcount = c->fcount,
	};
	p_isp.dma_input.format = DMA_INPUT_FORMAT_BAYER_PACKED;
	p_isp.dma_input.bitwidth = DMA_INPUT_BIT_WIDTH_12BIT;

	memset(shot, 0, sizeof(*shot));
	shot->magicNumber = SHOT_MAGIC_NUMBER;
	shot->ctl.request.frameCount = c->fcount;
	shot->ctl.request.vendor_frameCount = c->fcount;
	shot->ctl.aa.aeTargetFpsRange[0] = 15;
	shot->ctl.aa.aeTargetFpsRange[1] = 30;
	shot->ctl.aa.mode = AA_CONTROL_AUTO;
	shot->ctl.aa.aeMode = AA_AEMODE_ON;
	shot->ctl.aa.awbMode = AA_AWBMODE_WB_AUTO;
	af_request(ctx, c, w, h);
	shot->ctl.aa.captureIntent = AA_CAPTURE_INTENT_PREVIEW;
	shot->ctl.color.mode = COLORCORRECTION_MODE_FAST;
	shot->ctl.color.vendor_hue = 3;
	shot->ctl.color.vendor_saturation = 3;
	shot->ctl.color.vendor_brightness = 3;
	shot->ctl.color.vendor_contrast = 3;
	shot->ctl.edge.mode = PROCESSING_MODE_FAST;
	shot->ctl.noise.mode = PROCESSING_MODE_FAST;
	shot->ctl.shading.mode = PROCESSING_MODE_FAST;
	shot->ctl.sensor.exposureTime = (u64)c->cur.exp * 1000;
	shot->ctl.sensor.frameDuration = (u64)c->period_us * 1000;
	shot->ctl.sensor.sensitivity = c->cur.again / 10;
	if (s_has_c3(&c->itf)) {
		shot->uctl.companionUd.caf_mode = c3_use ? COMPANION_CAF_ON : COMPANION_CAF_OFF;
		shot->uctl.companionUd.paf_mode = c3_use && pdaf > 1 ? COMPANION_PAF_ON : COMPANION_PAF_OFF;
		shot->uctl.companionUd.wdr_mode = COMPANION_WDR_OFF;
		shot->uctl.companionUd.disparity_mode = COMPANION_DISPARITY_OFF;
	}
	shot->ctl.vendor_entry.lowIndexParam = 0xffffffff;
	shot->ctl.vendor_entry.highIndexParam = 0xffffffff;
	shot->uctl.scalerUd.sourceAddress[0] = raw;
	shot->uctl.scalerUd.txpTargetAddress[0] = ctx->b3ap.dva;
}

/*
 * The library signals the end of a frame from inside its interrupt handler and
 * leaves the 3A to its tasks: let both finish before calling it again.
 */
static void lib_idle(void)
{
	int i;

	for (i = 0; i < 2; i++) {
		if (lib_irqs[CHAIN][i].irq)
			flush_work(&lib_irqs[CHAIN][i].work);
		if (lib_irqs[2 + CHAIN][i].irq)
			flush_work(&lib_irqs[2 + CHAIN][i].work);
	}
	for (i = 0; i < N_TASKS; i++)
		kthread_flush_worker(tasks[i].worker);
}

static struct debugfs_blob_wrapper dump_blob;	/* 3AA registers of frame 30 */
static struct dentry *dump_file, *log_file, *regs_file;

/*
 * The library loses a frame whose start and end it learns of at once, as when
 * interrupts are off for some ms. The start comes within microseconds of the
 * shot: stay on the CPU until it is handled. The end may be late.
 */
static void wait_start(struct hw *hw, int fs)
{
	u64 t = ktime_get_ns() + 500 * NSEC_PER_USEC;

	while (atomic_read(&hw->fs) == fs && ktime_get_ns() < t)
		cpu_relax();
}

static int isp_frame(struct isp_ctx *ctx, struct vb2_v4l2_buffer *src,
		     struct vb2_v4l2_buffer *dst)
{
	struct vb2_buffer *db = &dst->vb2_buf;
	struct dma_buf *dbuf = db->planes[0].dbuf;
	dma_addr_t raw = vb2_dma_contig_plane_dma_addr(&src->vb2_buf, 0);
	struct cam *c = ctx->cam;
	u64 t0 = ktime_get_ns(), t1, t2;
	int fs, fe, sfe, serr, ret;
	void *va;

	if (!c) {
		c = cam_active();
		if (!c)
			c = &cams[file_cam & 1];	/* frames from a file */
		if (!c->sd || c->failed)
			return -ENODEV;
		ctx->cam = c;
		cam_session(c, ctx->in.width, ctx->in.height);
		if (c->lens && pm_runtime_active(c->sd->dev) &&
		    !pm_runtime_resume_and_get(c->lens->dev))
			c->lens_on = true;
		c->fcount++;
		fill_params(ctx, c, raw);
		if (cam_open(c) || mcsc_reset())
			return -EIO;
		if (s_has_c3(&c->itf) && READ_ONCE(c->sd->enabled_pads)) {
			WRITE_ONCE(c3.cam, c);
			c3_start();
		}
	} else {
		c->fcount++;
	}
	cam_frame_settings(c, src->vb2_buf.timestamp ?: t0);
	/* moved after the last frame's processing, when this one was half taken */
	if (!c3_drives(c)) {
		cam_lens_frame(c, c->last_pos);
		c->last_pos = c->pos;
	}
	fill_params(ctx, c, raw);
	c3_exposure(c->cur.exp * 1000 / (c->line_ns ?: 1));

	if (gap_ms)
		msleep(gap_ms);
	t0 = ktime_get_ns();
	fe = atomic_read(&hw_3aa.fe);
	STEP("3aa set_ctrl", f_3aa->set_ctrl(c->o3aa, c->inst, c->fcount, c->shot));
	STEP("3aa sensor_update_ctl", f_3aa->sensor_update_ctl(c->o3aa, c->inst, c->fcount, c->shot));
	fs = atomic_read(&hw_3aa.fs);
	lib_shot_begin();
	ret = STEP("3aa shot", f_3aa->shot(c->o3aa, &p_3aa, c->shot, 1));
	lib_shot_end();
	if (!ret)
		wait_start(&hw_3aa, fs);
	if (ret || !wait_event_timeout(hw_wait, atomic_read(&hw_3aa.fe) != fe, HZ / 2)) {
		pr_err_ratelimited("isp-m2m: 3AA frame %u failed (%d)\n", c->fcount, ret);
		if (!ctx->errors)
			trace_dump();
		return -EIO;
	}
	lib_idle();
	STEP("3aa get_meta", f_3aa->get_meta(c->o3aa, c->inst, c->fcount, c->shot));
	af_result(ctx, c);
	t1 = ktime_get_ns();

	if (dump_blob.data && ctx->frames == 30)
		memcpy_fromio(dump_blob.data, regs[CHAIN], SZ_64K);
	if (skip_isp) {
		ctx->frames++;
		return 0;
	}
	mcsc_setup(ctx->in.width, ctx->in.height, ctx->out.width, ctx->out.height,
		   ctx->out.bytesperline, ctx->nv12_dva);
	sfe = atomic_read(&mcsc_fe);
	serr = atomic_read(&mcsc_err);
	fe = atomic_read(&hw_isp.fe);
	fimc_is_scaler_start(mcsc, M);
	STEP("isp set_ctrl", f_isp->set_ctrl(c->oisp, c->inst, c->fcount, c->shot));
	fs = atomic_read(&hw_isp.fs);
	lib_shot_begin();
	ret = STEP("isp shot", f_isp->shot(c->oisp, &p_isp, c->shot, 1));
	lib_shot_end();
	if (!ret)
		wait_start(&hw_isp, fs);
	if (ret || !wait_event_timeout(hw_wait, atomic_read(&mcsc_fe) != sfe &&
				       atomic_read(&hw_isp.fe) != fe, HZ / 2)) {
		pr_err_ratelimited("isp-m2m: ISP frame %u failed (%d), isp fe %d, scaler fs %d fe %d\n",
				   c->fcount, ret, atomic_read(&hw_isp.fe) - fe,
				   atomic_read(&mcsc_fs), atomic_read(&mcsc_fe) - sfe);
		{
			u32 hl, vl;

			fimc_is_scaler_get_input_status(mcsc, M, &hl, &vl);
			pr_err_ratelimited("isp-m2m: scaler input at %u,%u, status %x, gctrl %x %x; 3aa irqs %d %d isp irqs %d %d\n",
					   hl, vl, fimc_is_scaler_get_intr_status(mcsc, M),
					   readl(mcsc), readl(mcsc + 4),
					   atomic_read(&lib_irqs[CHAIN][0].count),
					   atomic_read(&lib_irqs[CHAIN][1].count),
					   atomic_read(&lib_irqs[2 + CHAIN][0].count),
					   atomic_read(&lib_irqs[2 + CHAIN][1].count));
		}
		if (!ctx->errors)
			trace_dump();
		mcsc_reset();
		return -EIO;
	}
	lib_idle();
	t2 = ktime_get_ns();
	cam_apply(c);

	va = vb2_plane_vaddr(db, 0);
	if (!va)
		return -EFAULT;
	dma_sync_single_for_cpu(&pdev->dev, ctx->nv12_dva, ctx->nv12_size, DMA_FROM_DEVICE);
	if (dbuf)
		dma_buf_begin_cpu_access(dbuf, DMA_TO_DEVICE);
	memcpy(va, ctx->nv12, ctx->out.sizeimage);
	if (show_af) {
		u32 mean;

		c3.sharp = af_contrast(ctx->nv12, ctx->out.width, ctx->out.height,
				       ctx->out.bytesperline, &mean);
	}
	af_run(c, src->vb2_buf.timestamp, ctx->nv12, ctx->out.width, ctx->out.height,
	       ctx->out.bytesperline);
	if (dbuf)
		dma_buf_end_cpu_access(dbuf, DMA_TO_DEVICE);
	dma_sync_single_for_device(&pdev->dev, ctx->nv12_dva, ctx->nv12_size, DMA_FROM_DEVICE);

	ctx->t3aa += t1 - t0;
	ctx->tisp += t2 - t1;
	ctx->tcopy += ktime_get_ns() - t2;
	if (++ctx->frames % 100 == 0 || ctx->frames == 1 || verbose)
		pr_info("isp-m2m: %u frames, avg us 3AA %llu ISP+scaler %llu copy %llu; exposure %u us gain %u -> %u us %u, lens %d, scaler errors %d; companion irqs %u reads %u bad %u set_af %u\n",
			ctx->frames, div_u64(ctx->t3aa, ctx->frames * 1000),
			div_u64(ctx->tisp, ctx->frames * 1000),
			div_u64(ctx->tcopy, ctx->frames * 1000), c->cur.exp, c->cur.again,
			c->req.exp, c->req.again, c->pos, atomic_read(&mcsc_err),
			c3.n_irq, c3.n_stat, c3.n_bad, c3.n_af);
	return atomic_read(&mcsc_err) != serr ? -EIO : 0;
}

static void isp_work(struct kthread_work *work)
{
	struct isp_ctx *ctx = container_of(work, struct isp_ctx, work);
	struct vb2_v4l2_buffer *src = v4l2_m2m_src_buf_remove(ctx->fh.m2m_ctx);
	struct vb2_v4l2_buffer *dst = v4l2_m2m_dst_buf_remove(ctx->fh.m2m_ctx);
	int ret = isp_frame(ctx, src, dst);

	if (ret)
		ctx->errors++;
	v4l2_m2m_buf_copy_metadata(src, dst);
	dst->sequence = ctx->frames;
	vb2_set_plane_payload(&dst->vb2_buf, 0, ret ? 0 : ctx->out.sizeimage);
	v4l2_m2m_buf_done(src, VB2_BUF_STATE_DONE);
	v4l2_m2m_buf_done(dst, ret ? VB2_BUF_STATE_ERROR : VB2_BUF_STATE_DONE);
	v4l2_m2m_job_finish(ctx->dev->m2m, ctx->fh.m2m_ctx);
}

/* ---- V4L2 --------------------------------------------------------------- */

#define to_ctx(file) container_of(file_to_v4l2_fh(file), struct isp_ctx, fh)

static void isp_device_run(void *priv)
{
	kthread_queue_work(worker, &((struct isp_ctx *)priv)->work);
}

static const struct v4l2_m2m_ops isp_m2m_ops = { .device_run = isp_device_run };

static void fmt_in(struct v4l2_pix_format *p)
{
	p->width = ALIGN(clamp(p->width, 640U, 4032U), 8);
	p->height = ALIGN(clamp(p->height, 480U, 3024U), 2);
	p->pixelformat = V4L2_PIX_FMT_SGRBG10;
	p->field = V4L2_FIELD_NONE;
	p->bytesperline = p->width * 2;
	p->sizeimage = p->bytesperline * p->height;
	p->colorspace = V4L2_COLORSPACE_RAW;
}

static void fmt_out(struct isp_ctx *ctx, struct v4l2_pix_format *p)
{
	p->width = ALIGN(clamp(p->width, ALIGN(ctx->in.width / 16, 16), ctx->in.width), 2);
	p->height = ALIGN(clamp(p->height, ALIGN(ctx->in.height / 16, 2), ctx->in.height), 2);
	p->pixelformat = V4L2_PIX_FMT_NV12;
	p->field = V4L2_FIELD_NONE;
	p->bytesperline = ALIGN(p->width, 64);
	p->sizeimage = p->bytesperline * p->height * 3 / 2;
	p->colorspace = V4L2_COLORSPACE_SRGB;
	p->ycbcr_enc = V4L2_YCBCR_ENC_601;
	p->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	p->xfer_func = V4L2_XFER_FUNC_SRGB;
}

static int isp_querycap(struct file *file, void *priv, struct v4l2_capability *cap)
{
	strscpy(cap->driver, "exynos8895-isp", sizeof(cap->driver));
	strscpy(cap->card, "exynos8895-isp", sizeof(cap->card));
	strscpy(cap->bus_info, "platform:exynos8895-isp", sizeof(cap->bus_info));
	return 0;
}

static int isp_enum_cap(struct file *file, void *priv, struct v4l2_fmtdesc *f)
{
	if (f->index)
		return -EINVAL;
	f->pixelformat = V4L2_PIX_FMT_NV12;
	return 0;
}

static int isp_enum_out(struct file *file, void *priv, struct v4l2_fmtdesc *f)
{
	if (f->index)
		return -EINVAL;
	f->pixelformat = V4L2_PIX_FMT_SGRBG10;
	return 0;
}

static int isp_enum_framesizes(struct file *file, void *priv, struct v4l2_frmsizeenum *f)
{
	bool in = f->pixel_format == V4L2_PIX_FMT_SGRBG10;
	struct v4l2_pix_format lo = { .width = 1, .height = 1 };
	struct v4l2_pix_format hi = { .width = 65535, .height = 65535 };

	if (f->index || (!in && f->pixel_format != V4L2_PIX_FMT_NV12))
		return -EINVAL;
	if (in) {
		fmt_in(&lo);
		fmt_in(&hi);
	} else {
		fmt_out(to_ctx(file), &lo);
		fmt_out(to_ctx(file), &hi);
	}
	f->type = V4L2_FRMSIZE_TYPE_STEPWISE;
	f->stepwise = (struct v4l2_frmsize_stepwise) { lo.width, hi.width, 2,
						       lo.height, hi.height, 2 };
	return 0;
}

static int isp_g_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	struct isp_ctx *ctx = to_ctx(file);

	f->fmt.pix = V4L2_TYPE_IS_OUTPUT(f->type) ? ctx->in : ctx->out;
	return 0;
}

static int isp_try_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	if (V4L2_TYPE_IS_OUTPUT(f->type))
		fmt_in(&f->fmt.pix);
	else
		fmt_out(to_ctx(file), &f->fmt.pix);
	return 0;
}

static int isp_s_fmt(struct file *file, void *priv, struct v4l2_format *f)
{
	struct isp_ctx *ctx = to_ctx(file);

	if (vb2_is_busy(v4l2_m2m_get_vq(ctx->fh.m2m_ctx, f->type)))
		return -EBUSY;
	isp_try_fmt(file, priv, f);
	if (V4L2_TYPE_IS_OUTPUT(f->type)) {
		ctx->in = f->fmt.pix;
		if (!vb2_is_busy(v4l2_m2m_get_vq(ctx->fh.m2m_ctx, V4L2_BUF_TYPE_VIDEO_CAPTURE)))
			fmt_out(ctx, &ctx->out);
	} else {
		ctx->out = f->fmt.pix;
	}
	return 0;
}

static const struct v4l2_ioctl_ops isp_ioctl_ops = {
	.vidioc_querycap = isp_querycap,
	.vidioc_enum_fmt_vid_cap = isp_enum_cap,
	.vidioc_enum_fmt_vid_out = isp_enum_out,
	.vidioc_enum_framesizes = isp_enum_framesizes,
	.vidioc_g_fmt_vid_cap = isp_g_fmt,
	.vidioc_g_fmt_vid_out = isp_g_fmt,
	.vidioc_try_fmt_vid_cap = isp_try_fmt,
	.vidioc_try_fmt_vid_out = isp_try_fmt,
	.vidioc_s_fmt_vid_cap = isp_s_fmt,
	.vidioc_s_fmt_vid_out = isp_s_fmt,
	.vidioc_reqbufs = v4l2_m2m_ioctl_reqbufs,
	.vidioc_querybuf = v4l2_m2m_ioctl_querybuf,
	.vidioc_qbuf = v4l2_m2m_ioctl_qbuf,
	.vidioc_dqbuf = v4l2_m2m_ioctl_dqbuf,
	.vidioc_prepare_buf = v4l2_m2m_ioctl_prepare_buf,
	.vidioc_create_bufs = v4l2_m2m_ioctl_create_bufs,
	.vidioc_expbuf = v4l2_m2m_ioctl_expbuf,
	.vidioc_streamon = v4l2_m2m_ioctl_streamon,
	.vidioc_streamoff = v4l2_m2m_ioctl_streamoff,
};

static int isp_queue_setup(struct vb2_queue *q, unsigned int *nbuf, unsigned int *nplanes,
			   unsigned int sizes[], struct device *devs[])
{
	struct isp_ctx *ctx = vb2_get_drv_priv(q);
	u32 size = V4L2_TYPE_IS_OUTPUT(q->type) ? ctx->in.sizeimage : ctx->out.sizeimage;

	if (*nplanes)
		return sizes[0] < size ? -EINVAL : 0;
	*nplanes = 1;
	sizes[0] = size;
	return 0;
}

static int isp_buf_prepare(struct vb2_buffer *vb)
{
	struct isp_ctx *ctx = vb2_get_drv_priv(vb->vb2_queue);
	u32 size = V4L2_TYPE_IS_OUTPUT(vb->type) ? ctx->in.sizeimage : ctx->out.sizeimage;

	to_vb2_v4l2_buffer(vb)->field = V4L2_FIELD_NONE;
	return vb2_plane_size(vb, 0) < size ? -EINVAL : 0;
}

static void isp_buf_queue(struct vb2_buffer *vb)
{
	struct isp_ctx *ctx = vb2_get_drv_priv(vb->vb2_queue);

	v4l2_m2m_buf_queue(ctx->fh.m2m_ctx, to_vb2_v4l2_buffer(vb));
}

static void isp_return_bufs(struct vb2_queue *q, enum vb2_buffer_state state)
{
	struct isp_ctx *ctx = vb2_get_drv_priv(q);
	struct vb2_v4l2_buffer *b;

	while ((b = V4L2_TYPE_IS_OUTPUT(q->type) ? v4l2_m2m_src_buf_remove(ctx->fh.m2m_ctx) :
						   v4l2_m2m_dst_buf_remove(ctx->fh.m2m_ctx)))
		v4l2_m2m_buf_done(b, state);
}

/* DVFS of the camera blocks; exynos8895-csis sets the same clocks for a stream */
static void isp_clocks(bool on)
{
	if (!clk_intcam || !clk_cam)
		return;
	clk_set_rate(clk_intcam, on ? 690000000 : IDLE_INTCAM);
	clk_set_rate(clk_cam, on ? 690000000 : IDLE_CAM);
}

/* the buffers between the blocks belong to the queue whose size they have */
static int isp_start_streaming(struct vb2_queue *q, unsigned int count)
{
	struct isp_ctx *ctx = vb2_get_drv_priv(q);

	if (V4L2_TYPE_IS_OUTPUT(q->type)) {
		if (dma_get(&ctx->b3ap, ctx->in.width * ctx->in.height * 3 / 2 +
			    ctx->in.height * 16))
			goto nomem;
		isp_clocks(true);
		ctx->frames = ctx->errors = 0;
		ctx->t3aa = ctx->tisp = ctx->tcopy = 0;
		ctx->cam = NULL;
	} else {
		ctx->nv12_size = PAGE_ALIGN(ctx->out.sizeimage);
		ctx->nv12 = dma_alloc_noncoherent(&pdev->dev, ctx->nv12_size, &ctx->nv12_dva,
						  DMA_FROM_DEVICE, GFP_KERNEL);
		if (!ctx->nv12)
			goto nomem;
	}
	return 0;
nomem:
	isp_return_bufs(q, VB2_BUF_STATE_QUEUED);
	return -ENOMEM;
}

static void isp_stop_streaming(struct vb2_queue *q)
{
	struct isp_ctx *ctx = vb2_get_drv_priv(q);

	/* no job runs any more: v4l2_m2m_streamoff() has cancelled them */
	isp_return_bufs(q, VB2_BUF_STATE_ERROR);
	if (!V4L2_TYPE_IS_OUTPUT(q->type)) {
		if (ctx->nv12)
			dma_free_noncoherent(&pdev->dev, ctx->nv12_size, ctx->nv12,
					     ctx->nv12_dva, DMA_FROM_DEVICE);
		ctx->nv12 = NULL;
		return;
	}
	dma_put(&ctx->b3ap);
	if (ctx->cam && ctx->cam->own_af)
		c3_stop();
	if (ctx->cam && ctx->cam->lens_on) {
		pm_runtime_put(ctx->cam->lens->dev);
		ctx->cam->lens_on = false;
	}
	pr_info("isp-m2m: stopped: %u frames, %u errors\n", ctx->frames, ctx->errors);
	ctx->cam = NULL;
}

static const struct vb2_ops isp_vb2_ops = {
	.queue_setup = isp_queue_setup,
	.buf_prepare = isp_buf_prepare,
	.buf_queue = isp_buf_queue,
	.start_streaming = isp_start_streaming,
	.stop_streaming = isp_stop_streaming,
};

static int isp_queue_init(void *priv, struct vb2_queue *src, struct vb2_queue *dst)
{
	struct isp_ctx *ctx = priv;
	int ret;

	src->type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
	src->mem_ops = &vb2_dma_contig_memops;
	dst->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	dst->mem_ops = &vb2_vmalloc_memops;	/* Android's buffers are scattered */
	src->io_modes = dst->io_modes = VB2_MMAP | VB2_DMABUF;
	src->drv_priv = dst->drv_priv = ctx;
	src->buf_struct_size = dst->buf_struct_size = sizeof(struct v4l2_m2m_buffer);
	src->ops = dst->ops = &isp_vb2_ops;
	src->timestamp_flags = dst->timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_COPY;
	src->lock = dst->lock = &ctx->dev->lock;
	src->dev = dst->dev = &pdev->dev;
	ret = vb2_queue_init(src);
	return ret ?: vb2_queue_init(dst);
}

static int isp_s_ctrl(struct v4l2_ctrl *ctrl)
{
	struct isp_ctx *ctx = container_of(ctrl->handler, struct isp_ctx, ctrls);

	spin_lock(&ctx->af_lock);
	switch (ctrl->id) {
	case V4L2_CID_FOCUS_AUTO:
		ctx->af_auto = ctrl->val;
		if (ctrl->val)
			ctx->af_single = AF_NONE;
		break;
	case V4L2_CID_AUTO_FOCUS_START:
		ctx->af_start = true;
		ctx->af_single = AF_WAIT;
		ctx->af_since = ktime_get_ns();
		break;
	case V4L2_CID_AUTO_FOCUS_STOP:
		ctx->af_start = false;
		ctx->af_single = AF_NONE;
		break;
	case V4L2_CID_EXYNOS_ISP_AF_AREA:
		memcpy(ctx->af_area, ctrl->p_new.p_u32, sizeof(ctx->af_area));
		break;
	}
	spin_unlock(&ctx->af_lock);
	if (show_af)
		pr_info("isp-m2m: control %s = %d (area %u %u %u %u)\n", ctrl->name,
			ctrl->is_ptr ? 0 : ctrl->val, ctx->af_area[0], ctx->af_area[1],
			ctx->af_area[2], ctx->af_area[3]);
	return 0;
}

static int isp_g_ctrl(struct v4l2_ctrl *ctrl)
{
	struct isp_ctx *ctx = container_of(ctrl->handler, struct isp_ctx, ctrls);

	if (ctrl->id != V4L2_CID_AUTO_FOCUS_STATUS)
		return -EINVAL;
	spin_lock(&ctx->af_lock);
	if (ctx->af_single == AF_WAIT || ctx->af_single == AF_SCAN)
		ctrl->val = V4L2_AUTO_FOCUS_STATUS_BUSY;
	else if (ctx->af_single == AF_DONE)
		ctrl->val = ctx->af_ok ? V4L2_AUTO_FOCUS_STATUS_REACHED :
					 V4L2_AUTO_FOCUS_STATUS_FAILED;
	else if (ctx->af_state == AA_AFSTATE_PASSIVE_SCAN || ctx->af_state == AA_AFSTATE_ACTIVE_SCAN)
		ctrl->val = V4L2_AUTO_FOCUS_STATUS_BUSY;
	else if (ctx->af_state == AA_AFSTATE_PASSIVE_FOCUSED ||
		 ctx->af_state == AA_AFSTATE_FOCUSED_LOCKED)
		ctrl->val = V4L2_AUTO_FOCUS_STATUS_REACHED;
	else if (ctx->af_state > AA_AFSTATE_INACTIVE)
		ctrl->val = V4L2_AUTO_FOCUS_STATUS_FAILED;
	else
		ctrl->val = V4L2_AUTO_FOCUS_STATUS_IDLE;
	spin_unlock(&ctx->af_lock);
	return 0;
}

static const struct v4l2_ctrl_ops isp_ctrl_ops = {
	.s_ctrl = isp_s_ctrl,
	.g_volatile_ctrl = isp_g_ctrl,
};

static const struct v4l2_ctrl_config isp_af_area = {
	.ops = &isp_ctrl_ops,
	.id = V4L2_CID_EXYNOS_ISP_AF_AREA,
	.name = "Focus Area",
	.type = V4L2_CTRL_TYPE_U32,
	.max = 65536,
	.step = 1,
	.dims = { 4 },
};

static int isp_controls(struct isp_ctx *ctx)
{
	struct v4l2_ctrl_handler *h = &ctx->ctrls;

	spin_lock_init(&ctx->af_lock);
	ctx->af_auto = true;
	v4l2_ctrl_handler_init(h, 5);
	v4l2_ctrl_new_std(h, &isp_ctrl_ops, V4L2_CID_FOCUS_AUTO, 0, 1, 1, 1);
	v4l2_ctrl_new_std(h, &isp_ctrl_ops, V4L2_CID_AUTO_FOCUS_START, 0, 0, 0, 0);
	v4l2_ctrl_new_std(h, &isp_ctrl_ops, V4L2_CID_AUTO_FOCUS_STOP, 0, 0, 0, 0);
	ctx->af_status = v4l2_ctrl_new_std(h, &isp_ctrl_ops, V4L2_CID_AUTO_FOCUS_STATUS, 0,
					   V4L2_AUTO_FOCUS_STATUS_BUSY |
					   V4L2_AUTO_FOCUS_STATUS_REACHED |
					   V4L2_AUTO_FOCUS_STATUS_FAILED, 0, 0);
	if (ctx->af_status)
		ctx->af_status->flags |= V4L2_CTRL_FLAG_VOLATILE;
	v4l2_ctrl_new_custom(h, &isp_af_area, NULL);
	ctx->fh.ctrl_handler = h;
	return h->error;
}

static int isp_open(struct file *file)
{
	struct isp_ctx *ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);

	if (!ctx)
		return -ENOMEM;
	ctx->dev = video_drvdata(file);
	v4l2_fh_init(&ctx->fh, &ctx->dev->vdev);
	ctx->in.width = 2016;
	ctx->in.height = 1512;
	fmt_in(&ctx->in);
	ctx->out = ctx->in;
	fmt_out(ctx, &ctx->out);
	kthread_init_work(&ctx->work, isp_work);
	ctx->fh.m2m_ctx = v4l2_m2m_ctx_init(ctx->dev->m2m, ctx, isp_queue_init);
	if (isp_controls(ctx) || IS_ERR(ctx->fh.m2m_ctx)) {
		int ret = PTR_ERR_OR_ZERO(ctx->fh.m2m_ctx) ?: ctx->ctrls.error;

		if (!IS_ERR(ctx->fh.m2m_ctx))
			v4l2_m2m_ctx_release(ctx->fh.m2m_ctx);
		v4l2_ctrl_handler_free(&ctx->ctrls);
		v4l2_fh_exit(&ctx->fh);
		kfree(ctx);
		return ret;
	}
	v4l2_fh_add(&ctx->fh, file);
	return 0;
}

static int isp_release(struct file *file)
{
	struct isp_ctx *ctx = to_ctx(file);

	v4l2_fh_del(&ctx->fh, file);
	mutex_lock(&ctx->dev->lock);
	v4l2_m2m_ctx_release(ctx->fh.m2m_ctx);
	mutex_unlock(&ctx->dev->lock);
	v4l2_ctrl_handler_free(&ctx->ctrls);
	v4l2_fh_exit(&ctx->fh);
	kfree(ctx);
	return 0;
}

static const struct v4l2_file_operations isp_fops = {
	.owner = THIS_MODULE,
	.open = isp_open,
	.release = isp_release,
	.poll = v4l2_m2m_fop_poll,
	.unlocked_ioctl = video_ioctl2,
	.mmap = v4l2_m2m_fop_mmap,
};

static int isp_register(struct isp_dev *d)
{
	int ret;

	mutex_init(&d->lock);
	d->mdev.dev = &pdev->dev;
	strscpy(d->mdev.model, "exynos8895-isp", sizeof(d->mdev.model));
	/* libcamera finds the converter by this name; no driver is bound to pdev */
	strscpy(d->mdev.driver_name, "exynos8895-isp", sizeof(d->mdev.driver_name));
	strscpy(d->v4l2.name, "exynos8895-isp", sizeof(d->v4l2.name));
	media_device_init(&d->mdev);
	d->v4l2.mdev = &d->mdev;
	ret = v4l2_device_register(&pdev->dev, &d->v4l2);
	if (ret)
		return ret;
	d->m2m = v4l2_m2m_init(&isp_m2m_ops);
	if (IS_ERR(d->m2m)) {
		ret = PTR_ERR(d->m2m);
		goto err_v4l2;
	}
	strscpy(d->vdev.name, "exynos8895-isp", sizeof(d->vdev.name));
	d->vdev.fops = &isp_fops;
	d->vdev.ioctl_ops = &isp_ioctl_ops;
	d->vdev.release = video_device_release_empty;
	d->vdev.lock = &d->lock;
	d->vdev.v4l2_dev = &d->v4l2;
	d->vdev.vfl_dir = VFL_DIR_M2M;
	d->vdev.device_caps = V4L2_CAP_VIDEO_M2M | V4L2_CAP_STREAMING;
	video_set_drvdata(&d->vdev, d);
	ret = video_register_device(&d->vdev, VFL_TYPE_VIDEO, -1);
	if (ret)
		goto err_m2m;
	ret = v4l2_m2m_register_media_controller(d->m2m, &d->vdev,
						 MEDIA_ENT_F_PROC_VIDEO_ISP);
	if (ret)
		goto err_vdev;
	ret = media_device_register(&d->mdev);
	if (ret)
		goto err_mc;
	pr_info("isp-m2m: %s\n", video_device_node_name(&d->vdev));
	return 0;
err_mc:
	v4l2_m2m_unregister_media_controller(d->m2m);
err_vdev:
	video_unregister_device(&d->vdev);
err_m2m:
	v4l2_m2m_release(d->m2m);
err_v4l2:
	v4l2_device_unregister(&d->v4l2);
	return ret;
}

static void isp_unregister(struct isp_dev *d)
{
	media_device_unregister(&d->mdev);
	v4l2_m2m_unregister_media_controller(d->m2m);
	video_unregister_device(&d->vdev);
	v4l2_m2m_release(d->m2m);
	v4l2_device_unregister(&d->v4l2);
	media_device_cleanup(&d->mdev);
}

/* ---- module ------------------------------------------------------------- */

struct boot_work { struct kthread_work work; int ret; };

static void boot_fn(struct kthread_work *work)
{
	container_of(work, struct boot_work, work)->ret = lib_boot();
}

static void cleanup_all(void)
{
	int i, j;

	if (mcsc_irq) {
		free_irq(mcsc_irq, isps);
		irq_dispose_mapping(mcsc_irq);
	}
	for (i = 0; i < 7; i++)
		for (j = 0; j < 2; j++)
			if (lib_irqs[i][j].irq) {
				free_irq(lib_irqs[i][j].irq, &lib_irqs[i][j]);
				flush_work(&lib_irqs[i][j].work);
				irq_dispose_mapping(lib_irqs[i][j].irq);
			}
	c3_exit();
	if (!IS_ERR_OR_NULL(worker))
		kthread_destroy_worker(worker);
	for (i = 0; i < N_TASKS; i++)
		if (!IS_ERR_OR_NULL(tasks[i].worker))
			kthread_destroy_worker(tasks[i].worker);
	if (clk_intcam && clk_cam) {
		clk_disable_unprepare(clk_cam);
		clk_disable_unprepare(clk_intcam);
	}
	for (i = 0; i < ARRAY_SIZE(regs); i++)
		if (regs[i])
			iounmap(regs[i]);
	if (mcsc)
		iounmap(mcsc);
	if (cam_sysreg)
		iounmap(cam_sysreg);
	lib_unmap();
	if (taaisp_pool) {
		struct taaisp_buf *b, *t;

		list_for_each_entry_safe(b, t, &taaisp_bufs, list) {
			gen_pool_free(taaisp_pool, b->kva, b->size);
			kfree(b);
		}
		gen_pool_destroy(taaisp_pool);
	}
	if (taaisp_kva)
		dma_free_coherent(&pdev->dev, TAAISP_SIZE, taaisp_kva, taaisp_dva);
	for (i = 0; i < ARRAY_SIZE(cams); i++) {
		if (cams[i].black)
			v4l2_ctrl_s_ctrl(cams[i].black, cams[i].black->default_value);
		vfree(cams[i].setfile);
		vfree(cams[i].cal);
		kvfree(cams[i].shot);
	}
	if (!IS_ERR_OR_NULL(pdev))
		platform_device_unregister(pdev);
}

static int mcsc_init(void)
{
	struct irq_fwspec f = { .param_count = 3, .param = { 0, 275, IRQ_TYPE_LEVEL_HIGH } };
	struct device_node *gic = of_find_compatible_node(NULL, NULL, "arm,gic-400");
	int ret;

	mcsc = ioremap(0x12c50000, SZ_64K);
	cam_sysreg = ioremap(0x12c20000, SZ_64K);
	if (!mcsc || !cam_sysreg)
		return -ENOMEM;
	if (mcsc_reset())
		return -EIO;
	f.fwnode = of_fwnode_handle(gic);
	mcsc_irq = irq_create_fwspec_mapping(&f);
	of_node_put(gic);
	ret = mcsc_irq ? request_irq(mcsc_irq, mcsc_isr, 0, "isp-mcsc", isps) : -ENXIO;
	if (ret)
		mcsc_irq = 0;
	else
		irq_set_affinity(mcsc_irq, cpumask_of(ISP_CPU));
	return ret;
}

/*
 * Nothing here switches the power domains of the camera blocks on: the
 * bootloader leaves them on. Reading a register of a block without power is
 * a panic, and this module loads at every boot, so make sure of it.
 */
static int check_power(void)
{
	/* STATUS registers in the PMU, 0xf = on */
	static const struct { const char *name; u32 status; } pds[] = {
		{ "cam", 0x4024 }, { "isphq", 0x4104 }, { "isplp", 0x4124 },
	};
	struct regmap *pmu = syscon_regmap_lookup_by_compatible("samsung,exynos8895-pmu");
	u32 v;
	int i, ret;

	if (IS_ERR(pmu))
		return PTR_ERR(pmu);
	for (i = 0; i < ARRAY_SIZE(pds); i++) {
		ret = regmap_read(pmu, pds[i].status, &v);
		if (ret)
			return ret;
		if ((v & 0xf) != 0xf) {
			pr_err("isp-m2m: power domain %s is off (0x%x)\n", pds[i].name, v);
			return -ENODEV;
		}
	}
	return 0;
}

static int __init isp_m2m_init(void)
{
	static struct boot_work bw;
	char p[128];
	int i, ret;

	ret = check_power();
	if (ret)
		return ret;
	kmm = find_init_mm();
	if (!kmm)
		return -ENOENT;
	pdev = platform_device_register_simple("exynos8895-isp", -1, NULL, 0);
	if (IS_ERR(pdev))
		return PTR_ERR(pdev);
	ret = dma_coerce_mask_and_coherent(&pdev->dev, DMA_BIT_MASK(32));
	if (ret)
		goto err;

	ret = -ENOMEM;
	pages = kvcalloc(LIB_MAP_SIZE >> PAGE_SHIFT, sizeof(*pages), GFP_KERNEL);
	npages = pages ? LIB_MAP_SIZE >> PAGE_SHIFT : 0;
	if (!pages)
		goto err;
	for (i = 0; i < npages; i++) {
		pages[i] = alloc_page(GFP_KERNEL | __GFP_ZERO);
		if (!pages[i])
			goto err;
	}
	taaisp_kva = dma_alloc_coherent(&pdev->dev, TAAISP_SIZE, &taaisp_dva, GFP_KERNEL);
	taaisp_pool = gen_pool_create(6, -1);
	if (!taaisp_kva || !taaisp_pool ||
	    gen_pool_add(taaisp_pool, (ulong)taaisp_kva, TAAISP_SIZE, -1))
		goto err;
	for (i = 0; i < ARRAY_SIZE(cams); i++) {
		cam_find(&cams[i]);
		cams[i].shot = kvzalloc(sizeof(*cams[i].shot), GFP_KERNEL);
		ret = cams[i].shot ? cam_setfile(&cams[i]) : -ENOMEM;
		cam_cal(&cams[i]);
		if (ret)
			goto err;
	}

	ret = apply_to_page_range(kmm, LIB_START, LIB_MAP_SIZE, map_pte, NULL);
	if (ret)
		goto err;
	if (hw_translate(LIB_START) & 1) {
		ret = -EFAULT;
		goto err;
	}
	for (i = 0; i < ARRAY_SIZE(regs); i++)
		regs[i] = ioremap(reg_base[i], SZ_64K);
	snprintf(p, sizeof(p), "%s/fimc_is_lib.bin", fw);
	ret = load_blob(p, LIB_START, SZ_512K + SZ_4M);
	if (ret)
		goto err;
	snprintf(p, sizeof(p), "%s/fimc_is_rta_2l2_3h1.bin", fw);
	ret = load_blob(p, RTA_ADDR, SZ_2M + SZ_1M);
	if (ret)
		goto err;
	find_clocks();
	ret = mcsc_init();
	if (ret)
		goto err;
	ret = tasks_init();
	if (ret)
		goto err;
	ret = c3_init();
	if (ret)
		pr_warn("isp-m2m: no companion: %d\n", ret);
	/*
	 * On the CPU of the interrupts: that one takes them right after a shot,
	 * whatever keeps other CPUs from it.
	 */
	worker = kthread_run_worker_on_cpu(ISP_CPU, 0, "isp_frame");
	if (IS_ERR(worker)) {
		ret = PTR_ERR(worker);
		goto err;
	}
	sched_set_fifo_low(worker->task);
	setup_funcs();
	kthread_init_work(&bw.work, boot_fn);
	kthread_queue_work(worker, &bw.work);
	kthread_flush_work(&bw.work);
	ret = bw.ret;
	if (ret)
		goto err;
	for (; n_isps < ARRAY_SIZE(isps); n_isps++) {
		ret = isp_register(&isps[n_isps]);
		if (ret)
			goto err;
	}
	isp_clocks(false);
	dump_blob.data = kvzalloc(SZ_64K, GFP_KERNEL);
	dump_blob.size = SZ_64K;
	dump_file = debugfs_create_blob("isp8895_3aa", 0400, NULL, &dump_blob);
	c3_log.data = vzalloc(C3_LOG_N * C3_LOG_REC);
	c3_log.size = c3_log.data ? C3_LOG_N * C3_LOG_REC : 0;
	c3_regdump.data = c3.set;
	c3_regdump.size = sizeof(c3.set);
	log_file = debugfs_create_blob("isp8895_af", 0400, NULL, &c3_log);
	regs_file = debugfs_create_blob("isp8895_afregs", 0400, NULL, &c3_regdump);
	return 0;
err:
	pr_err("isp-m2m: init failed: %d\n", ret);
	debugfs_remove(dump_file);
	debugfs_remove(log_file);
	debugfs_remove(regs_file);
	while (n_isps)
		isp_unregister(&isps[--n_isps]);
	cleanup_all();
	kvfree(dump_blob.data);
	vfree(c3_log.data);
	return ret;
}

static void __exit isp_m2m_exit(void)
{
	debugfs_remove(dump_file);
	debugfs_remove(log_file);
	debugfs_remove(regs_file);
	while (n_isps)
		isp_unregister(&isps[--n_isps]);
	cleanup_all();
	kvfree(dump_blob.data);
	vfree(c3_log.data);
}

module_init(isp_m2m_init);
module_exit(isp_m2m_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Exynos 8895 FIMC-IS memory-to-memory ISP");
MODULE_IMPORT_NS("DMA_BUF");

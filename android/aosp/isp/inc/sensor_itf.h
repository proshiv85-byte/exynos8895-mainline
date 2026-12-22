/* extracted from the vendor fimc-is-interface-sensor.h (GPL-2.0) */
#pragma once
#define SENSOR_INTERFACE_MAGIC 0xFEDCBA98
#define NUM_FRAMES 6
#define MAX_EXPOSURE_GAIN_PER_FRAME 3
#define ACTUATOR_MAX_SOFT_LANDING_NUM 32
#define ACTUATOR_MAX_FOCUS_POSITIONS 1024
struct fimc_is_sensor_interface;
enum DIFF_BET_SEN_ISP { DIFF_OTF_DELAY = 0, DIFF_M2M_DELAY = 3 };
typedef enum fimc_is_sensor_adjust_direction_ { SENSOR_ADJUST_TO_SHORT = 1, SENSOR_ADJUST_TO_LONG = 2 } fimc_is_sensor_adjust_direction;
enum exynos_sensor_position {
	SENSOR_POSITION_REAR = 0,
	SENSOR_POSITION_FRONT = 1,
	SENSOR_POSITION_REAR2 = 2,
	SENSOR_POSITION_SECURE = 3,
	SENSOR_POSITION_END
};
enum itf_cis_hdr_stat_status {
	SENSOR_STAT_STATUS_NO_DATA = 0,
	SENSOR_STAT_STATUS_DONE = 1,
};

enum itf_cis_interface {
	ITF_CIS_SMIA = 0,
	ITF_CIS_SMIA_WDR,
	ITF_CIS_MAX,
};

enum itf_vc_buf_data_type {
	VC_BUF_DATA_TYPE_INVALID = -1,
	VC_BUF_DATA_TYPE_PDAF = 0,
	VC_BUF_DATA_TYPE_MIPI_STAT,
	VC_BUF_DATA_TYPE_MAX
};

struct fimc_is_preproc_lemode_set{
	u16 lemode;
	bool every_frame;
};

struct fimc_is_3a_res_to_sensor {
	u32 hdr_ratio;
	u32 red_gain;
	u32 green_gain;
	u32 blue_gain;
	u32 hdr_enabled;
	u32 hdr_state;
	u32 thermal_mode;
	bool video_mode;
};

struct fimc_is_long_term_expo_mode {
	u32 expo[2];
	u32 tgain[2];
	u32 again[2];
	u32 dgain[2];
	bool sen_strm_off_on_enable;
	u32 sen_strm_off_on_step;
	u32 frm_num_strm_off_on[2];
	u32 frm_num_strm_off_on_interval;
	struct fimc_is_preproc_lemode_set lemode_set;
	/* Back up now line_length_pck when start LTE mode */
	u32 pre_line_length_pck;
	/* Control to frame_interval in sensor driver when LTE mode */
	u32 frame_interval;
};

struct fimc_is_cis_interface_ops {
	int (*get_)(struct fimc_is_sensor_interface *itf);

	int (*request_reset_interface)(struct fimc_is_sensor_interface *itf,
					u32 exposure,
					u32 total_gain,
					u32 analog_gain,
					u32 digital_gain);

	int (*get_calibrated_size)(struct fimc_is_sensor_interface *itf,
					u32 *width,
					u32 *height);

	int (*get_bayer_order)(struct fimc_is_sensor_interface *itf,
					u32 *bayer_order);

	u32 (*get_min_exposure_time)(struct fimc_is_sensor_interface *itf);
	u32 (*get_max_exposure_time)(struct fimc_is_sensor_interface *itf);
	u32 (*get_min_analog_gain)(struct fimc_is_sensor_interface *itf);
	u32 (*get_max_analog_gain)(struct fimc_is_sensor_interface *itf);
	u32 (*get_min_digital_gain)(struct fimc_is_sensor_interface *itf);
	u32 (*get_max_digital_gain)(struct fimc_is_sensor_interface *itf);

	u32 (*get_vsync_count)(struct fimc_is_sensor_interface *itf);
	u32 (*get_vblank_count)(struct fimc_is_sensor_interface *itf);
	bool (*is_vvalid_period)(struct fimc_is_sensor_interface *itf);

	int (*request_exposure)(struct fimc_is_sensor_interface *itf,
				u32 long_exposure,
				u32 short_exposure);

	int (*adjust_exposure)(struct fimc_is_sensor_interface *itf,
				u32 long_exposure,
				u32 short_exposure,
				u32 *available_long_exposure,
				u32 *available_short_exposure,
				fimc_is_sensor_adjust_direction adjust_direction);

	int (*get_next_frame_timing)(struct fimc_is_sensor_interface *itf,
					u32 *long_exposure,
					u32 *short_exposure,
					u32 *frame_period,
					u64 *line_period);

	int (*get_frame_timing)(struct fimc_is_sensor_interface *itf,
					u32 *long_exposure,
					u32 *short_exposure,
					u32 *frame_period,
					u64 *line_period);

	int (*request_analog_gain)(struct fimc_is_sensor_interface *itf,
					u32 long_analog_gain,
					u32 short_analog_gain);

	int (*request_gain)(struct fimc_is_sensor_interface *itf,
				u32 long_total_gain,
				u32 long_analog_gain,
				u32 long_digital_gain,
				u32 short_total_gain,
				u32 short_analog_gain,
				u32 short_digital_gain);

	int (*adjust_analog_gain)(struct fimc_is_sensor_interface *itf,
					u32 desired_long_analog_gain,
					u32 desired_short_analog_gain,
					u32 *actual_long_gain,
					u32 *actual_short_gain,
					fimc_is_sensor_adjust_direction adjust_direction);

	int (*get_next_analog_gain)(struct fimc_is_sensor_interface *itf,
				u32 *long_analog_gain,
				u32 *short_analog_gain);

	int (*get_analog_gain)(struct fimc_is_sensor_interface *itf,
				u32 *long_analog_gain,
				u32 *short_analog_gain);

	int (*get_next_digital_gain)(struct fimc_is_sensor_interface *itf,
				u32 *long_digital_gain,
				u32 *short_digital_gain);

	int (*get_digital_gain)(struct fimc_is_sensor_interface *itf,
				u32 *long_digital_gain,
				u32 *short_digital_gain);

	bool (*is_actuator_available)(struct fimc_is_sensor_interface *itf);
	bool (*is_flash_available)(struct fimc_is_sensor_interface *itf);
	bool (*is_companion_available)(struct fimc_is_sensor_interface *itf);
	bool (*is_ois_available)(struct fimc_is_sensor_interface *itf);

	int (*get_sensor_frame_timing)(struct fimc_is_sensor_interface *itf,
				u32 *pclk,
				u32 *line_length_pck,
				u32 *frame_length_lines,
				u32 *max_margin_cit);

	int (*get_sensor_cur_size)(struct fimc_is_sensor_interface *itf,
				u32 *cur_width,
				u32 *cur_height);

	int (*get_sensor_max_fps)(struct fimc_is_sensor_interface *itf,
				u32 *max_fps);

	int (*get_sensor_cur_fps)(struct fimc_is_sensor_interface *itf,
				u32 *cur_fps);

	int (*get_hdr_ratio_ctl_by_again)(struct fimc_is_sensor_interface *itf,
				u32 *ctrl_by_again);

	int (*get_sensor_use_dgain)(struct fimc_is_sensor_interface *itf,
				u32 *use_dgain);

	int (*set_alg_reset_flag)(struct fimc_is_sensor_interface *itf,
				bool executed);

	int (*get_sensor_fnum)(struct fimc_is_sensor_interface *itf,
				u32 *fnum);

	int (*set_initial_exposure_of_setfile)(struct fimc_is_sensor_interface *itf,
				u32 expo);

	int (*set_video_mode_of_setfile)(struct fimc_is_sensor_interface *itf,
				bool video_mode);

	int (*get_num_of_frame_per_one_3aa)(struct fimc_is_sensor_interface *itf,
				u32 *num_of_frame);

	int (*get_offset_from_cur_result)(struct fimc_is_sensor_interface *itf,
				u32 *offset);
	int (*set_cur_uctl_list)(struct fimc_is_sensor_interface *itf);

	int (*apply_sensor_setting)(struct fimc_is_sensor_interface *itf);

	/* reset exposure and gain for Flash */
	int (*request_reset_expo_gain)(struct fimc_is_sensor_interface *itf,
					u32 long_expo,
					u32 long_tgain,
					u32 long_again,
					u32 long_dgain,
					u32 short_expo,
					u32 short_tgain,
					u32 short_again,
					u32 short_dgain);
	int (*set_sensor_info_mode_change)(struct fimc_is_sensor_interface *itf,
					u32 long_expo,
					u32 long_again,
					u32 long_dgain,
					u32 expo,
					u32 again,
					u32 dgain);
	int (*update_sensor_dynamic_meta)(struct fimc_is_sensor_interface *itf,
					u32 frame_count,
					camera2_ctl_t *ctrl,
					camera2_dm_t *dm,
					camera2_udm_t *udm);
	int (*copy_sensor_ctl)(struct fimc_is_sensor_interface *itf,
					u32 frame_count,
					camera2_shot_t *shot);

	/* Get sensor module id */
	int (*get_module_id)(struct fimc_is_sensor_interface *itf,
					u32 *module_id);

	/* Get sensor module position */
	int (*get_module_position)(struct fimc_is_sensor_interface *itf,
					enum exynos_sensor_position *real_module);

	/* Set sensor 3a mode - OTF/M2M */
	int (*set_sensor_3a_mode)(struct fimc_is_sensor_interface *itf,
					u32 mode);

	int (*get_initial_exposure_gain_of_sensor)(struct fimc_is_sensor_interface *itf,
			u32 *long_expo,
			u32 *long_again,
			u32 *long_dgain,
			u32 *short_expo,
			u32 *short_again,
			u32 *short_dgain);
};

struct fimc_is_cis_ext_interface_ops {
	int (*get_sensor_hdr_stat)(struct fimc_is_sensor_interface *itf,
			enum itf_cis_hdr_stat_status *status);

	int (*set_3a_alg_res_to_sens)(struct fimc_is_sensor_interface *itf,
			struct fimc_is_3a_res_to_sensor *sensor_setting);

	/* In order to change a current CIS mode when an user select the WDR (long and short exposure) mode or the normal AE mo */
	int (*change_cis_mode)(struct fimc_is_sensor_interface *itf,
			enum itf_cis_interface cis_mode);
	u32(*set_adjust_sync)(struct fimc_is_sensor_interface *itf, u32 setsync);
	u32(*request_frame_length_line)(struct fimc_is_sensor_interface *itf, u32 framelengthline);
	int (*request_sensitivity)(struct fimc_is_sensor_interface *itf,
							   u32 sensitivity);
};

struct fimc_is_cis_ext2_interface_ops {
	int (*set_long_term_expo_mode)(struct fimc_is_sensor_interface *itf,
				struct fimc_is_long_term_expo_mode *long_term_expo_mode);
	int (*get_static_mem)(int ctrl_id, void **mem, int *size);
	void *reserved[19];
};

struct fimc_is_cis_event_ops {
	int (*start_of_frame)(struct fimc_is_sensor_interface *itf);
	int (*end_of_frame)(struct fimc_is_sensor_interface *itf);
	int (*apply_frame_settings)(struct fimc_is_sensor_interface *itf);
};

struct fimc_is_actuator_softlanding_table {
	bool enable;
	u32 step_delay;
	u32 position_num;
	u32 virtual_table[ACTUATOR_MAX_SOFT_LANDING_NUM];
	u32 hw_table[ACTUATOR_MAX_SOFT_LANDING_NUM];
};

struct fimc_is_actuator_position_table {
	bool enable;
	u32 hw_table[ACTUATOR_MAX_FOCUS_POSITIONS];
};

struct fimc_is_actuator_interface {
	/* ToDo: consider M2M scenario */
	u32 virtual_pos;
	u32 hw_pos;

	/*
	 * This values are specific information for AF Tick noise
	 * when turning on a camera.
	 */
	bool initialized;

	struct fimc_is_actuator_position_table position_table;
	struct fimc_is_actuator_softlanding_table soft_landing_table;
};

struct fimc_is_actuator_interface_ops {
	int (*set_actuator_position_table) (struct fimc_is_sensor_interface *itf,
					u32 *position_table);
	int (*set_soft_landing_config) (struct fimc_is_sensor_interface *itf,
					u32 step_delay,
					u32 position_num,
					u32 *position_table);
	int (*set_position) (struct fimc_is_sensor_interface *itf, u32 position);

	int (*get_cur_frame_position) (struct fimc_is_sensor_interface *itf, u32 *position);
	int (*get_applied_actual_position) (struct fimc_is_sensor_interface *itf, u32 *position);
	int (*get_prev_frame_position) (struct fimc_is_sensor_interface *itf,
					u32 *position, u32 frame_diff);

	int (*set_af_window_position) (struct fimc_is_sensor_interface *itf,
					u32 left_x, u32 left_y,
					u32 right_x, u32 right_y);

	int (*get_status) (struct fimc_is_sensor_interface *itf, u32 *status);
	int (*copy_lens_ctl)(struct fimc_is_sensor_interface *itf,
					u32 frame_count,
					camera2_shot_t *shot);
};

struct fimc_is_flash_expo_gain {
	u32 expo[2];
	u32 tgain[2];
	u32 again[2];
	u32 dgain[2];
	u32 long_expo[2];
	u32 long_tgain[2];
	u32 long_again[2];
	u32 long_dgain[2];
	u32 short_expo[2];
	u32 short_tgain[2];
	u32 short_again[2];
	u32 short_dgain[2];
	bool pre_fls_ae_reset; /* true: Pre-flash off */
	u32 frm_num_pre_fls; /* If it is set to 100, then Pre-flash is automatically turned off at 100-th frame. */
	bool main_fls_ae_reset; /* true: Main-flash on/off */
	/* If they are set to 200 and 201, then Main-flash sensor settings are applied to a sensor, and the flash is fired at 200-th frame.
	   After the Main-flash, ambient exposure and gains are set to the sensor at 201-th frame. */
	u32 frm_num_main_fls[2];
	u32 main_fls_strm_on_off_step; /* 0: main/pre-flash exposure and gains, 1: ambient exposure and gains */
};

struct fimc_is_flash_interface_ops {
	int (*request_flash)(struct fimc_is_sensor_interface *itf,
				u32 mode,
				bool on,
				u32 intensity,
				u32 time);
	int (*request_flash_expo_gain)(struct fimc_is_sensor_interface *itf,
				struct fimc_is_flash_expo_gain *flash_ae);
	int (*update_flash_dynamic_meta)(struct fimc_is_sensor_interface *itf,
					u32 frame_count,
					camera2_ctl_t *ctrl,
					camera2_dm_t *dm,
					camera2_udm_t *udm);
	int (*copy_flash_ctl)(struct fimc_is_sensor_interface *itf,
					u32 frame_count,
					camera2_shot_t *shot);
};

struct fimc_is_csi_interface_ops {
	int (*get_vc_dma_buf)(struct fimc_is_sensor_interface *itf,
				enum itf_vc_buf_data_type data_type,
				u32 *buf_index,
				u64 *buf_addr,
				u32 *frame_count);
	int (*put_vc_dma_buf)(struct fimc_is_sensor_interface *itf,
				enum itf_vc_buf_data_type data_type,
				u32 index);
	int (*get_vc_dma_buf_size)(struct fimc_is_sensor_interface *itf,
				enum itf_vc_buf_data_type data_type,
				u32 *width,
				u32 *height,
				u32 *element_size);
	int (*get_vc_dma_buf_max_size)(struct fimc_is_sensor_interface *itf,
				enum itf_vc_buf_data_type data_type,
				u32 *width,
				u32 *height,
				u32 *element_size);
	int (*reserved[4])(struct fimc_is_sensor_interface *itf);
};

struct fimc_is_dual_interface_ops {
        int (*get_sensor_state)(struct fimc_is_sensor_interface *itf);
        int (*get_reuse_3a_state)(struct fimc_is_sensor_interface *itf,
                        u32 *position, u32 *ae_exposure, u32 *ae_deltaev, bool is_clear);
        int (*set_reuse_ae_exposure)(struct fimc_is_sensor_interface *itf,
                        u32 ae_exposure, u32 ae_deltaev);
        int (*reserved[2])(struct fimc_is_sensor_interface *itf);
};

struct fimc_is_sensor_interface {
	u32					magic;
	struct fimc_is_cis_interface_ops	cis_itf_ops;
	struct fimc_is_cis_event_ops		cis_evt_ops;
	struct fimc_is_actuator_interface	actuator_itf;
	struct fimc_is_actuator_interface_ops	actuator_itf_ops;
	struct fimc_is_flash_interface_ops	flash_itf_ops;

	bool			vsync_flag;
	bool			otf_flag_3aa;
	/* Different frame count between sensor and ISP */
	enum DIFF_BET_SEN_ISP	diff_bet_sen_isp;
	enum itf_cis_interface	cis_mode;

	u32			total_gain[MAX_EXPOSURE_GAIN_PER_FRAME][NUM_FRAMES];
	u32			analog_gain[MAX_EXPOSURE_GAIN_PER_FRAME][NUM_FRAMES];
	u32			digital_gain[MAX_EXPOSURE_GAIN_PER_FRAME][NUM_FRAMES];
	u32			exposure[MAX_EXPOSURE_GAIN_PER_FRAME][NUM_FRAMES];

	u32			flash_mode[NUM_FRAMES];
	u32			flash_intensity[NUM_FRAMES];
	u32			flash_firing_duration[NUM_FRAMES];
	struct fimc_is_cis_ext_interface_ops	cis_ext_itf_ops;
	struct fimc_is_csi_interface_ops	csi_itf_ops;
	/* Add interface for LTE mode */
	struct fimc_is_cis_ext2_interface_ops	cis_ext2_itf_ops;
	/* Add interface for DUAL scenario */
	struct fimc_is_dual_interface_ops	dual_itf_ops;
};


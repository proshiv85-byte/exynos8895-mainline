/* extracted from the vendor fimc-is-interface-ddk.h (GPL-2.0) */
#pragma once
enum lib_cb_event_type {
	LIB_EVENT_CONFIG_LOCK		= 1,
	LIB_EVENT_FRAME_START		= 2,
	LIB_EVENT_FRAME_END		= 3,
	LIB_EVENT_DMA_A_OUT_DONE	= 4,
	LIB_EVENT_DMA_B_OUT_DONE	= 5,
	LIB_EVENT_FRAME_START_ISR	= 6,
	LIB_EVENT_ERROR_CIN_OVERFLOW	= 7,
	LIB_EVENT_ERROR_CIN_COLUMN	= 8,
	LIB_EVENT_ERROR_CIN_LINE	= 9,
	LIB_EVENT_ERROR_CIN_TOTAL_SIZE	= 10,
	LIB_EVENT_ERROR_COUT_OVERFLOW	= 11,
	LIB_EVENT_ERROR_COUT_COLUMN	= 12,
	LIB_EVENT_ERROR_COUT_LINE	= 13,
	LIB_EVENT_ERROR_COUT_TOTAL_SIZE	= 14,
	LIB_EVENT_END
};
struct taa_param_set {
	struct param_sensor_config	sensor_config;
	struct param_otf_input		otf_input;
	struct param_dma_input		dma_input;
	struct param_dma_input		ddma_input;	/* deprecated */
	struct param_otf_output		otf_output;
	struct param_dma_output		dma_output_before_bds;
	struct param_dma_output		dma_output_after_bds;
	struct param_dma_output		ddma_output;	/* deprecated */
#if 0 /* #ifdef SOC_DRC *//* DRC is controlled by library */
	bool				drc_en;
	u32				drc_grid0_dvaddr;
	u32				drc_grid1_dvaddr;
#endif
	u32				input_dva[FIMC_IS_MAX_PLANES];
	u32				output_dva_before_bds[FIMC_IS_MAX_PLANES];
	u32				output_dva_after_bds[FIMC_IS_MAX_PLANES];

	u32				instance_id;
	u32				fcount;
	bool				reprocessing;
};
struct isp_param_set {
	struct taa_param_set		*taa_param;
	struct param_otf_input		otf_input;
	struct param_dma_input		dma_input;
	struct param_dma_input		vdma3_input;	/* deprecated */
	struct param_otf_output		otf_output;
	struct param_dma_output		dma_output_chunk;
	struct param_dma_output		dma_output_yuv;
#if 0 /* #ifdef SOC_DRC *//* DRC is controlled by library */
	struct param_grid_dma_input	*drc_grid_input;
#endif
	u32				input_dva[FIMC_IS_MAX_PLANES];
	u32				output_dva_chunk[FIMC_IS_MAX_PLANES];
	u32				output_dva_yuv[FIMC_IS_MAX_PLANES];

	u32				instance_id;
	u32				fcount;
	bool				reprocessing;
};
struct lib_callback_func {
	void (*camera_callback)(void *hw_ip, enum lib_cb_event_type event_id,
		u32 instance_id, void *data);
	void (*io_callback)(void *hw_ip, enum lib_cb_event_type event_id,
		u32 instance_id);
};
struct lib_tune_set {
	u32 index;
	ulong addr;
	u32 size;
	int decrypt_flag;
};
struct cal_info {
	u32 data[16];
};
struct lib_system_config {
	u32 overflow_recovery;	/* 0: do not execute recovery, 1: execute recovery */
	u32 reserved[9];
};
struct lib_interface_func {
	int (*chain_create)(u32 chain_id, ulong addr, u32 offset,
		const struct lib_callback_func *cb);
	int (*object_create)(void **pobject, u32 obj_info, void *hw);
	int (*chain_destroy)(u32 chain_id);
	int (*object_destroy)(void *object, u32 sensor_id);
	int (*stop)(void *object, u32 instance_id);
	int (*reset)(u32 chain_id);
	int (*set_param)(void *object, void *param_set);
	int (*set_ctrl)(void *object, u32 instance, u32 frame_number,
		struct camera2_shot *shot);
	int (*shot)(void *object, void *param_set, struct camera2_shot *shot, u32 num_buffers);
	int (*get_meta)(void *object, u32 instance, u32 frame_number,
		struct camera2_shot *shot);
	int (*create_tune_set)(void *isp_object, u32 instance, struct lib_tune_set *set);
	int (*apply_tune_set)(void *isp_object, u32 instance_id, u32 index);
	int (*delete_tune_set)(void *isp_object, u32 instance_id, u32 index);
	int (*set_parameter_flash)(void *object, struct param_isp_flash *p_flash);
	int (*set_parameter_af)(void *isp_object, struct param_isp_aa *param_aa,
		u32 frame_number, u32 instance);
	int (*load_cal_data)(void *isp_object, u32 instance_id, ulong kvaddr);
	int (*get_cal_data)(void *isp_object, u32 instance_id,
		struct cal_info *data, int type);
	int (*sensor_info_mode_chg)(void *isp_object, u32 instance_id,
		struct camera2_shot *shot);
	int (*sensor_update_ctl)(void *isp_object, u32 instance_id,
		u32 frame_count, struct camera2_shot *shot);
	int (*set_system_config)(struct lib_system_config *config);
};

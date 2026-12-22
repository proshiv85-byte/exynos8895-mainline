/* generated: a logging default for every sensor interface op */
SD(get_)
SD(request_reset_interface)
SD(get_calibrated_size)
SD(get_bayer_order)
SD(get_min_exposure_time)
SD(get_max_exposure_time)
SD(get_min_analog_gain)
SD(get_max_analog_gain)
SD(get_min_digital_gain)
SD(get_max_digital_gain)
SD(get_vsync_count)
SD(get_vblank_count)
SD(is_vvalid_period)
SD(request_exposure)
SD(adjust_exposure)
SD(get_next_frame_timing)
SD(get_frame_timing)
SD(request_analog_gain)
SD(request_gain)
SD(adjust_analog_gain)
SD(get_next_analog_gain)
SD(get_analog_gain)
SD(get_next_digital_gain)
SD(get_digital_gain)
SD(is_actuator_available)
SD(is_flash_available)
SD(is_companion_available)
SD(is_ois_available)
SD(get_sensor_frame_timing)
SD(get_sensor_cur_size)
SD(get_sensor_max_fps)
SD(get_sensor_cur_fps)
SD(get_hdr_ratio_ctl_by_again)
SD(get_sensor_use_dgain)
SD(set_alg_reset_flag)
SD(get_sensor_fnum)
SD(set_initial_exposure_of_setfile)
SD(set_video_mode_of_setfile)
SD(get_num_of_frame_per_one_3aa)
SD(get_offset_from_cur_result)
SD(set_cur_uctl_list)
SD(apply_sensor_setting)
SD(request_reset_expo_gain)
SD(set_sensor_info_mode_change)
SD(update_sensor_dynamic_meta)
SD(copy_sensor_ctl)
SD(get_module_id)
SD(get_module_position)
SD(set_sensor_3a_mode)
SD(get_initial_exposure_gain_of_sensor)
SD(start_of_frame)
SD(end_of_frame)
SD(apply_frame_settings)
SD(set_actuator_position_table)
SD(set_soft_landing_config)
SD(set_position)
SD(get_cur_frame_position)
SD(get_applied_actual_position)
SD(get_prev_frame_position)
SD(set_af_window_position)
SD(get_status)
SD(copy_lens_ctl)
SD(request_flash)
SD(request_flash_expo_gain)
SD(update_flash_dynamic_meta)
SD(copy_flash_ctl)
SD(get_sensor_hdr_stat)
SD(set_3a_alg_res_to_sens)
SD(change_cis_mode)
SD(set_adjust_sync)
SD(request_frame_length_line)
SD(request_sensitivity)
SD(get_vc_dma_buf)
SD(put_vc_dma_buf)
SD(get_vc_dma_buf_size)
SD(get_vc_dma_buf_max_size)
SD(reserved_csi_itf_ops_0)
SD(reserved_csi_itf_ops_1)
SD(reserved_csi_itf_ops_2)
SD(reserved_csi_itf_ops_3)
SD(set_long_term_expo_mode)
SD(get_static_mem)
SD(get_sensor_state)
SD(get_reuse_3a_state)
SD(set_reuse_ae_exposure)
SD(reserved_dual_itf_ops_0)
SD(reserved_dual_itf_ops_1)

static void sensor_defaults(struct fimc_is_sensor_interface *itf)
{
	itf->cis_itf_ops.get_ = (void *)sd_get_;
	itf->cis_itf_ops.request_reset_interface = (void *)sd_request_reset_interface;
	itf->cis_itf_ops.get_calibrated_size = (void *)sd_get_calibrated_size;
	itf->cis_itf_ops.get_bayer_order = (void *)sd_get_bayer_order;
	itf->cis_itf_ops.get_min_exposure_time = (void *)sd_get_min_exposure_time;
	itf->cis_itf_ops.get_max_exposure_time = (void *)sd_get_max_exposure_time;
	itf->cis_itf_ops.get_min_analog_gain = (void *)sd_get_min_analog_gain;
	itf->cis_itf_ops.get_max_analog_gain = (void *)sd_get_max_analog_gain;
	itf->cis_itf_ops.get_min_digital_gain = (void *)sd_get_min_digital_gain;
	itf->cis_itf_ops.get_max_digital_gain = (void *)sd_get_max_digital_gain;
	itf->cis_itf_ops.get_vsync_count = (void *)sd_get_vsync_count;
	itf->cis_itf_ops.get_vblank_count = (void *)sd_get_vblank_count;
	itf->cis_itf_ops.is_vvalid_period = (void *)sd_is_vvalid_period;
	itf->cis_itf_ops.request_exposure = (void *)sd_request_exposure;
	itf->cis_itf_ops.adjust_exposure = (void *)sd_adjust_exposure;
	itf->cis_itf_ops.get_next_frame_timing = (void *)sd_get_next_frame_timing;
	itf->cis_itf_ops.get_frame_timing = (void *)sd_get_frame_timing;
	itf->cis_itf_ops.request_analog_gain = (void *)sd_request_analog_gain;
	itf->cis_itf_ops.request_gain = (void *)sd_request_gain;
	itf->cis_itf_ops.adjust_analog_gain = (void *)sd_adjust_analog_gain;
	itf->cis_itf_ops.get_next_analog_gain = (void *)sd_get_next_analog_gain;
	itf->cis_itf_ops.get_analog_gain = (void *)sd_get_analog_gain;
	itf->cis_itf_ops.get_next_digital_gain = (void *)sd_get_next_digital_gain;
	itf->cis_itf_ops.get_digital_gain = (void *)sd_get_digital_gain;
	itf->cis_itf_ops.is_actuator_available = (void *)sd_is_actuator_available;
	itf->cis_itf_ops.is_flash_available = (void *)sd_is_flash_available;
	itf->cis_itf_ops.is_companion_available = (void *)sd_is_companion_available;
	itf->cis_itf_ops.is_ois_available = (void *)sd_is_ois_available;
	itf->cis_itf_ops.get_sensor_frame_timing = (void *)sd_get_sensor_frame_timing;
	itf->cis_itf_ops.get_sensor_cur_size = (void *)sd_get_sensor_cur_size;
	itf->cis_itf_ops.get_sensor_max_fps = (void *)sd_get_sensor_max_fps;
	itf->cis_itf_ops.get_sensor_cur_fps = (void *)sd_get_sensor_cur_fps;
	itf->cis_itf_ops.get_hdr_ratio_ctl_by_again = (void *)sd_get_hdr_ratio_ctl_by_again;
	itf->cis_itf_ops.get_sensor_use_dgain = (void *)sd_get_sensor_use_dgain;
	itf->cis_itf_ops.set_alg_reset_flag = (void *)sd_set_alg_reset_flag;
	itf->cis_itf_ops.get_sensor_fnum = (void *)sd_get_sensor_fnum;
	itf->cis_itf_ops.set_initial_exposure_of_setfile = (void *)sd_set_initial_exposure_of_setfile;
	itf->cis_itf_ops.set_video_mode_of_setfile = (void *)sd_set_video_mode_of_setfile;
	itf->cis_itf_ops.get_num_of_frame_per_one_3aa = (void *)sd_get_num_of_frame_per_one_3aa;
	itf->cis_itf_ops.get_offset_from_cur_result = (void *)sd_get_offset_from_cur_result;
	itf->cis_itf_ops.set_cur_uctl_list = (void *)sd_set_cur_uctl_list;
	itf->cis_itf_ops.apply_sensor_setting = (void *)sd_apply_sensor_setting;
	itf->cis_itf_ops.request_reset_expo_gain = (void *)sd_request_reset_expo_gain;
	itf->cis_itf_ops.set_sensor_info_mode_change = (void *)sd_set_sensor_info_mode_change;
	itf->cis_itf_ops.update_sensor_dynamic_meta = (void *)sd_update_sensor_dynamic_meta;
	itf->cis_itf_ops.copy_sensor_ctl = (void *)sd_copy_sensor_ctl;
	itf->cis_itf_ops.get_module_id = (void *)sd_get_module_id;
	itf->cis_itf_ops.get_module_position = (void *)sd_get_module_position;
	itf->cis_itf_ops.set_sensor_3a_mode = (void *)sd_set_sensor_3a_mode;
	itf->cis_itf_ops.get_initial_exposure_gain_of_sensor = (void *)sd_get_initial_exposure_gain_of_sensor;
	itf->cis_evt_ops.start_of_frame = (void *)sd_start_of_frame;
	itf->cis_evt_ops.end_of_frame = (void *)sd_end_of_frame;
	itf->cis_evt_ops.apply_frame_settings = (void *)sd_apply_frame_settings;
	itf->actuator_itf_ops.set_actuator_position_table = (void *)sd_set_actuator_position_table;
	itf->actuator_itf_ops.set_soft_landing_config = (void *)sd_set_soft_landing_config;
	itf->actuator_itf_ops.set_position = (void *)sd_set_position;
	itf->actuator_itf_ops.get_cur_frame_position = (void *)sd_get_cur_frame_position;
	itf->actuator_itf_ops.get_applied_actual_position = (void *)sd_get_applied_actual_position;
	itf->actuator_itf_ops.get_prev_frame_position = (void *)sd_get_prev_frame_position;
	itf->actuator_itf_ops.set_af_window_position = (void *)sd_set_af_window_position;
	itf->actuator_itf_ops.get_status = (void *)sd_get_status;
	itf->actuator_itf_ops.copy_lens_ctl = (void *)sd_copy_lens_ctl;
	itf->flash_itf_ops.request_flash = (void *)sd_request_flash;
	itf->flash_itf_ops.request_flash_expo_gain = (void *)sd_request_flash_expo_gain;
	itf->flash_itf_ops.update_flash_dynamic_meta = (void *)sd_update_flash_dynamic_meta;
	itf->flash_itf_ops.copy_flash_ctl = (void *)sd_copy_flash_ctl;
	itf->cis_ext_itf_ops.get_sensor_hdr_stat = (void *)sd_get_sensor_hdr_stat;
	itf->cis_ext_itf_ops.set_3a_alg_res_to_sens = (void *)sd_set_3a_alg_res_to_sens;
	itf->cis_ext_itf_ops.change_cis_mode = (void *)sd_change_cis_mode;
	itf->cis_ext_itf_ops.set_adjust_sync = (void *)sd_set_adjust_sync;
	itf->cis_ext_itf_ops.request_frame_length_line = (void *)sd_request_frame_length_line;
	itf->cis_ext_itf_ops.request_sensitivity = (void *)sd_request_sensitivity;
	itf->csi_itf_ops.get_vc_dma_buf = (void *)sd_get_vc_dma_buf;
	itf->csi_itf_ops.put_vc_dma_buf = (void *)sd_put_vc_dma_buf;
	itf->csi_itf_ops.get_vc_dma_buf_size = (void *)sd_get_vc_dma_buf_size;
	itf->csi_itf_ops.get_vc_dma_buf_max_size = (void *)sd_get_vc_dma_buf_max_size;
	itf->csi_itf_ops.reserved[0] = (void *)sd_reserved_csi_itf_ops_0;
	itf->csi_itf_ops.reserved[1] = (void *)sd_reserved_csi_itf_ops_1;
	itf->csi_itf_ops.reserved[2] = (void *)sd_reserved_csi_itf_ops_2;
	itf->csi_itf_ops.reserved[3] = (void *)sd_reserved_csi_itf_ops_3;
	itf->cis_ext2_itf_ops.set_long_term_expo_mode = (void *)sd_set_long_term_expo_mode;
	itf->cis_ext2_itf_ops.get_static_mem = (void *)sd_get_static_mem;
	itf->dual_itf_ops.get_sensor_state = (void *)sd_get_sensor_state;
	itf->dual_itf_ops.get_reuse_3a_state = (void *)sd_get_reuse_3a_state;
	itf->dual_itf_ops.set_reuse_ae_exposure = (void *)sd_set_reuse_ae_exposure;
	itf->dual_itf_ops.reserved[0] = (void *)sd_reserved_dual_itf_ops_0;
	itf->dual_itf_ops.reserved[1] = (void *)sd_reserved_dual_itf_ops_1;
}

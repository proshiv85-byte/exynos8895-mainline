/* stub for the vendor headers: what the scaler register code needs */
#pragma once
#include <linux/printk.h>
#include <linux/types.h>
#define err_hw(f, ...)	pr_err("isp-mcsc: " f "\n", ##__VA_ARGS__)
#define warn_hw(f, ...)	pr_warn("isp-mcsc: " f, ##__VA_ARGS__)
#define info_hw(f, ...)	pr_info("isp-mcsc: " f, ##__VA_ARGS__)
#define dbg_hw(f, ...)	no_printk(f, ##__VA_ARGS__)
#define sfrinfo(f, ...)	pr_info(f, ##__VA_ARGS__)
enum { DEV_HW_MCSC0, DEV_HW_MCSC1 };
#define MCSC_OUTPUT_SSB	0xF
#include <linux/io.h>
enum mc_scaler_interrupt_map {
	INTR_MC_SCALER_FRAME_END		= 0,
	INTR_MC_SCALER_FRAME_START		= 1,
	INTR_MC_SCALER_WDMA_FINISH		= 2,
	INTR_MC_SCALER_CORE_FINISH		= 3,
	INTR_MC_SCALER_SHADOW_HW_TRIGGER	= 4,
	INTR_MC_SCALER_SHADOW_TRIGGER		= 5,
	INTR_MC_SCALER_INPUT_HORIZONTAL_OVF	= 7,
	INTR_MC_SCALER_INPUT_HORIZONTAL_UNF	= 8,
	INTR_MC_SCALER_INPUT_VERTICAL_OVF	= 9,
	INTR_MC_SCALER_INPUT_VERTICAL_UNF	= 10,
	INTR_MC_SCALER_OUTSTALL			= 11,
	INTR_MC_SCALER_OVERFLOW			= 12
};

# SPDX-License-Identifier: GPL-2.0
# The ISP of the Exynos 8895 as a V4L2 memory-to-memory device; built by
# android/aosp/build-kernel.sh. inc/ and mcsc/ are from Samsung's GPL kernel
# (drivers/media/platform/exynos/fimc-is2).
obj-m += isp8895.o
isp8895-y := isp_m2m.o mcsc/mcsc_api.o mcsc/mcsc_common.o
ccflags-y += -I$(src)/inc
CFLAGS_isp_m2m.o += -Wframe-larger-than=4096 -Wno-unused-function -fno-toplevel-reorder \
	-Wno-unused-variable -Wno-missing-prototypes -I$(src)/mcsc
CFLAGS_mcsc/mcsc_api.o += -I$(src)/mcsc -Wno-missing-prototypes -Wno-missing-declarations
CFLAGS_mcsc/mcsc_common.o += -I$(src)/mcsc

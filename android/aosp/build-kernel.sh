#!/bin/bash
# Kernel for the AOSP build (android/aosp): the mainline kernel with the
# Android options, its modules, and the universal shim (S8, S8+, Note 8).
#
#   android/aosp/build-kernel.sh    -> out/aosp-kernel/{kernel,modules/}
#
# kernel = shim.bin, the payload of the AOSP boot image (BOARD_PREBUILT kernel
# of device/samsung/exynos8895_mainline). DEV_RECOVERY (default 1): resets of
# the new kernel go to TWRP.
#
# KSU=<KernelSU-Next checkout> builds KernelSU in (root through the KernelSU
# Next manager app): its kernel/ is linked to linux/drivers/kernelsu for the
# build only, so the other kernels of this repository never see it.
set -e
cd "$(dirname "$0")/../.."
TOP=$PWD
CROSS=${CROSS_COMPILE:-aarch64-linux-gnu-}
B=$TOP/build-aosp
O=$TOP/out/aosp-kernel
mkdir -p "$B" "$O"
M="make -C linux O=$B ARCH=arm64 CROSS_COMPILE=$CROSS LOCALVERSION= -j$(nproc)"

[ -f out/firmware/exynos8895_acpm_dvfs.fw ] || {
	echo "out/firmware/exynos8895_acpm_dvfs.fw missing (tools/get-firmware.sh)" >&2; exit 1; }

FRAGS="config/exynos8895.fragment android/kernel.fragment android/aosp/kernel.fragment"
sed "s|@FIRMWARE_DIR@|$TOP/out/firmware|" android/kernel.fragment > "$B/android.fragment"
# no built-in initramfs: the boot image carries the AOSP ramdisk
echo 'CONFIG_INITRAMFS_SOURCE=""' > "$B/local.fragment"
KSU_LINK=linux/drivers/kernelsu
rm -f "$KSU_LINK"
if [ -n "$KSU" ]; then
	KSU=$(realpath "$KSU")
	[ -f "$KSU/kernel/Kconfig" ] || { echo "KSU=$KSU: no kernel/Kconfig" >&2; exit 1; }
	ln -s "$KSU/kernel" "$KSU_LINK"
	trap 'rm -f "$TOP/$KSU_LINK"' EXIT
	echo 'CONFIG_KSU=y' >> "$B/local.fragment"
fi
# reconfigure when a fragment changed or KernelSU was switched on or off
KSU_STATE="ksu=${KSU:+$(git -C "$KSU" describe --tags --always)}"
if [ ! -f "$B/.config" ] || [ -n "$(find $FRAGS -newer "$B/.config")" ] ||
   [ "$(cat "$B/ksu.state" 2>/dev/null)" != "$KSU_STATE" ]; then
	$M defconfig >/dev/null
	linux/scripts/kconfig/merge_config.sh -m -O "$B" "$B/.config" config/exynos8895.fragment \
		"$B/local.fragment" "$B/android.fragment" android/aosp/kernel.fragment >/dev/null
	$M olddefconfig >/dev/null
	echo "$KSU_STATE" > "$B/ksu.state"
fi
[ -z "$KSU" ] || grep -q '^CONFIG_KSU=y' "$B/.config" || {
	echo "CONFIG_KSU did not stick (needs KPROBES, EXT4_FS)" >&2; exit 1; }
$M Image dtbs modules
# the camera ISP, around Samsung's FIMC-IS libraries
$M M="$TOP/android/aosp/isp" MO="$B/isp8895" modules

# all modules, stripped, flat (the device's Android.mk installs them to
# /vendor/lib/modules; modules.load there lists what init loads)
rm -rf "$O/modules" "$B/mod-stage" && mkdir -p "$O/modules"
$M INSTALL_MOD_PATH="$B/mod-stage" INSTALL_MOD_STRIP=1 modules_install >/dev/null
find "$B/mod-stage" -name '*.ko' -exec cp {} "$O/modules/" \;
${CROSS}strip --strip-debug -o "$O/modules/isp8895.ko" "$B/isp8895/isp8895.ko"

# DEV_RECOVERY: init's fatal "reboot bootloader" lands in TWRP (pstore log
# kept) instead of Odin mode: the bootloader reboot mode gets the recovery value
if [ "${DEV_RECOVERY:-1}" = 1 ]; then
	for d in "$B"/arch/arm64/boot/dts/exynos/exynos8895-{dream2lte,dreamlte,greatlte}.dtb; do
		fdtput -t x "$d" /soc@0/system-controller@16480000/reboot-mode mode-bootloader 12345674
	done
fi

# the universal shim with the three boards' DTBs
rm -rf "$O/shim" && cp -r shim "$O/shim" && rm -f "$O"/shim/shim{.elf,.bin,-*.dtb} "$O/shim/Image.lz4"
make -s -C "$O/shim" DEV_RECOVERY=${DEV_RECOVERY:-1} IMAGE="$B/arch/arm64/boot/Image" \
	DTBDIR="$B/arch/arm64/boot/dts/exynos"
cp "$O/shim/shim.bin" "$O/kernel"
echo "kernel: $O/kernel ($(stat -c %s "$O/kernel") bytes), $(ls "$O/modules" | wc -l) modules"

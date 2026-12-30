#!/bin/bash
# Put the device tree and its prebuilts into an AOSP 17 tree:
#
#   android/aosp/setup.sh <aosp dir>
#
# Needs: android/aosp/build-kernel.sh (kernel + modules), android/gfx/build.sh
# (Mesa), and the firmware in out/aosp-firmware (Samsung's, from the phone's
# stock VENDOR partition; never committed).
set -e
cd "$(dirname "$0")/../.."
TOP=$PWD
AOSP=$(realpath "${1:?usage: android/aosp/setup.sh <aosp dir>}")
DEV=$AOSP/device/samsung/exynos8895_mainline
K=out/aosp-kernel
LC=out/libcamera-android/stage
for f in $K/kernel out/android-gfx/stage/lib64/libgallium_dri.so out/aosp-firmware/brcm/brcmfmac4361-pcie.bin \
	 out/aosp-firmware/fimc_is_lib.bin $LC/lib64/libcamera-hal.so; do
	[ -f "$f" ] || { echo "missing $f" >&2; exit 1; }
done

# AOSP projects we change (drm_hwcomposer's HWC3 needs nothing: the HWC2
# swapchain fixes in android/gfx/drm-hwcomposer.patch do not apply to it)
for pp in android/aosp/patches/*.patch; do
	# _ is a slash in the project's path, __ an underscore
	proj=$(basename "$pp" .patch | sed 's|__|%|g; s|_|/|g; s|%|_|g')
	if git -C "$AOSP/$proj" apply --check "$TOP/$pp" 2>/dev/null; then
		git -C "$AOSP/$proj" apply "$TOP/$pp" && echo "patched $proj"
	elif git -C "$AOSP/$proj" apply --check -R "$TOP/$pp" 2>/dev/null; then
		echo "$proj: already patched"
	else
		echo "$proj: $pp does not apply" >&2; exit 1
	fi
done

mkdir -p "$DEV"
rsync -a --delete --exclude=/prebuilt --exclude=/camera/prebuilt --exclude=/radio/prebuilt \
	android/aosp/device/samsung/exynos8895_mainline/ "$DEV/"
P=$DEV/prebuilt
rm -rf "$P" && mkdir -p "$P/modules" "$P/mesa/egl" "$P/firmware"
cp $K/kernel "$P/kernel"
cp -r out/aosp-firmware/. "$P/firmware/"
# sensor hub daemon (android/aosp/get-shub.sh)
[ -f out/aosp-shub/root/vendor/bin/lhd ] || { echo "out/aosp-shub missing (android/aosp/get-shub.sh)" >&2; exit 1; }
mkdir -p "$P/shub" && cp -r out/aosp-shub/root "$P/shub/"
# secure world services and trustlets (android/aosp/get-tee.sh)
[ -f out/aosp-tee/vendor/lib64/libcrypt9.so ] || { echo "out/aosp-tee missing (android/aosp/get-tee.sh)" >&2; exit 1; }
cp -r out/aosp-tee/vendor "$P/tee"
# gpsd (android/aosp/get-gnss.sh)
[ -f out/aosp-gnss/vendor/bin/hw/gpsd ] || { echo "out/aosp-gnss missing (android/aosp/get-gnss.sh)" >&2; exit 1; }
cp -r out/aosp-gnss/vendor "$P/gnss"
cp out/android-gfx/stage/lib64/libgallium_dri.so "$P/mesa/"
cp out/android-gfx/stage/lib64/egl/*.so "$P/mesa/egl/"
# libcamera and its HAL (tools/libcamera/build-android.sh)
C=$DEV/camera/prebuilt
rm -rf "$C" && mkdir -p "$C"
cp $LC/lib64/*.so $LC/lib64/libcamera/ipa/*.so "$C/"
cp -r $LC/etc/libcamera/ipa "$C/ipa"

# the modem daemons, and the standard library for AOSP's Python in one zip,
# compiled by the same version
R=$DEV/radio/prebuilt
rm -rf "$R" && mkdir -p "$R"
cp tools/modem/{shannond.py,imsd.py,imsc,shc} "$R/"
PYLIB=$(mktemp -d)
rsync -a --include='*/' --include='*.py' --exclude='*' --exclude=/test --prune-empty-dirs \
	"$AOSP/external/python/cpython3/Lib/" "$PYLIB/"
( cd "$PYLIB" && rm -rf test idlelib tkinter turtledemo ensurepip lib2to3 pydoc_data unittest \
	__phello__* */test */tests
  "$AOSP/prebuilts/build-tools/linux-x86/bin/py3-cmd" -m compileall -q -b -j 0 --invalidation-mode unchecked-hash .
  find . -name '*.pyc' -not -path '*/__pycache__/*' | sort | zip -q -0 -X -@ "$R/python.zip" )
rm -rf "$PYLIB"

# the modules in modules.load, the ISP and the secure world's (init loads those
# on its own) and everything they depend on
need="$(cat "$DEV/modules.load") isp8895.ko exynos-srpmb.ko vfsspi-secure.ko"
while :; do
	more=$need
	for m in $need; do
		for d in $(modinfo -F depends "$K/modules/$m" | tr ',' ' '); do
			f=$(ls "$K/modules" | grep -xE "$(echo "$d" | sed 's/[-_]/[-_]/g')\.ko")
			[ -n "$f" ] && more="$more $f"
		done
	done
	more=$(echo $more | tr ' ' '\n' | sort -u | tr '\n' ' ')
	[ "$more" = "$(echo $need | tr ' ' '\n' | sort -u | tr '\n' ' ')" ] && break
	need=$more
done
for m in $need; do cp "$K/modules/$m" "$P/modules/"; done
echo "device tree in $DEV: kernel, $(ls "$P/modules" | wc -l) modules, $(find "$P/firmware" -type f | wc -l) firmware files, Mesa, libcamera"

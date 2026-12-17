#!/bin/bash
# Samsung's sensor hub daemon for the AOSP build (never committed): lhd and the
# bionic libraries it runs on, from a stock Samsung-based ROM's images, into
# out/aosp-shub/root (shipped as /vendor/shub/root, run in a chroot by
# shub.sh, as on Linux: tools/sensorhub), and the hub patch from Samsung's
# kernel source into out/aosp-firmware.
#
#   android/aosp/get-shub.sh <rom vendor.img> <rom system.img> <samsung kernel src>
#
# Images raw or sparse.
set -e
cd "$(dirname "$0")/../.."
V=${1:?vendor.img}; S=${2:?system.img}; K=${3:?samsung kernel source}
T=$(mktemp -d); trap 'rm -rf $T' EXIT
raw() { if file "$1" | grep -q "sparse image"; then simg2img "$1" "$T/$2"; echo "$T/$2"; else echo "$1"; fi; }
V=$(raw "$V" vendor.raw); S=$(raw "$S" system.raw)
SYS=/system; debugfs -R "ls /system/lib64" "$S" 2>/dev/null | grep -q libc || SYS=
get() { debugfs -R "dump $2 $3" "$1" 2>/dev/null; [ -s "$3" ] || { echo "missing $2" >&2; exit 1; }; }
R=out/aosp-shub/root
rm -rf out/aosp-shub; mkdir -p $R/system/bin $R/system/lib64 $R/vendor/bin $R/vendor/lib64 $R/vendor/etc
get "$V" /bin/hw/lhd $R/vendor/bin/lhd
get "$V" /lib64/libc++.so $R/vendor/lib64/libc++.so
get "$S" $SYS/bin/bootstrap/linker64 $R/system/bin/linker64
for l in libc.so libdl.so libm.so libdl_android.so; do get "$S" $SYS/lib64/bootstrap/$l $R/system/lib64/$l; done
for l in ld-android.so liblog.so; do get "$S" $SYS/lib64/$l $R/system/lib64/$l; done
tools/sensorhub/build-stubs.sh >/dev/null
cp tools/sensorhub/out/libhardware_legacy.so tools/sensorhub/out/libutils.so $R/vendor/lib64/
cp tools/sensorhub/lhd.conf $R/vendor/etc/
chmod 755 $R/vendor/bin/lhd $R/system/bin/linker64
mkdir -p out/aosp-firmware
python3 tools/sensorhub/get-patch.py "$K" out/aosp-firmware
find out/aosp-shub -type f | sed 's|^|  |'

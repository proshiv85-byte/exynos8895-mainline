#!/bin/bash
# Samsung's GNSS daemon and its HAL library for the AOSP build (never
# committed), from the vendor image of a LineageOS build for these phones, into
# out/aosp-gnss/vendor (shipped as /vendor).
#
#   android/aosp/get-gnss.sh <rom vendor.img>
#
# Image raw or sparse.
set -e
cd "$(dirname "$0")/../.."
V=${1:?vendor.img}
T=$(mktemp -d); trap 'rm -rf $T' EXIT
if file "$V" | grep -q "sparse image"; then simg2img "$V" "$T/vendor.raw"; V=$T/vendor.raw; fi
R=out/aosp-gnss/vendor
rm -rf out/aosp-gnss; mkdir -p $R/bin/hw $R/lib64/hw $T/f
for f in bin/hw/gpsd lib64/hw/gps.default.so; do
	debugfs -R "dump /$f $R/$f" "$V" 2>/dev/null
	[ -s $R/$f ] || { echo "missing $f" >&2; exit 1; }
done
# wake locks: gnss/gpsd-stubs.c instead of the system's library (same length)
python3 -I - $R/bin/hw/gpsd <<'PY'
import sys
p = sys.argv[1]
d = open(p, 'rb').read()
old, new = b'\0libhardware_legacy.so\0', b'\0libhardware_gpsdwl.so\0'
if d.count(old) != 1 or len(old) != len(new):
    sys.exit(f'{p}: not the expected gpsd')
open(p, 'wb').write(d.replace(old, new))
PY
chmod 755 $R/bin/hw/gpsd
find out/aosp-gnss -type f | sed 's|^|  |'

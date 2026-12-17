#!/bin/bash
# Build AOSP 17 for the Exynos 8895 phones on the mainline kernel:
#
#   android/aosp/build.sh <aosp dir> [m args]
#
# Runs setup.sh, builds aosp_exynos8895_mainline-cp2a-userdebug, then packs the
# boot image S-Boot needs: the AOSP ramdisk with our kernel (the shim) and
# Samsung's DTBH dt.img (backup/dt-4.4.img).
# Output: <aosp>/out/target/product/exynos8895_mainline/{boot-sboot.img,system.img,vendor.img}
set -e
cd "$(dirname "$0")/../.."
TOP=$PWD
AOSP=$(realpath "${1:?usage: android/aosp/build.sh <aosp dir> [m args]}")
shift
android/aosp/setup.sh "$AOSP"
(
	cd "$AOSP"
	unset -f grep egrep fgrep 2>/dev/null	# envsetup needs plain grep
	source build/envsetup.sh >/dev/null
	lunch aosp_exynos8895_mainline cp2a userdebug >/dev/null
	m "$@"
)
OUT=$AOSP/out/target/product/exynos8895_mainline
python3 - "$OUT/boot.img" "$OUT/ramdisk-sboot.img" <<'PY'
import struct, sys
d = open(sys.argv[1], 'rb').read()
assert d[:8] == b'ANDROID!', 'not a boot image'
k, _, r, _, _, _, _, page = struct.unpack('<8I', d[8:40])
al = lambda n: (n + page - 1) // page * page
off = page + al(k)
open(sys.argv[2], 'wb').write(d[off:off + r])
PY
tools/mkbootimg.py --kernel out/aosp-kernel/kernel --ramdisk "$OUT/ramdisk-sboot.img" \
	--dt backup/dt-4.4.img -o "$OUT/boot-sboot.img"
ls -la "$OUT"/boot-sboot.img "$OUT"/system.img "$OUT"/vendor.img

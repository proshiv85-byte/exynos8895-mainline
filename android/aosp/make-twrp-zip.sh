#!/bin/bash
# TWRP-flashable zip of the AOSP 17 build, for the Galaxy S8+, S8 and Note 8:
#
#   android/aosp/make-twrp-zip.sh <boot-sboot.img> <system.img> <vendor.img>
#
# Output: out/aosp17-mainline-exynos8895-<date>.zip
# The images contain Samsung's firmware: the zip is not for publishing.
set -euo pipefail
[ $# = 3 ] || { sed -n '2,7s/^# \?//p' "$0"; exit 1; }
BOOT=$(realpath "$1"); SYSTEM=$(realpath "$2"); VENDOR=$(realpath "$3")
cd "$(dirname "$0")/../.."
TOP=$PWD
STAMP=$(date +%Y%m%d-%H%M)
OUT=$TOP/out/aosp17-mainline-exynos8895-$STAMP.zip
mkdir -p out
W=$(mktemp -d "$TOP/out/twrp-zip.XXXXXX")
trap 'rm -rf "$W"' EXIT
mkdir -p "$W/z/META-INF/com/google/android"
cp android/aosp/twrp/update-binary "$W/z/META-INF/com/google/android/"
echo "# dummy: the installer is update-binary" > "$W/z/META-INF/com/google/android/updater-script"
${CROSS_COMPILE:-aarch64-linux-gnu-}gcc -static -O2 -s -Wall -o "$W/z/sparse_write" android/aosp/twrp/sparse_write.c
ln -s "$BOOT" "$W/z/boot.img"; ln -s "$SYSTEM" "$W/z/system.img"; ln -s "$VENDOR" "$W/z/vendor.img"
echo "Build $STAMP" > "$W/z/build-info"

# <file> <sum of the file> <sum of the partition contents> <size of those>
sums() {	# name file
	local raw=$2
	if [ "$(od -An -tx4 -N4 "$2" | tr -d ' ')" = ed26ff3a ]; then
		raw=$W/$1.raw; simg2img "$2" "$raw"
	fi
	echo "$1 $(sha256sum < "$2" | cut -d' ' -f1) $(sha256sum < "$raw" | cut -d' ' -f1) $(stat -Lc %s "$raw")" > "$W/$1.sum"
	[ "$raw" = "$2" ] || rm -f "$raw"
}
pids=()
sums boot.img "$BOOT" & pids+=($!)
sums vendor.img "$VENDOR" & pids+=($!)
sums system.img "$SYSTEM" & pids+=($!)
for p in "${pids[@]}"; do wait "$p"; done
cat "$W"/{boot,system,vendor}.img.sum > "$W/z/SHA256SUMS"
cat "$W/z/SHA256SUMS"

(cd "$W/z" && zip -q -X "$OUT" META-INF/com/google/android/update-binary \
	META-INF/com/google/android/updater-script SHA256SUMS build-info sparse_write \
	boot.img vendor.img system.img)
(cd out && sha256sum "$(basename "$OUT")" | tee "$(basename "$OUT").sha256")
ls -la "$OUT"

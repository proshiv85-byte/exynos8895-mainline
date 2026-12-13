#!/bin/sh
# Pack shim+kernel into boot.img and flash it to BOOT from TWRP over
# adb, then reboot into it.
set -e
cd "$(dirname "$0")/.."
make -s -C shim DEV_RECOVERY=${DEV_RECOVERY:-1}
tools/mkbootimg.py --kernel shim/shim.bin --dt backup/dt-4.4.img -o out/boot-mainline.img
SUM=$(sha256sum out/boot-mainline.img | cut -d' ' -f1)
SIZE=$(stat -c %s out/boot-mainline.img)
if adb get-state 2>/dev/null | grep -q recovery; then
	# BOOT by its GPT name on the internal UFS (sda)
	B=/dev/block/$(adb shell "for u in /sys/block/sda/sda*/uevent; do grep -qx PARTNAME=BOOT \$u && sed -n s/^DEVNAME=//p \$u; done; true" | tr -d '\r')
	[ "$B" != /dev/block/ ] || { echo "BOOT partition not found on sda"; exit 1; }
	adb push out/boot-mainline.img /tmp/b.img >/dev/null
	adb shell "dd if=/tmp/b.img of=$B bs=1M && sync"
	GOT=$(adb shell "head -c $SIZE $B | sha256sum" | cut -d' ' -f1)
	[ "$GOT" = "$SUM" ] || { echo "verify FAILED"; exit 1; }
	echo "flashed + verified ($SUM)"
	adb reboot
else
	echo "phone not in TWRP"; exit 1
fi

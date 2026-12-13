#!/bin/sh
# Start Samsung's lhd in the chroot made by setup.sh; it downloads the
# patch through /dev/bbd_patch and /dev/ttyBCM, then the IIO sensors work.
# Restarts lhd when it exits (it exits when the hub needs a reset).
R=${R:-/opt/shub/root}
DEV=$(ls -d /sys/bus/spi/drivers/bcm4773/spi* 2>/dev/null | head -1)
[ -n "$DEV" ] || { echo "bcm4773 driver not bound" >&2; exit 1; }
mountpoint -q $R/proc || mount -t proc proc $R/proc
# only the nodes lhd needs (never bind /dev: a cleanup could empty it)
if ! mountpoint -q $R/dev; then
	mount -t tmpfs -o mode=755,size=64k shubdev $R/dev
	cp -a /dev/null /dev/zero /dev/urandom /dev/random /dev/ttyBCM \
		/dev/bbd_sensor /dev/bbd_control /dev/bbd_patch $R/dev/
fi
mountpoint -q $R/shub || mount --bind "$(readlink -f $DEV)" $R/shub
while :; do
	chroot $R /system/bin/linker64 /vendor/bin/lhd /vendor/etc/lhd.conf
	echo "lhd exited ($?), restarting" >&2
	sleep 1
done

#!/vendor/bin/sh
# BCM4773 sensor hub: Samsung's lhd downloads the hub patch (/dev/bbd_patch)
# and then relays the SSP packets; without it the bcm4773-ssp IIO sensors stay
# silent. lhd is an old bionic binary with stub libhardware_legacy/libutils, run
# in a chroot (as on Linux, tools/sensorhub): the template in /vendor/shub/root
# is copied to /data, where lhd can write its state.
T=/vendor/shub/root
R=/data/vendor/shub/root
DEV=$(ls -d /sys/bus/spi/drivers/bcm4773/spi* 2>/dev/null | head -1)
[ -n "$DEV" ] || { log -t shub "bcm4773 driver not bound"; exit 1; }

if [ ! -f $R/.ok ] || ! cmp -s $T/vendor/bin/lhd $R/vendor/bin/lhd; then
	rm -rf $R
	mkdir -p $R
	cp -a $T/. $R/
	chmod 755 $R/system/bin/linker64 $R/vendor/bin/lhd
	mkdir -p $R/proc $R/dev $R/shub $R/data/vendor/gps $R/data/gps \
		$R/sys/devices/platform/bbd.0 $R/sys/bbd $R/sys/class/rfkill $R/efs/sec_efs
	: > $R/sys/devices/platform/bbd.0/debug
	: > $R/sys/devices/platform/bbd.0/DEV
	echo 0 > $R/sys/bbd/ssp_reset_count
	touch $R/.ok
fi

mountpoint -q $R/proc || mount -t proc proc $R/proc
# only the nodes lhd needs (never bind /dev)
if ! mountpoint -q $R/dev; then
	mount -t tmpfs -o mode=755,size=64k shubdev $R/dev
	cp -a /dev/null /dev/zero /dev/urandom /dev/random /dev/ttyBCM \
		/dev/bbd_sensor /dev/bbd_control /dev/bbd_patch $R/dev/
fi
# where lhd and gpsd meet (gnss/)
mountpoint -q $R/data/vendor/gps || mount -o bind /data/vendor/gps $R/data/vendor/gps
mountpoint -q $R/shub || mount -o bind "$(readlink -f $DEV)" $R/shub

while :; do
	chroot $R /system/bin/linker64 /vendor/bin/lhd /vendor/etc/lhd.conf
	log -t shub "lhd exited ($?), restarting"
	sleep 1
done

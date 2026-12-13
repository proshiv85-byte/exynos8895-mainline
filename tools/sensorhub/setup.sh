#!/bin/sh
# Prepare the sensor hub userspace on the phone (run as root on the phone):
# a small bionic chroot in /opt/shub/root with Samsung's lhd (the location
# hub daemon, which downloads the BCM4773 patch and relays SSP packets) and
# the bionic libraries it needs, copied from the phone's own VENDOR and
# SYSTEM partitions. libhardware_legacy.so and libutils.so are our stubs
# (stubs.c, copied next to this script as stubs/), so no binder is needed.
set -e
R=${R:-/opt/shub/root}
HERE=$(dirname "$0")
part() { for d in /sys/class/block/*; do
	grep -qx "PARTNAME=$1" $d/uevent 2>/dev/null && { echo /dev/${d##*/}; return; }
done; echo "no partition $1" >&2; exit 1; }
M=$(mktemp -d)
mkdir -p $M/v $M/s
mount -o ro $(part VENDOR) $M/v
mount -o ro $(part SYSTEM) $M/s
trap 'umount $M/v $M/s; rmdir $M/v $M/s $M' EXIT
SYS=$M/s/system; [ -d $SYS/lib64 ] || SYS=$M/s

mkdir -p $R/system/bin $R/system/lib64 $R/vendor/bin $R/vendor/lib64 \
	$R/vendor/etc $R/proc $R/dev $R/shub $R/data/vendor/gps $R/data/gps \
	$R/sys/devices/platform/bbd.0 $R/sys/bbd $R/sys/class/rfkill $R/efs/sec_efs
cp -f $M/v/bin/hw/lhd $R/vendor/bin/
cp -f $SYS/bin/bootstrap/linker64 $R/system/bin/
for l in libc.so libdl.so libm.so libdl_android.so; do
	cp -f $SYS/lib64/bootstrap/$l $R/system/lib64/
done
cp -f $SYS/lib64/ld-android.so $SYS/lib64/liblog.so $R/system/lib64/
cp -f $M/v/lib64/libc++.so $R/vendor/lib64/
cp -f $HERE/stubs/libhardware_legacy.so $HERE/stubs/libutils.so $R/vendor/lib64/
cp -f $HERE/lhd.conf $R/vendor/etc/lhd.conf
: > $R/sys/devices/platform/bbd.0/debug
: > $R/sys/devices/platform/bbd.0/DEV
echo 0 > $R/sys/bbd/ssp_reset_count
echo "lhd chroot ready in $R"

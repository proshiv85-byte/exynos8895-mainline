#!/bin/sh
# Prepare the modem userspace on the phone (run as root on the phone): find
# the RADIO partition (the CP firmware) and make a COPY of EFS for the NV
# data in /root/modem/efs (the real EFS partition is only mounted
# read-only, never written).
set -e
D=${D:-/root/modem}
part() { for d in /sys/class/block/*; do
	grep -qx "PARTNAME=$1" $d/uevent 2>/dev/null && { echo /dev/${d##*/}; return; }
done; echo "no partition $1" >&2; exit 1; }
EFS=$(part EFS); RADIO=$(part RADIO)
mkdir -p $D/efs
if [ ! -f $D/efs/nv_data.bin ]; then
	if [ -f $D/cbdroot/efs/nv_data.bin ]; then
		# from the old cbd chroot: keeps the CP's NV writes
		cp -a $D/cbdroot/efs/. $D/efs/
	else
		M=$(mktemp -d)
		mount -o ro,noload $EFS $M
		cp -a $M/. $D/efs/ || { umount $M; exit 1; }
		umount $M; rmdir $M
	fi
fi
echo "RADIO=$RADIO" > $D/radio.conf
echo "modem userspace ready in $D"

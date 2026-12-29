#!/system/bin/sh
# The modem and VoLTE daemons (tools/modem), on AOSP's Python:
#   modem.sh shannond|imsd
# init starts them again when they end: shannond does when the CP crashes, and
# then the driver has to be loaded again before the CP boots.
B=/system_ext/etc/radio8895
D=/data/vendor/radio8895
export PYTHONPATH=$B/python.zip PYTHONDONTWRITEBYTECODE=1
export SOCK=/dev/radio8895/shannon.sock IMS_SOCK=/dev/radio8895/imsd.sock
export LOG=$D/$1.log
[ "$(stat -c %s $LOG 2>/dev/null || echo 0)" -gt 4000000 ] && mv $LOG $LOG.1
case $1 in
shannond)
	# a working copy of the NV data: EFS itself is never written
	if [ ! -s $D/nv_data.bin ]; then
		cp /efs/nv_data.bin $D/nv.new && sync && mv $D/nv.new $D/nv_data.bin
	fi
	[ -s $D/nv_data.bin ] || { log -t radio8895 "no NV data"; sleep 60; exit 1; }
	rm -f $SOCK
	if [ -e /dev/radio8895/used ]; then
		rmmod samsung_shannon; sleep 1
	fi
	/vendor/bin/modprobe -d /vendor/lib/modules samsung-shannon
	for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
		[ -e /dev/umts_boot0 ] && break
		sleep 0.5
	done
	touch /dev/radio8895/used
	# Android gives the settings for the attach and the data connection itself;
	# calls without VoLTE have no sound path here
	export RADIO=/dev/block/by-name/RADIO NV=$D/nv_data.bin AUTO_APN=0 CALL_AUDIO=/dev/null
	exec /system/bin/py3-launcher64 $B/shannond.py >>$D/shannond.out 2>&1 ;;
imsd)
	# Android has no lookup in the main routing table
	export IMS_AUDIO=/system_ext/bin/ims-audio IMS_TABLE=8895 IMS_WAKE=1
	exec /system/bin/py3-launcher64 $B/imsd.py >>$D/imsd.out 2>&1 ;;
esac

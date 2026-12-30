#!/vendor/bin/sh
# Files the secure world's services write: Gatekeeper's failure counters and the
# TEE's storage in /efs/TEE, the fingerprint calibration in /efs/biometrics.
# EFS stays read-only; they get a copy on /metadata, bind-mounted over it.
# /metadata because keystore asks for them before /data is mounted.
C=/metadata/vendor/tee
for d in TEE biometrics; do
	[ -d /efs/$d ] || continue
	if [ ! -e $C/.$d.ok ]; then
		rm -rf $C/$d
		mkdir -p $C/$d
		cp -a /efs/$d/. $C/$d/ && sync && touch $C/.$d.ok
	fi
	chown system:system $C/$d
	chmod 0770 $C/$d
	mountpoint -q /efs/$d || mount -o bind $C/$d /efs/$d
done

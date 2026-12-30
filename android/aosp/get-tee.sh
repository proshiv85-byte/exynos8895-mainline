#!/bin/bash
# Samsung's secure world services for the AOSP build (never committed): the
# Trustonic daemon and its trustlets, Gatekeeper, Keymaster and the fingerprint
# HAL, from the images of a LineageOS build for these phones, into
# out/aosp-tee/vendor (shipped as /vendor). The HIDL services around them are
# AOSP's own.
#
#   android/aosp/get-tee.sh <rom vendor.img> <rom system.img> <stock libcrypto.so>
#
# Images raw or sparse. libcrypto.so is vendor/lib64/libcrypto.so of the stock
# Android 9 firmware: Samsung's Keymaster needs symbols newer ones no longer
# have, and gets it as libcrypt9.so. The trustlets only start with the RPMB relay of the
# kernel (exynos-srpmb).
set -e
cd "$(dirname "$0")/../.."
V=${1:?vendor.img}; SY=${2:?system.img}; C9=${3:?stock libcrypto.so}
T=$(mktemp -d); trap 'rm -rf $T' EXIT
raw() { if file "$1" | grep -q "sparse image"; then simg2img "$1" "$T/$2"; echo "$T/$2"; else echo "$1"; fi; }
V=$(raw "$V" vendor.raw); SY=$(raw "$SY" system.raw)
R=out/aosp-tee/vendor
rm -rf out/aosp-tee; mkdir -p $R/bin/hw $R/lib64/hw $R/app/mcRegistry
get() { debugfs -R "dump /$1 $R/$1" "$V" 2>/dev/null; [ -s "$R/$1" ] || { echo "missing $1" >&2; exit 1; }; }

get bin/mcDriverDaemon
get bin/hw/android.hardware.biometrics.fingerprint-service.samsung
get lib64/hw/gatekeeper.exynos8895.so
get lib64/hw/keystore.mdfpp.so
for l in libMcClient libbauthserver libbauthtzcommon libsynaFpSensorTestNwd \
	libegis_fp_normal_sensor_test libgf_in_system_lib libqfp_sensortest \
	libkeymaster_mdfpp libkeymaster_helper; do
	get lib64/$l.so
done
# the Keymaster's own libcrypto: same length, so the names can be replaced in place
python3 -I - "$C9" $R/lib64 <<'PY'
import sys
c9, lib = sys.argv[1:]
old, new = b'\0libcrypto.so\0', b'\0libcrypt9.so\0'
for src, dst in ((c9, 'libcrypt9.so'),) + tuple((f'{lib}/{f}', f) for f in ('libkeymaster_helper.so', 'libkeymaster_mdfpp.so')):
    d = open(src, 'rb').read()
    if d.count(old) != 1 or (dst == 'libcrypt9.so' and b'X509_REQ_INFO_it\0' not in d):
        sys.exit(f'{src}: not the expected library')
    open(f'{lib}/{dst}', 'wb').write(d.replace(old, new))
PY
# drivers of the secure OS, Gatekeeper, Keymaster and fingerprint trustlets
for t in $(debugfs -R "ls -p /app/mcRegistry" "$V" 2>/dev/null | cut -d/ -f6 | grep -E '\.(tl|dr)bin$'); do
	get app/mcRegistry/$t
done
# the Keymaster trustlet is in the system image
KM=ffffffff00000000000000000000003e.tlbin
debugfs -R "dump /system/app/mcRegistry/$KM $R/app/mcRegistry/$KM" "$SY" 2>/dev/null
[ -s $R/app/mcRegistry/$KM ] || { echo "missing $KM" >&2; exit 1; }
chmod 755 $R/bin/mcDriverDaemon $R/bin/hw/*
find out/aosp-tee -type f | sed 's|^|  |'

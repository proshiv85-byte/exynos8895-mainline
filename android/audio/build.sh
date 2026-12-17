#!/bin/bash
# Build the mainline audio HAL (audio.primary.mainline.so, 32-bit like the ROM's audio
# HAL service) with the NDK and AOSP headers that android/gfx/build.sh fetched.
#   android/audio/build.sh   ->  out/android/audio/audio.primary.mainline.so
set -e
cd "$(dirname "$0")/../.."
W=$PWD/out/android-gfx
[ -d $W/android-ndk-r28b ] && [ -d $W/aosp-inc/libhardware ] ||
	{ echo "run android/gfx/build.sh first (NDK, AOSP headers)" >&2; exit 1; }
# system/media's audio headers (system/audio.h)
AOSP_MEDIA=375121a4b16141b7177d801bf9506284642a7a56
if [ ! -d $W/aosp-inc/libaudio ]; then
	mkdir -p $W/aosp-inc/libaudio
	curl -fsSL "https://android.googlesource.com/platform/system/media/+archive/$AOSP_MEDIA/audio/include.tar.gz" |
		tar -xz -C $W/aosp-inc/libaudio
fi
T=$W/android-ndk-r28b/toolchains/llvm/prebuilt/linux-x86_64/bin
O=out/android/audio
mkdir -p $O
$T/armv7a-linux-androideabi34-clang -shared -fPIC -O2 -Wall -Wno-unused-parameter \
	-I$W/aosp-inc/libhardware -I$W/aosp-inc/libaudio -I$W/aosp-inc/libcutils -I$W/aosp-inc/libsystem \
	-I$W/aosp-inc/liblog \
	-o $O/audio.primary.mainline.so android/audio/audio_hw.c -llog -Wl,-z,defs -Wl,-soname,audio.primary.mainline.so
$T/llvm-strip --strip-unneeded $O/audio.primary.mainline.so
ls -la $O/audio.primary.mainline.so

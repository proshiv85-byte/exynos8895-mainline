#!/bin/bash
# Build libcamera (the same 0.7.2 + patches as build.sh) for Android with the
# NDK: libcamera, the simple pipeline with the software ISP and its IPA, and
# libcamera's camera3 HAL module (camera.libcamera.so), for the AOSP device
# tree (android/aosp), where a camera provider service loads the HAL.
#
#   tools/libcamera/build-android.sh    -> out/libcamera-android/stage/
#
# Uses the NDK and the Android headers and libraries of android/gfx/build.sh
# (run that first). Needs on the PC: curl, git, meson, ninja, cmake, python3
# with yaml, jinja2 and ply.
set -e
A=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$A/../.." && pwd)
G=$TOP/out/android-gfx
W=$TOP/out/libcamera-android
mkdir -p "$W" && cd "$W"

VER=v0.7.2
API=34
JPEG=3.1.2
EXIF=0.6.25
T=$G/android-ndk-r28b/toolchains/llvm/prebuilt/linux-x86_64/bin
[ -x "$T/clang" ] || { echo "no NDK in $G (android/gfx/build.sh)" >&2; exit 1; }
CC=$T/aarch64-linux-android$API-clang
CXX=$T/aarch64-linux-android$API-clang++
SYS=$W/sysroot		# dependencies, installed here
# only this NDK's tools, whatever the environment sets
unset LD CFLAGS CXXFLAGS CPPFLAGS LDFLAGS PKG_CONFIG_PATH PKG_CONFIG_LIBDIR PKG_CONFIG_SYSROOT_DIR
export AR=$T/llvm-ar RANLIB=$T/llvm-ranlib NM=$T/llvm-nm STRIP=$T/llvm-strip
STAGE=$W/stage
mkdir -p "$SYS"

# ---- libcamera sources: upstream + the Galaxy S8 family patches ----
if [ ! -d src ]; then
	git clone -q --depth 1 --branch $VER https://git.libcamera.org/libcamera/libcamera.git src
	for p in "$A"/0*.patch "$A"/android/*.patch; do
		git -C src apply "$p"
	done
fi

# ---- libjpeg-turbo, libexif (static) ----
if [ ! -f "$SYS/lib/libjpeg.a" ]; then
	[ -d libjpeg-turbo-$JPEG ] || curl -fsSL \
		https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/$JPEG/libjpeg-turbo-$JPEG.tar.gz | tar -xz
	cmake -S libjpeg-turbo-$JPEG -B jpeg-build -G Ninja \
		-DCMAKE_TOOLCHAIN_FILE="$G/android-ndk-r28b/build/cmake/android.toolchain.cmake" \
		-DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=$API -DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_INSTALL_PREFIX="$SYS" -DCMAKE_INSTALL_LIBDIR=lib -DENABLE_SHARED=OFF \
		-DCMAKE_POSITION_INDEPENDENT_CODE=ON -DWITH_TURBOJPEG=OFF >/dev/null
	ninja -C jpeg-build install >/dev/null
fi
if [ ! -f "$SYS/lib/libexif.a" ]; then
	[ -d libexif-$EXIF ] || curl -fsSL \
		https://github.com/libexif/libexif/releases/download/v$EXIF/libexif-$EXIF.tar.xz | tar -xJ
	(cd libexif-$EXIF && CC=$CC ./configure -q --host=aarch64-linux-android \
		--prefix="$SYS" --disable-shared --enable-static --with-pic --disable-nls \
		--disable-docs >/dev/null && make -s -j"$(nproc)" install >/dev/null)
fi

# libyuv (static), the revision of libcamera's wrap: its CMake subproject
# doesn't cross-build for Android through meson
if [ ! -f "$SYS/lib/libyuv.a" ]; then
	YUV=$(sed -n 's/^revision = //p' src/subprojects/libyuv.wrap)
	[ -d libyuv ] || git clone -q https://chromium.googlesource.com/libyuv/libyuv.git libyuv
	git -C libyuv checkout -q -f "$YUV"
	cmake -S libyuv -B yuv-build -G Ninja \
		-DCMAKE_TOOLCHAIN_FILE="$G/android-ndk-r28b/build/cmake/android.toolchain.cmake" \
		-DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=$API -DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_POSITION_INDEPENDENT_CODE=ON -DLIBYUV_DISABLE_JPEG=ON >/dev/null
	ninja -C yuv-build yuv >/dev/null
	mkdir -p "$SYS/include" "$SYS/lib/pkgconfig"
	cp yuv-build/libyuv.a "$SYS/lib/"
	cp -r libyuv/include/* "$SYS/include/"
	cat > "$SYS/lib/pkgconfig/libyuv.pc" <<EOF
Name: libyuv
Description: libyuv
Version: 1
Libs: -L$SYS/lib -lyuv
Cflags: -I$SYS/include
EOF
fi

# libhardware (hw_get_module, for gralloc) from the phone, with headers
mkdir -p "$SYS/lib/pkgconfig"
cp "$G/devlibs/libhardware.so" "$G/devlibs/libcutils.so" "$G/devlibs/liblog.so" "$SYS/lib/"
cat > "$SYS/lib/pkgconfig/libhardware.pc" <<EOF
Name: libhardware
Description: Android libhardware (phone)
Version: 1
Libs: -L$SYS/lib -lhardware
Cflags:
EOF

# ---- libcamera ----
# Python modules of libcamera's code generators, in a venv
if [ ! -x venv/bin/python3 ]; then
	python3 -m venv venv
	venv/bin/pip install -q ply jinja2 pyyaml
fi
export PATH=$W/venv/bin:$PATH
cat > cross.ini <<EOF
[binaries]
c = '$CC'
cpp = '$CXX'
ar = '$T/llvm-ar'
strip = '$T/llvm-strip'
pkg-config = 'pkg-config'
cmake = 'cmake'

[properties]
pkg_config_libdir = '$SYS/lib/pkgconfig'

[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'armv8-a'
endian = 'little'
EOF
[ -d build ] || meson setup build src --cross-file cross.ini --buildtype=release \
	--prefix=/vendor --libdir=lib64 --libexecdir=libexec --datadir=etc \
	-Dandroid=enabled -Dandroid_platform=generic \
	-Dpipelines=simple -Dipas=simple -Dsoftisp-gpu=disabled \
	-Dcam=disabled -Dqcam=disabled -Dgstreamer=disabled -Dv4l2=disabled \
	-Dlc-compliance=disabled -Dpycamera=disabled -Ddocumentation=disabled \
	-Dtest=false -Dudev=disabled -Dtracing=disabled
ninja -C build
rm -rf "$STAGE" && DESTDIR="$W/install" meson install -C build --no-rebuild >/dev/null
# what the device needs: libraries, the IPA module and its tuning files, and
# the NDK's C++ runtime they link against
V=$W/install/vendor
mkdir -p "$STAGE/lib64/libcamera/ipa" "$STAGE/etc"
cp "$V"/lib64/libcamera.so "$V"/lib64/libcamera-base.so "$V"/lib64/libcamera-hal.so \
	"$G"/android-ndk-r28b/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so \
	"$STAGE/lib64/"
cp "$V"/lib64/libcamera/ipa/ipa_soft_simple.so "$STAGE/lib64/libcamera/ipa/"
cp -r "$V"/etc/libcamera "$STAGE/etc/"
find "$STAGE" -name '*.so' -exec "$T/llvm-strip" {} \;
rm -rf "$W/install"
echo "staged in $STAGE"

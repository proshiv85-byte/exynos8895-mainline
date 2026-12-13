#!/bin/sh
# Build the lhd stub libraries (stubs.c) into ./out
set -e
cd "$(dirname "$0")"
CC=${CROSS_COMPILE:-aarch64-linux-gnu-}gcc
mkdir -p out
F="-O2 -shared -fPIC -nostdlib -Wl,--hash-style=both -Wl,-z,noexecstack"
$CC $F -DHARDWARE_LEGACY -Wl,-soname,libhardware_legacy.so -o out/libhardware_legacy.so stubs.c
$CC $F -DUTILS -Wl,-soname,libutils.so -o out/libutils.so stubs.c

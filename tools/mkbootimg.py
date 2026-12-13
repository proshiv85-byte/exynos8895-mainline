#!/usr/bin/env python3
"""Pack a Samsung (header v0 + dt_size) boot.img for the Galaxy S8/S8+/Note 8.

S-Boot ignores the load addresses and the cmdline in the header: it copies
the kernel to RAM (0x800c0000 on the S8+), the ramdisk to 0x89000000 and
the selected DTBH entry to 0x8a000000.  The mainline shim only reads S-Boot's bootargs, RAM
banks and ramdisk from that DTB, but S-Boot still needs a DTBH entry that
matches the board.

The entries of all three phones carry the same chip, platform and subtype,
so S-Boot picks by board revision only. The DTBH is rewritten to its first
entry with the revision range 0-255 (in the table and in the DTB), which
any S8, S8+ or Note 8 accepts (--keep-dt: as it is).
"""
import argparse, os, struct, subprocess, tempfile

PAGE = 2048

def align(b):
    return b + b'\0' * (-len(b) % PAGE)

ap = argparse.ArgumentParser()
ap.add_argument('--kernel', required=True)
ap.add_argument('--ramdisk')
ap.add_argument('--dt', required=True, help='Samsung DTBH image')
ap.add_argument('-o', '--output', required=True)
ap.add_argument('--max', type=int, default=40 * 1024 * 1024)
ap.add_argument('--keep-dt', action='store_true')
a = ap.parse_args()


def any_rev(dt):
    """the first DTBH entry, for board revisions 0-255"""
    magic, ver, n = struct.unpack_from('<4sII', dt)
    assert ver == 2 and n >= 1, f'unknown DTBH version {ver}'
    chip, plat, sub, rev, rev_end, off, size, space = \
        struct.unpack_from('<8I', dt, 12)
    with tempfile.TemporaryDirectory() as t:
        f = os.path.join(t, 'dtb')
        open(f, 'wb').write(dt[off:off + size])
        for prop, val in (('model_info-hw_rev', 0),
                          ('model_info-hw_rev_end', 255)):
            subprocess.run(['fdtput', '-t', 'u', f, '/', prop, str(val)],
                           check=True)
        dtb = open(f, 'rb').read()
    dtb += b'\0' * (-len(dtb) % PAGE)
    hdr = struct.pack('<4sII', b'DTBH', 2, 1)
    hdr += struct.pack('<8I', chip, plat, sub, 0, 255, PAGE, len(dtb), space)
    return hdr.ljust(PAGE, b'\0') + dtb


kernel = open(a.kernel, 'rb').read()
ramdisk = open(a.ramdisk, 'rb').read() if a.ramdisk else b'\0' * 512
dt = open(a.dt, 'rb').read()
assert dt[:4] == b'DTBH', 'dt must be a DTBH image'
if not a.keep_dt:
    dt = any_rev(dt)

hdr = bytearray(PAGE)
hdr[0:8] = b'ANDROID!'
struct.pack_into('<10I', hdr, 8, len(kernel), 0x10008000, len(ramdisk),
                 0x11000000, 0, 0x10f00000, 0x10000100, PAGE, len(dt), 0)
hdr[48:64] = b'mainline'.ljust(16, b'\0')

img = bytes(hdr) + align(kernel) + align(ramdisk) + align(dt)
assert len(img) <= a.max, f'image too big: {len(img)} > {a.max}'
open(a.output, 'wb').write(img)
print(f'{a.output}: {len(img)} bytes')

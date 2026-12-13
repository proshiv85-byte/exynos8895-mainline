#!/usr/bin/env python3
"""Get the BCM4773 sensor hub patch for the bcm4773-sensorhub driver.

The hub firmware patch is not redistributable here. It is part of
Samsung's kernel: either the GPL source (drivers/sensorhub/brcm/bbdpl/
bbd_patch_file_{dream,great}_p.h) or any Samsung 4.4 kernel image built
from it (a stock boot.img or a BOOT partition dump).

  get-patch.py SOURCE [OUTDIR]

SOURCE is a Samsung kernel source tree or a kernel/boot image. Writes
OUTDIR/bcm4773-sensorhub-dream.patch (S8, S8+) and/or
bcm4773-sensorhub-great.patch (Note 8); copy them to /usr/lib/firmware.
"""
import hashlib
import os
import re
import sys

# sha256 of the patches of Samsung's Android 9 kernels (*_p.h)
KNOWN = {
    "dream": "326f8c947983936bcbccb5dd651b0dd1448984812c742e43f9699b39e7acb456",
    "great": "f18329c6bb432ac1aadea03026d6783b3883393c7e0f02c6e73964cff8c513d2",
}
MAGIC = b"<FormatVersion=0x00010003>\n"


def from_header(path):
    """The header is a list of C string literals; the driver sends them
    with their trailing NUL, as the vendor's sizeof() did."""
    text = open(path, encoding="latin-1").read()
    parts = re.findall(r'"((?:[^"\\]|\\.)*)"', text)
    s = "".join(parts).encode("latin-1").decode("unicode_escape")
    return s.encode("latin-1") + b"\0"


def from_image(path):
    d = open(path, "rb").read()
    for m in re.finditer(re.escape(MAGIC), d):
        end = d.find(b"\0", m.start())
        if end > 0:
            yield d[m.start():end + 1]


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    src, out = sys.argv[1], sys.argv[2] if len(sys.argv) > 2 else "."
    blobs = []
    if os.path.isdir(src):
        d = os.path.join(src, "drivers/sensorhub/brcm/bbdpl")
        for board in KNOWN:
            h = os.path.join(d, "bbd_patch_file_%s_p.h" % board)
            if os.path.exists(h):
                blobs.append(from_header(h))
    else:
        blobs = list(from_image(src))
    found = 0
    for b in blobs:
        h = hashlib.sha256(b).hexdigest()
        for board, ref in KNOWN.items():
            if h == ref:
                name = os.path.join(out, "bcm4773-sensorhub-%s.patch" % board)
                open(name, "wb").write(b)
                print("%s: %d bytes" % (name, len(b)))
                found += 1
    if not found:
        sys.exit("no known BCM4773 patch in %s (%d candidates)" % (src, len(blobs)))


if __name__ == "__main__":
    main()

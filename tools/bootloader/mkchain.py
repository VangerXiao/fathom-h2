#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The files an update over Wi-Fi needs to bring a new h2boot (the card's
fathom/boot/), from a bootloader build:

  h2boot.uimage      the bootloader as a uImage that loads where h2boot runs
                     (its bootloader.bin, gzip'd as a kernel is), named
                     "h2boot <id>": the h2boot in the flash starts it from the
                     card as it would a kernel (bootloader/fathom/bootinstall.c)
  bootloader.erosq   what the new one then writes to the flash: the same file
                     the recovery menu's Install or update takes
  h2boot.txt         the id, and each file's CRC-32 and length, for the player
                     (app/net/update.c)

usage: mkchain.py BOOTLOADER.BIN BOOTLOADER.EROSQ ID OUT_DIR
"""
import gzip
import io
import os
import re
import struct
import sys
import zlib

LOAD = 0x80004000           # X1000_STANDARD_DRAM_BASE: where h2boot is linked, and enters


def uimage(payload: bytes, name: bytes) -> bytes:
    b = io.BytesIO()
    with gzip.GzipFile(fileobj=b, mode="wb", mtime=0, compresslevel=9) as g:
        g.write(payload)
    data = b.getvalue()
    # (Linux, MIPS, kernel, gzip: what every h2boot's loader has been given since the first)
    head = struct.pack(">7I4B", 0x27051956, 0, 0, len(data), LOAD, LOAD, zlib.crc32(data) & 0xFFFFFFFF, 5, 5, 2, 1)
    head += name.ljust(32, b"\0")
    return head[:4] + struct.pack(">I", zlib.crc32(head) & 0xFFFFFFFF) + head[8:] + data


def main() -> int:
    if len(sys.argv) != 5:
        sys.stderr.write(__doc__)
        return 2
    binary, erosq, ident, out = sys.argv[1:]
    if not re.fullmatch(r"[0-9A-Za-z.-]{1,24}", ident):
        sys.exit("mkchain: an id is 1 to 24 of 0-9 A-Z a-z . -")
    payload = open(binary, "rb").read()
    # The entry is the first instruction, and the load address is in the
    # header Rockbox's own loader reads: "BEGINHDR" "LOAD" <address> "ENDH"
    at = payload.find(b"BEGINHDRLOAD", 0, 64)
    if at < 0 or struct.unpack_from("<I", payload, at + 12)[0] != LOAD:
        sys.exit("mkchain: %s isn't a bootloader linked at 0x%x" % (binary, LOAD))
    tar = open(erosq, "rb").read()
    image = uimage(payload, b"h2boot " + ident.encode())
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "h2boot.uimage"), "wb") as f:
        f.write(image)
    with open(os.path.join(out, "bootloader.erosq"), "wb") as f:
        f.write(tar)
    with open(os.path.join(out, "h2boot.txt"), "w") as f:
        f.write("id=%s\n" % ident)
        f.write("erosq=%08x %d\n" % (zlib.crc32(tar) & 0xFFFFFFFF, len(tar)))
        f.write("uimage=%08x %d\n" % (zlib.crc32(image) & 0xFFFFFFFF, len(image)))
    print("h2boot %s: h2boot.uimage %d bytes, bootloader.erosq %d bytes" % (ident, len(image), len(tar)))
    return 0


if __name__ == "__main__":
    sys.exit(main())

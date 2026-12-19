#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# dup-names.py IMAGE: in a raw exFAT image (made by a computer, no partition table) that holds
# /uImage and /uImagf, and /fathom/settings.ini and /fathom/settings.inj, the second of each pair
# is renamed onto the first by hand (the name, its hash and the set checksum), which no file
# system will do: two entries of one name, as a power cut inside a rename onto an existing name
# leaves on exFAT. For trying on the H2 (tools/exfat/loopdev.c) what Linux reads then, and the
# mending of it: cardboot.sh for /uImage, file_dedupe (app/core/fsafe.c, tools/exfat/dedupe.c)
# for the data folder.
import struct, sys
p = sys.argv[1]
d = bytearray(open(p, 'rb').read())
assert d[3:11] == b'EXFAT   '
heap, = struct.unpack_from('<I', d, 88); root, = struct.unpack_from('<I', d, 96)
bps = 1 << d[108]; spc = 1 << d[109]
def clu_off(c): return (heap + (c - 2) * spc) * bps
def rot(c, b): return ((((c << 15) | (c >> 1)) & 0xFFFF) + b) & 0xFFFF
def namehash(name):
    h = 0
    for b in name.upper().encode('utf-16-le'): h = rot(h, b)
    return h
def patch(dir_clu, old, new):
    o = clu_off(dir_clu); n = 0
    for i in range(0, spc * bps, 32):
        e = o + i
        if d[e] != 0x85: continue
        cnt = d[e + 1]; assert d[e + 32] == 0xC0
        nl = d[e + 32 + 3]
        raw = b''.join(bytes(d[e + 64 + k * 32 + 2: e + 64 + k * 32 + 32]) for k in range(cnt - 1))
        name = raw.decode('utf-16-le')[:nl]
        if name == old:
            assert len(new) == len(old)
            nb = new.encode('utf-16-le')
            for k in range(len(nb)):
                d[e + 64 + (k // 30) * 32 + 2 + (k % 30)] = nb[k]
            struct.pack_into('<H', d, e + 32 + 4, namehash(new))
            c = 0
            for j in range((cnt + 1) * 32):
                if j in (2, 3): continue
                c = rot(c, d[e + j])
            struct.pack_into('<H', d, e + 2, c)
            n += 1
        if name == 'fathom' and old.startswith('settings'):
            sub, = struct.unpack_from('<I', d, e + 32 + 20)
            return patch(sub, old, new)
    return n
print('uImagf -> uImage:', patch(root, 'uImagf', 'uImage'))
print('settings.inj -> settings.ini:', patch(root, 'settings.inj', 'settings.ini'))
open(p, 'wb').write(d)

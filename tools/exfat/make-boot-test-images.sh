#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# The exFAT volumes tests/test_exfat_boot.c reads with the bootloader's exFAT
# reader (bootloader/fathom/exfat.c), made by a Mac's own exFAT code so that
# the reader is tried against a file system it didn't write:
#
#   tools/exfat/make-boot-test-images.sh
#
# writes tests/data/exfat-boot/*.img.gz (macOS only: hdiutil and newfs_exfat;
# the test itself runs anywhere, from the files kept in git). Each is a raw
# card image, gzip'd: mostly zeros, and the files in it are a pattern the test
# makes again for itself (pattern() below: 32503 bytes that say where in them
# they are, over and over, begun at a place and marked with a number that
# both come from a hash of the file's path), so a few MB of file cost a few
# KB here, and a sector read from the wrong place, or from another file,
# still shows: 32503 is odd, so two sectors of one file hold the same bytes
# only 16 MB apart.
#
#   whole-4k    no partition table, 4 KB clusters (what a Mac makes by default)
#   mbr-32k     an MBR partition (at sector 1), 32 KB clusters
#   gpt-128k    a GPT partition, 128 KB clusters
#   whole-512   no table, 512-byte clusters, two FATs
#   sector-4k   no table, 4096-byte sectors
#
# and one more for tests/test_exfatboot.c, a player's card (card() below):
#
#   h2-card     no table, what the boot reads and nothing else
#
#   tools/exfat/make-boot-test-images.sh card      makes only that one
#
# What goes on each is in the Python below, and the test's table says the
# same: change one, change the other. The volumes aren't the same twice (the
# times, the serial numbers, where macOS puts things), and the test doesn't
# need them to be: where it needs something of a volume (a fragmented file, a
# chained folder), it checks that it's there.
#
# Images are attached without showing in Finder (-nobrowse), mounted inside
# the work folder, and detached again whatever happens; nothing else is
# touched. EXFAT_WORK names the work folder (default: a new one under TMPDIR),
# EXFAT_OUT another folder for the images (to try the test on a second set:
# test_exfat_boot takes the folder as its argument).
set -eu

[ "$(uname)" = Darwin ] || { echo "make-boot-test-images: macOS only (hdiutil, newfs_exfat)" >&2; exit 1; }
repo=$(cd "$(dirname "$0")/../.." && pwd)
out=${EXFAT_OUT:-$repo/tests/data/exfat-boot}
work=${EXFAT_WORK:-$(mktemp -d "${TMPDIR:-/tmp}/exfat-boot.XXXXXX")}
mkdir -p "$out" "$work/mnt"

dev=""                                      # the image attached now (/dev/diskN), if one is
detach() {
    [ -n "$dev" ] || return 0
    for try in 1 2 3 4 5; do
        hdiutil detach "$dev" >/dev/null 2>&1 && { dev=""; return 0; }
        sleep 1
    done
    hdiutil detach -force "$dev" >/dev/null 2>&1 || echo "make-boot-test-images: $dev is still attached" >&2
    dev=""
}
trap detach EXIT
trap 'exit 1' INT TERM

# attach OPTIONS... IMAGE: $dev (the whole disk) and $part (the volume's device)
attach() {
    lines=$(hdiutil attach -nobrowse -noautofsck "$@" 2>/dev/null | grep '^/dev/disk')
    dev=$(printf '%s\n' "$lines" | head -1 | awk '{print $1}')
    part=$(printf '%s\n' "$lines" | tail -1 | awk '{print $1}')
    [ -n "$dev" ] || { echo "make-boot-test-images: can't attach $*" >&2; exit 1; }
}

# image NAME SIZE LAYOUT CLUSTER SECTOR FATS BIG MANY APPENDS FILL DOUBLES
#   LAYOUT   hdiutil's: NONE, MBRSPUD, GPTSPUD
#   CLUSTER  bytes per cluster (0: what hdiutil made)
#   SECTOR   512 or 4096 (the image attached as a 4096-byte-sector disk)
#   BIG      /uImage's size; MANY: files in /many; APPENDS: to each of /frag's two
#   FILL     1: every free cluster written with 0xEE first (what's past a
#            file's valid length is then visibly not zeros on the card)
#   DOUBLES  1: macOS's "._" files are left on the volume
image() {
    name=$1 size=$2 layout=$3 cluster=$4 sector=$5 fats=$6 big=$7 many=$8 appends=$9
    shift 9
    fill=$1 doubles=$2
    img=$work/$name.dmg
    rm -f "$img"
    hdiutil create -quiet -size "$size" -fs ExFAT -layout "$layout" -volname FATHOM -type UDIF "$img"
    block=""
    [ "$sector" = 512 ] || block="-blocksize $sector"
    if [ "$cluster" != 0 ] || [ "$sector" != 512 ] || [ "$fats" != 1 ]; then
        # (formatted again, with the sizes asked for, where hdiutil put its own)
        # shellcheck disable=SC2086
        attach -nomount $block "$img"
        opts="-R -n $fats -v FATHOM"
        [ "$cluster" = 0 ] || opts="$opts -b $cluster"
        # shellcheck disable=SC2086
        /sbin/newfs_exfat $opts "$part" >/dev/null
        detach
    fi
    # shellcheck disable=SC2086
    attach $block -mountpoint "$work/mnt" "$img"
    python3 - "$work/mnt" "$big" "$many" "$appends" "$fill" "$doubles" <<'EOF'
import os, sys

mnt, big, many, appends, fill, doubles = sys.argv[1], *[int(a) for a in sys.argv[2:7]]
C = os.statvfs(mnt).f_frsize                # the cluster size, as the volume has it

def fnv(s):
    h = 0x811c9dc5
    for b in s.encode():
        h = ((h ^ b) * 0x01000193) & 0xffffffff
    return h

PERIOD = 32503                              # (odd; and no further than gzip looks back, 32506, so it finds the repeat)

def pattern(path, size, start=0):
    """Bytes start .. start+size of the file at `path` (as the test's expected())."""
    seed = fnv(path)
    one = bytearray(j % 251 for j in range(PERIOD))
    for j in range(0, PERIOD, 4096):
        one[j:j + 4] = (((j >> 12) * 0x9e3779b1 + seed) & 0xffffffff).to_bytes(4, "little")
    first = (start + seed) % PERIOD
    return bytes((one * ((first + size) // PERIOD + 1))[first:first + size])

# macOS keeps what exFAT has no place for (here: the mark of which program
# made the file) in a second file, "._name", 4 KB long. They stay on the
# first volume, as on any card a Mac wrote to; elsewhere, and in the folder
# of many files, they're deleted as they come (a cluster each is more than
# the small volumes have), which leaves a deleted entry after each file.
def no_double(path):
    d, n = os.path.split(path)
    if not doubles or d in ("/many", "/gaps"):
        try:
            os.remove(mnt + d + "/._" + n)
        except OSError:
            pass

def put(path, size):
    os.makedirs(os.path.dirname(mnt + path), exist_ok=True)
    with open(mnt + path, "wb") as f:
        f.write(pattern(path, size))
    no_double(path)

# every free cluster written with one byte (then free again)
def fill_free(byte):
    with open(mnt + "/filler", "wb", buffering=0) as f:
        for piece in (1 << 20, 512):        # (until the volume is full, twice: the last odd clusters too)
            try:
                while f.write(byte * piece) == piece:
                    pass
            except OSError:
                pass
    os.remove(mnt + "/filler")
    try:
        os.remove(mnt + "/._filler")
    except OSError:
        pass

if fill:
    fill_free(b"\xee")

# what the boot reads
put("/uImage", big)
put("/linux_cmdline.txt", 97)
put("/fathom/boot-new", 0)
put("/fathom/firmware/bcm43438.bin", C + 1)

# sizes around a cluster
put("/sizes/zero", 0)
put("/sizes/one", 1)
put("/sizes/cluster-less-1", C - 1)
put("/sizes/cluster", C)
put("/sizes/cluster-plus-1", C + 1)
put("/sizes/three-clusters", 3 * C)

# names: other case, folders deep, 15 units to a name entry, the longest, not ASCII
put("/MixedCase.TXT", 33)
put("/Deep/Deeper/Deepest/File.Bin", 1000)
put("/names/exactly-15.name", 15)           # 15 units: one name entry, full
put("/names/exactly-16.names", 16)          # 16: a second entry for one unit
put("/names/thirty-characters-long.30-name", 30)
assert [len(n) for n in ("exactly-15.name", "exactly-16.names", "thirty-characters-long.30-name")] == [15, 16, 30]
longest = "".join(chr(ord("a") + i * 7 % 26) for i in range(251)) + ".BIN"
assert len(longest) == 255
put("/" + longest, 300)
put("/caf\u00e9.txt", 5)                   # (the two that aren't ASCII: never matched, and in nobody's way)
put("/\u65e5\u672c\u8a9e.txt", 6)

# two files grown in turn: each one's clusters end up between the other's,
# which only the FAT can describe (the test checks they did)
step = C + C // 4 + 3
os.makedirs(mnt + "/frag")
with open(mnt + "/frag/a.bin", "wb") as a, open(mnt + "/frag/b.bin", "wb") as b:
    for i in range(appends):
        for f, path in ((a, "/frag/a.bin"), (b, "/frag/b.bin")):
            f.write(pattern(path, step, i * step))
            f.flush()
            os.fsync(f.fileno())
no_double("/frag/a.bin")
no_double("/frag/b.bin")

# written to V, then made longer without writing: ValidDataLength < DataLength
with open(mnt + "/sparse.bin", "wb") as f:
    f.write(pattern("/sparse.bin", C + 77))
    f.flush()
    os.ftruncate(f.fileno(), 4 * C + 100)
no_double("/sparse.bin")

# a folder of many entries, a file's cluster taken between each few so that
# the folder can't grow in one piece (a chained folder), and some of the
# entries deleted again
os.makedirs(mnt + "/many")
os.makedirs(mnt + "/gaps")
put("/many/First.txt", 11)
for i in range(many):
    put("/many/entry-%04d.dat" % i, 0)
    if i % 16 == 5:
        put("/gaps/g-%04d" % i, 1)
    if i % 10 == 3:
        put("/many/doomed-%04d.tmp" % i, 0)
put("/many/last-one.txt", 10)
for i in range(many):
    if i % 10 == 3:
        os.remove(mnt + "/many/doomed-%04d.tmp" % i)
put("/deleted.tmp", 2000)
os.remove(mnt + "/deleted.tmp")

# what the deleted files left in the free clusters, gone (it's most of what
# gzip can't shrink); the first volume keeps it all
if not fill:
    fill_free(b"\0")
EOF
    sync
    detach
    gzip -9 -n -c "$img" > "$out/$name.img.gz"
    rm -f "$img"
    echo "$name: $(wc -c < "$out/$name.img.gz" | tr -d ' ') bytes"
}

# card NAME SIZE: a player's card as h2boot finds it, for the test of the
# start from an exFAT card (tests/test_exfatboot.c, bootloader/fathom/
# exfatboot.c): two kernels that pass uimage_load's checks (a uImage header
# with its two CRCs over the same pattern as above: /uImage gzip'd as the
# H2's kernels are, /uImage.prev not compressed), the
# command line, a brightness, the four markers of an update on trial and the
# count of its starts, the chip's three firmware files with the marker of a
# copy that failed, and the stock system's version. Everything is there at
# once: the test takes away
# what a case shouldn't have (an entry set marked deleted, in memory).
card() {
    name=$1 size=$2
    img=$work/$name.dmg
    rm -f "$img"
    hdiutil create -quiet -size "$size" -fs ExFAT -layout NONE -volname FATHOM -type UDIF "$img"
    attach -mountpoint "$work/mnt" "$img"
    python3 - "$work/mnt" <<'EOF'
import os, struct, sys, zlib

mnt = sys.argv[1]

def fnv(s):
    h = 0x811c9dc5
    for b in s.encode():
        h = ((h ^ b) * 0x01000193) & 0xffffffff
    return h

PERIOD = 32503

def pattern(path, size, start=0):
    seed = fnv(path)
    one = bytearray(j % 251 for j in range(PERIOD))
    for j in range(0, PERIOD, 4096):
        one[j:j + 4] = (((j >> 12) * 0x9e3779b1 + seed) & 0xffffffff).to_bytes(4, "little")
    first = (start + seed) % PERIOD
    return bytes((one * ((first + size) // PERIOD + 1))[first:first + size])

def put(path, data):
    os.makedirs(os.path.dirname(mnt + path), exist_ok=True)
    with open(mnt + path, "wb") as f:
        f.write(data)
    d, n = os.path.split(path)
    try:
        os.remove(mnt + d + "/._" + n)
    except OSError:
        pass

# gzip'd without being made smaller: gzip's header, the data in deflate's
# "stored" blocks, its CRC and its length. (The test's stand-in for Rockbox's
# inflate knows only those blocks; written out here, so that the bytes don't
# depend on the zlib that runs this.)
def stored_gzip(data):
    out = bytearray(b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\x03")
    for i in range(0, len(data), 65535):
        piece = data[i:i + 65535]
        out += struct.pack("<BHH", i + 65535 >= len(data), len(piece), len(piece) ^ 0xffff) + piece
    out += struct.pack("<II", zlib.crc32(data), len(data))
    assert zlib.decompress(bytes(out), 31) == data
    return bytes(out)

# a uImage: U-Boot's 64-byte header (big-endian; Linux, MIPS, a kernel) and
# its data, the pattern of its own path: gzip'd as the H2's kernels are, or
# not compressed
def uimage(path, size, load, entry, label, gz):
    data = pattern(path, size)
    body = stored_gzip(data) if gz else data
    def header(hcrc):
        return struct.pack(">7I4B32s", 0x27051956, hcrc, 1765843200, len(body), load, entry,
                           zlib.crc32(body), 5, 5, 2, 1 if gz else 0, label.encode())
    return header(zlib.crc32(header(0))) + body

# (299929: the gzip's last eight bytes, which h2boot reads again for the
# kernel's length, are then four in one sector of the file and four in the next)
put("/uImage", uimage("/uImage", 299929, 0x80100000, 0x80100400, "Linux-test-new", True))
put("/uImage.prev", uimage("/uImage.prev", 200003, 0x80100000, 0x80100800, "Linux-test-previous", False))
put("/linux_cmdline.txt", b"loglevel=7 panic=10 console=ttyGS0,115200 snd_usb_audio.lowlatency=0 "
    b"firmware_class.path=/mnt/sd/fathom/firmware lpj=5038080 driver_async_probe=dwc2\n")
# two more command lines, for the test to put in its place: one longer than
# the kernel takes (every word says where in the file it is), one that names
# an initrd of its own
put("/cmdline-long.txt", " ".join("w%04d=%04d" % (i, i) for i in range(600)).encode() + b"\n")
put("/cmdline-rd.txt", b"loglevel=7 rd_start=0x81000000 rd_size=0x1000 panic=10\n")
put("/fathom/settings.ini", b"# Fathom\nlibrary.sort = album\ndisplay.brightness = 9\n")
for marker in ("boot-new", "boot-try1", "boot-try2", "boot-back"):
    put("/fathom/" + marker, b"")
# (asks for nothing as it is: a test writes what it wants over its 96 bytes; bootloader/fathom/bootinstall.c)
put("/fathom/boot-install", b"\n" * 96)
put("/fathom/firmware/brcm/BCM43430A1.hcd", pattern("/fathom/firmware/brcm/BCM43430A1.hcd", 5000))
put("/fathom/firmware/brcm/brcmfmac43430-sdio.bin", pattern("/fathom/firmware/brcm/brcmfmac43430-sdio.bin", 9000))
put("/fathom/firmware/brcm/brcmfmac43430-sdio.txt", pattern("/fathom/firmware/brcm/brcmfmac43430-sdio.txt", 700))
put("/fathom/firmware/brcm/.not-copied", b"")
put("/fathom/stock-version", b"name=Linux-3.10.14\ntime=1762858730\n")
# the count of an update's starts that Linux never saw, as Linux makes it
# (cardboot.sh): h2boot overwrites these 512 bytes where they lie (bootcount.c)
put("/fathom/boot-count", b"fathom-boot-count 1 tries 0\n" + b" " * 483 + b"\n")
EOF
    sync
    detach
    gzip -9 -n -c "$img" > "$out/$name.img.gz"
    rm -f "$img"
    echo "$name: $(wc -c < "$out/$name.img.gz" | tr -d ' ') bytes"
}

# With no argument, all of them; "card": only the last (the five the reader's
# test knows stay as they are).
case "${1:-all}" in
all)
    #     name       size layout  cluster sector fats big     many appends fill doubles
    image whole-4k   16m  NONE    0       512    1    4195538 300  20      1    1
    image mbr-32k    16m  MBRSPUD 32768   512    1    3145745 320  14      0    0
    image gpt-128k   24m  GPTSPUD 131072  512    1    2101249 24   8       0    0
    image whole-512  8m   NONE    512     512    2    1572867 60   200     0    0
    image sector-4k  8m   NONE    0       4096   1    2097663 100  20      0    0
    card  h2-card    8m
    ;;
card)
    card  h2-card    8m
    ;;
*)
    echo "usage: make-boot-test-images.sh [card]" >&2
    exit 2
    ;;
esac

rmdir "$work/mnt" 2>/dev/null || true
du -ck "$out"/*.img.gz | tail -1

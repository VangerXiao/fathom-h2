#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# The exFAT volumes tests/test_exfatwalk.c walks with the quick card walk
# (app/library/exfatwalk.c), made by a Mac's own exFAT code so that the walk
# is tried against a file system it didn't write:
#
#   tools/exfat/make-walk-test-images.sh
#
# writes tests/data/exfat-walk/ (macOS only: hdiutil and newfs_exfat; the test
# itself runs anywhere, from the files kept in git):
#
#   walk.img.gz      16 MB, no partition table, 4 KB clusters (a Mac's default).
#                    Folders in folders, names with accents, Japanese, emoji, a
#                    name of 255 characters, names macOS stores its own way
#                    ("R.E.M.", "Who?"), empty folders, files and folders
#                    hidden by a dot, deleted entries among live ones, files of
#                    no length and one made long without being written, a
#                    folder of 3,000 files, and a folder whose clusters lie
#                    apart (found through the FAT).
#   walk.expected    what the walk must say of it: "path<TAB>mtime<TAB>size"
#                    for every file but those of the two large folders, which
#                    follow a rule (MANY and CHAINED below, and the test's
#                    loops: change one, change the other).
#   geom.img.gz      8 MB with 4096-byte sectors, 32 KB clusters and two FATs,
#                    a few files.
#   geom.expected    the same for it.
#   big.img.gz       the first megabytes of a 6 GB volume that holds one file
#                    of 5 GB and 7 bytes (made long, never written: no cluster
#                    of it is in what's kept, nor read by the walk).
#   big.expected     the same for it.
#
# The expected lists come from what was asked of macOS here (each file's name,
# length and date), not from reading the volume back; the Python below then
# reads every image with a reader of its own (entry sets, FAT chains, dates)
# and stops if that, or macOS's own listing of the mounted volume, disagrees
# with them. With build/fatcheck there (cmake --build build), the walk itself
# is run on the images too.
#
# Dates are set per file. macOS writes each with the offset from UTC of the
# Mac's own time zone and marks it valid, so what Linux makes of them is the
# same wherever this runs; the bytes on the volume are not.
#
# macOS keeps what exFAT has no place for (here: the mark of which program
# made the file) in a second file, "._name". They are deleted as they come:
# each leaves a deleted entry behind in its folder, and a cluster that is
# zeroed again at the end, as every free cluster is, so the images stay small.
# Whether there are any depends on what runs this.
#
# The volumes aren't the same twice (serial numbers, where macOS puts things).
# The test doesn't need them to be: what it needs of a volume (a folder found
# through the FAT, deleted entries) it checks is there.
#
# Images are attached without showing in Finder (-nobrowse), mounted inside
# the work folder, and detached again whatever happens; nothing else is
# touched. EXFAT_WORK names the work folder (default: a new one under TMPDIR).
set -eu

[ "$(uname)" = Darwin ] || { echo "make-walk-test-images: macOS only (hdiutil, newfs_exfat)" >&2; exit 1; }
repo=$(cd "$(dirname "$0")/../.." && pwd)
out=$repo/tests/data/exfat-walk
work=${EXFAT_WORK:-$(mktemp -d "${TMPDIR:-/tmp}/exfat-walk.XXXXXX")}
mkdir -p "$out" "$work"

exec python3 - "$repo" "$out" "$work" <<'EOF'
import calendar, gzip, os, signal, struct, subprocess, sys, time, unicodedata

repo, out, work = sys.argv[1:4]
mnt = os.path.join(work, "mnt")
os.makedirs(mnt, exist_ok=True)

MANY, CHAINED = 3000, 300        # files in /Music/Many and /Music/Chained (tests/test_exfatwalk.c has the same)


def quit(*_):
    sys.exit(1)                  # (through the "finally"s: what is attached is detached)


signal.signal(signal.SIGTERM, quit)


def run(*cmd):
    return subprocess.run(cmd, check=True, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True).stdout


def detach(dev):
    for _ in range(5):
        if subprocess.run(["hdiutil", "detach", dev], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0:
            return
        time.sleep(1)
    subprocess.run(["hdiutil", "detach", "-force", dev], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def attach(img, *opts):
    """The image attached as a raw disk: its device (/dev/diskN)."""
    lines = run("hdiutil", "attach", "-nobrowse", "-noautofsck", "-imagekey", "diskimage-class=CRawDiskImage", *opts, img)
    devs = [l.split()[0] for l in lines.splitlines() if l.startswith("/dev/disk")]
    if not devs:
        sys.exit("make-walk-test-images: can't attach " + img)
    return devs[0]


def make_volume(name, size, sector=512, newfs=()):
    """A file of `size` bytes (nothing of it written yet) formatted exFAT by newfs_exfat."""
    img = os.path.join(work, name + ".img")
    if os.path.exists(img):
        os.remove(img)
    with open(img, "wb") as f:
        f.truncate(size)
    block = () if sector == 512 else ("-blocksize", str(sector))
    dev = attach(img, "-nomount", *block)
    try:
        run("/sbin/newfs_exfat", "-v", "WALK", *newfs, dev.replace("/dev/disk", "/dev/rdisk"))
    finally:
        detach(dev)
    return img, block


class Volume:
    """A volume mounted to be filled. plan: what the walk must find, {path as Linux shows it: (mtime, size)}."""

    def __init__(self, img, block):
        self.img, self.block, self.plan, self.dirs, self.n = img, block, {}, [], 0

    def __enter__(self):
        self.dev = attach(self.img, *self.block, "-mountpoint", mnt)
        return self

    def __exit__(self, *exc):
        detach(self.dev)

    def no_double(self, path):
        d, n = os.path.split(path)
        try:
            os.remove(mnt + d + "/._" + n)
        except OSError:
            pass

    def mkdir(self, path):
        os.mkdir(mnt + path)
        self.no_double(path)
        self.dirs.append(path)

    # A date for the next file: a few that try the format (an odd second with
    # hundredths, which the 2-second time field can't hold alone; a leap day;
    # the last second of a year; past 2038), then all different ones.
    DATES = [1700000001.37, 951825600, 946684799, 2200000000, 1234567890.99, 4102444799, 320000000]

    def date(self):
        self.n += 1
        return self.DATES[self.n - 1] if self.n <= len(self.DATES) else 1500000000 + 100003 * self.n

    def file(self, path, size=0, linux=None, data=True, listed=True, mtime=None):
        """A file of `size` bytes: written, or (data=False) only made that long.
        linux: its path as Linux shows it when macOS stores the name its own way."""
        with open(mnt + path, "wb") as f:
            if data:
                f.write(bytes((i * 7 + len(path)) % 251 for i in range(size)))
            else:
                f.truncate(size)
        mtime = self.date() if mtime is None else mtime
        os.utime(mnt + path, (mtime, mtime))
        self.no_double(path)
        if listed:
            self.plan[linux or path] = (int(mtime), size)

    def remove(self, path):
        os.remove(mnt + path)
        self.plan.pop(path, None)


def fill_walk(v):
    v.mkdir("/Music")
    v.file("/Music/01 Plain.flac", 1234)
    v.file("/Music/Empty file.mp3", 0)
    v.file("/Music/Made long.flac", 3000000, data=False)           # DataLength 3,000,000, ValidDataLength 0
    v.file("/Music/Hidden attribute.mp3", 10)
    run("chflags", "hidden", mnt + "/Music/Hidden attribute.mp3")   # (exFAT's Hidden attribute: Linux shows the file)
    v.file("/Music/.hidden-by-name.mp3", 10, listed=False)
    v.mkdir("/Music/.dotfolder")
    v.file("/Music/.dotfolder/inside.mp3", 10, listed=False)
    v.file("/Music/UPPER lower MiXeD.Mp3", 3)
    # names: accents (macOS stores them composed, whichever way they are given), Japanese, emoji
    v.mkdir("/Music/Björk")
    v.mkdir("/Music/Björk/Homogénic")
    v.file("/Music/Björk/Homogénic/01 Jóga.flac", 100)
    v.file("/Music/Björk/Homogénic/02 Hunter.flac", 200)
    v.file(unicodedata.normalize("NFD", "/Music/Björk/Homogénic/03 Unravel décomposé.flac"), 300,
           linux="/Music/Björk/Homogénic/03 Unravel décomposé.flac")
    v.mkdir("/Music/椎名林檎")
    v.mkdir("/Music/椎名林檎/無罪モラトリアム")
    v.file("/Music/椎名林檎/無罪モラトリアム/01 正しい街.flac", 400)
    v.file("/Music/椎名林檎/無罪モラトリアム/02 歌舞伎町の女王.flac", 500)
    v.mkdir("/Music/Emoji 🎵")
    v.file("/Music/Emoji 🎵/🎧 mix 😀.mp3", 600)
    v.file("/Music/Emoji 🎵/𝄞.mp3", 0)
    # names macOS stores its own way: a last '.' as U+F029, ? as U+F025, " as U+F020, * as U+F021
    v.mkdir("/Music/R.E.M.")
    v.mkdir("/Music/R.E.M./Up")
    v.file("/Music/R.E.M./Up/01 Airportman.mp3", 700, linux="/Music/R.E.M/Up/01 Airportman.mp3")
    v.mkdir("/Music/Who?")
    v.file('/Music/Who?/"Live" *.mp3', 800, linux="/Music/Who/Live .mp3")
    # names as long as they come: 255 UTF-16 units, in one-byte and in three-byte characters
    v.mkdir("/Music/Long")
    v.file("/Music/Long/" + "a" * 251 + ".mp3", 1)
    v.file("/Music/Long/" + "長" * 251 + ".mp3", 2)
    v.file("/Music/Long/" + "b" * 15, 3)                           # 15 units: one File Name entry, full
    v.file("/Music/Long/" + "c" * 16, 4)                           # 16: a second entry for one character
    v.file("/Music/Long/" + "d" * 30, 5)                           # 30: two, both full
    v.mkdir("/Music/Empty")
    v.mkdir("/Music/Empty/Nested empty")
    # 20 folders down: the walk goes 16 below where it starts and no further
    path = "/Music/Deep"
    v.mkdir(path)
    for level in range(1, 21):
        path += "/%d" % level
        v.mkdir(path)
        v.file(path + "/level %d.mp3" % level, level)
    # deleted entries among live ones, of one File Name entry and of three; a name deleted and made again
    v.mkdir("/Music/Deleted")
    for name in ("a.mp3", "b.mp3", "c with a name of more than thirty characters.mp3", "d.mp3", "again.mp3", "e.mp3"):
        v.file("/Music/Deleted/" + name, 11)
    for name in ("b.mp3", "c with a name of more than thirty characters.mp3", "again.mp3"):
        v.remove("/Music/Deleted/" + name)
    v.file("/Music/Deleted/again.mp3", 22)
    v.file("/Music/Deleted/f.mp3", 33)
    # 3,000 files in one folder, one in a hundred with something in it
    v.mkdir("/Music/Many")
    for i in range(1, MANY + 1):
        v.file("/Music/Many/t%04d.mp3" % i, i if i % 100 == 0 else 0, mtime=1500000000 + 1001 * i)
    # A folder that can't grow where it lies: each time it is nearly full
    # (128 entries a cluster, three a file) another file takes the cluster
    # after it, so its next one lies apart and macOS chains it through the FAT.
    v.mkdir("/Music/Blockers")
    v.mkdir("/Music/Chained")
    for i in range(1, CHAINED + 1):
        if i % 20 == 1:
            v.file("/Music/Blockers/block %03d.bin" % i, 5000)
        v.file("/Music/Chained/c%03d.mp3" % i, 0, mtime=1600000000 + 7 * i)
    # beside the music folder
    v.mkdir("/Podcasts")
    v.file("/Podcasts/episode.mp3", 4321)
    v.mkdir("/fathom")
    v.file("/fathom/settings.ini", 99)
    v.file("/root file.txt", 5)


def fill_geom(v):
    v.mkdir("/Music")
    v.file("/Music/one.flac", 70000)                                # (three clusters of 32 KB)
    v.file("/Music/two.mp3", 0)
    v.mkdir("/Music/Sub folder")
    for i in range(1, 41):
        v.file("/Music/Sub folder/track %02d with a longer name.ogg" % i, i)


def fill_big(v):
    v.mkdir("/Big")
    v.file("/Big/small.mp3", 1000)
    v.file("/Big/five gigabytes.flac", 5 * 1024 ** 3 + 7, data=False)


# ---------- the volume read back, by a reader of this script's own ----------

class Reader:
    def __init__(self, img):
        self.f = open(img, "r+b")
        bs = self.f.read(512)
        assert bs[3:11] == b"EXFAT   " and bs[510:512] == b"\x55\xaa"
        self.fat_sec, self.fat_len, self.heap_sec, self.count, self.root = struct.unpack_from("<5I", bs, 80)
        self.sec, self.fats = 1 << bs[108], bs[110]
        self.csize = self.sec << bs[109]
        self.facts = {}

    def at(self, c):
        assert 2 <= c < self.count + 2
        return self.heap_sec * self.sec + (c - 2) * self.csize

    def cluster(self, c):
        self.f.seek(self.at(c))
        return self.f.read(self.csize)

    def fat(self, c):
        self.f.seek(self.fat_sec * self.sec + 4 * c)
        return struct.unpack("<I", self.f.read(4))[0]

    def clusters(self, start, size, flags):
        if flags == 3:
            return list(range(start, start + size // self.csize))
        cs = []
        while start != 0xFFFFFFFF:
            assert start not in cs
            cs.append(start)
            start = self.fat(start)
        return cs

    def walk(self, start, size, flags, path, found):
        cs = self.clusters(start, size, flags)
        d = b"".join(self.cluster(c) for c in cs)
        fact = {"clusters": len(cs), "chained": flags != 3,
                "split": any(a + 1 != b for a, b in zip(cs, cs[1:])), "deleted": 0, "last": cs[-1]}
        self.facts[path or "/"] = fact
        i = 0
        while i < len(d) // 32:
            e = d[32 * i:32 * i + 32]
            if e[0] == 0:
                break
            if e[0] != 0x85:
                fact["deleted"] += e[0] < 0x80
                if e[0] == 0x81 and e[1] == 0:          # (the first FAT's bitmap, the one in use)
                    self.bitmap = struct.unpack_from("<I", e, 20)[0]
                i += 1
                continue
            s = d[32 * (i + 1):32 * (i + 2)]
            assert s[0] == 0xC0 and e[1] == 1 + (s[3] + 14) // 15, (path, i)
            units = []
            for k in range(2, e[1] + 1):
                assert d[32 * (i + k)] == 0xC1
                units += struct.unpack_from("<15H", d, 32 * (i + k) + 2)
            assert all(units[:s[3]]) and not any(units[s[3]:]), (path, i)
            name = struct.pack("<%dH" % s[3], *units[:s[3]]).decode("utf-16-le")
            attr, mtime, mdate = struct.unpack_from("<H6xHH", e, 4)
            valid, clu, length = struct.unpack_from("<Q4xIQ", s, 8)
            assert valid <= length
            i += 1 + e[1]
            if name.startswith("."):
                continue
            if attr & 0x10:
                assert length and length % self.csize == 0 and s[1] in (1, 3), (path, name)
                self.walk(clu, length, s[1], path + "/" + name, found)
                continue
            # the date: the fields as a time in UTC, the hundredths' whole seconds, then the entry's own offset
            assert e[23] & 0x80, "macOS wrote a date without its UTC offset: " + path + "/" + name
            t = calendar.timegm((1980 + (mdate >> 9), mdate >> 5 & 15, mdate & 31, mtime >> 11, mtime >> 5 & 63, (mtime & 31) * 2))
            t += e[21] // 100
            off = e[23] & 0x7f
            t -= (off if off < 64 else off - 128) * 900
            assert (path + "/" + name) not in found
            found[path + "/" + name] = (t, length)

    def listing(self):
        found = {}
        self.walk(self.root, 0, 1, "", found)
        return found

    def zero_free(self):
        """Every cluster the bitmap calls free, zeroed (what deleted files leave lying compresses badly)."""
        self.f.seek(self.at(self.bitmap))
        bits = self.f.read((self.count + 7) // 8)
        zeros, n, end = bytes(self.csize), 0, self.f.seek(0, 2)
        for k in range(self.count):
            if not bits[k // 8] >> (k % 8) & 1 and self.at(k + 2) < end:
                if self.cluster(k + 2) != zeros:
                    self.f.seek(self.at(k + 2))
                    self.f.write(zeros)
                    n += 1
        return n


def mounted_listing():
    """The mounted volume as macOS lists it, names put the way Linux shows them (see fill_walk)."""
    mac = str.maketrans({"?": "", '"': "", "*": ""})
    found = {}

    def go(d, shown):
        for n in os.listdir(d):
            if n.startswith("."):
                continue
            p, st = d + "/" + n, os.lstat(d + "/" + n)
            n = unicodedata.normalize("NFC", n).translate(mac)
            if n.endswith("."):
                n = n[:-1] + ""
            if os.path.isdir(p):
                go(p, shown + "/" + n)
            else:
                found[shown + "/" + n] = (int(st.st_mtime), st.st_size)

    go(mnt, "")
    return found


def differ(what, a, b):
    bad = [(p, a.get(p), b.get(p)) for p in sorted(set(a) | set(b)) if a.get(p) != b.get(p)]
    for p, x, y in bad[:10]:
        print("  %s: %r asked, %r %s" % (p, x, y, what))
    if bad:
        sys.exit("make-walk-test-images: %d files differ (%s)" % (len(bad), what))


def build(name, size, fill, keep=None, bulk=(), sector=512, newfs=()):
    img, block = make_volume(name, size, sector, newfs)
    with Volume(img, block) as v:
        fill(v)
        differ("as macOS lists the volume", v.plan, mounted_listing())
    r = Reader(img)
    differ("read from the image", v.plan, r.listing())
    zeroed = r.zero_free()
    differ("read from the image, its free clusters zeroed", v.plan, r.listing())
    r.f.close()
    length = size
    if keep:                                # (only the volume's start: up to the folder `keep`'s last cluster)
        length = (r.at(r.facts[keep]["last"]) + r.csize + 0xFFFFF) & ~0xFFFFF
    with open(img, "rb") as f, open(os.path.join(out, name + ".img.gz"), "wb") as g:
        with gzip.GzipFile(filename="", mode="wb", compresslevel=9, fileobj=g, mtime=0) as z:
            left = length
            while left:
                piece = f.read(min(left, 1 << 20))
                z.write(piece)
                left -= len(piece)
    with open(os.path.join(out, name + ".expected"), "w", encoding="utf-8") as f:
        for p in sorted(v.plan, key=lambda p: p.encode()):
            if not p.startswith(bulk):
                f.write("%s\t%d\t%d\n" % (p, *v.plan[p]))
    print("%s: %d files, %d bytes gzip'd (%d of %d bytes kept), %d free clusters zeroed" %
          (name, len(v.plan), os.path.getsize(os.path.join(out, name + ".img.gz")), length, size, zeroed))
    for d in sorted(r.facts):
        f = r.facts[d]
        if f["clusters"] > 1 or f["deleted"] or f["chained"]:
            print("  %-40s %3d clusters%s%s, %d deleted entries" %
                  (d, f["clusters"], ", through the FAT" if f["chained"] else "", ", lying apart" if f["split"] else "", f["deleted"]))
    # the walk itself, when it has been built
    fatcheck = os.path.join(repo, "build", "fatcheck")
    if os.path.exists(fatcheck):
        got = {}
        for line in run(fatcheck, "--list-direct", img, "", "").splitlines():
            p, m, s = line.rsplit("\t", 2)
            got[p] = (int(m), int(s))
        deep = {p: x for p, x in v.plan.items() if p.count("/") - 1 <= 16}
        differ("by build/fatcheck --list-direct", deep, got)
        print("  build/fatcheck --list-direct agrees (%d files, those more than 16 folders down left out)" % len(got))
    return r.facts


facts = build("walk", 16 << 20, fill_walk, bulk=("/Music/Many/", "/Music/Chained/"))
assert facts["/Music/Chained"]["chained"] and facts["/Music/Chained"]["split"], "the Chained folder is in one piece: " + repr(facts["/Music/Chained"])
assert facts["/Music/Many"]["clusters"] > 50
build("geom", 8 << 20, fill_geom, sector=4096, newfs=("-b", "32768", "-n", "2"))
build("big", 6 << 30, fill_big, keep="/Big")
EOF

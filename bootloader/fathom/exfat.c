/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * h2boot (Fathom): reading an exFAT card.
 *
 * Rockbox's file system code reads FAT only, and cards over 32 GB come
 * formatted exFAT. This is the little of exFAT the boot needs: find the
 * volume, find a file by its path, read it. It never writes: there is no call
 * here that could, and the card is only ever reached through the caller's
 * read callback.
 *
 * It runs where nothing can be debugged, on whatever card is put in, so
 * every field read from the card is checked before it's used and every loop
 * has an end of its own: a FAT chain that goes round, a folder with no end,
 * a cluster number or a size the volume can't hold all come back as
 * EXFAT_E_BAD. tests/test_exfat_boot.c runs it on volumes a Mac made and on
 * those volumes damaged, at random too.
 *
 * On the card (Microsoft's exFAT specification; the field offsets as in
 * Linux's fs/exfat/exfat_raw.h): a boot region of 12 sectors (boot sector,
 * 8 extended boot sectors, OEM parameters, a reserved one, and a sector of
 * the checksum of the 11 before it), the same again as a backup, the FAT (a
 * 32-bit next-cluster number per cluster), then the cluster heap. Folders
 * are clusters of 32-byte entries; a file is a set of them: File (0x85),
 * Stream Extension (0xC0: sizes, first cluster, and whether the FAT is
 * needed at all), then File Name entries (0xC1) of 15 UTF-16 units each.
 *
 * Everything is read byte by byte (no structs laid over the sectors), and
 * all positions are kept in 512-byte sectors of the card, the callback's
 * unit, whatever sector size the volume declares.
 */
#include "exfat.h"

#include <string.h>

#define MAGIC        0x74614678u            /* an open volume */
#define END_OF_CHAIN 0u                     /* fat_next: the chain ends here (0 is never a cluster) */
/* A folder's most bytes: where the walk of one that has no end gives up. The
 * specification allows 256 MB, which is minutes of reading at a start; the
 * boot only looks in / and /fathom, and 8 MB is 262144 entries, more than
 * 65000 files in the one folder (FAT32's whole limit is a quarter of it). */
#define DIR_MAX      (8u << 20)

#define ENTRY        32u
#define E_FILE       0x85
#define E_STREAM     0xc0
#define E_NAME       0xc1
#define ATTR_DIR     0x10u
#define ALLOC_POSSIBLE 0x01u                /* the stream entry's flags */
#define NO_FAT_CHAIN   0x02u

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }

/* ---- the card ---- */

static int rd(struct exfat *fs, uint64_t lba, uint32_t n, void *buf)
{
    return fs->read(fs->ctx, lba, n, buf) ? EXFAT_E_IO : 0;
}

/* n sectors from lba in fs->buf; not read again when they're the ones there */
static int load(struct exfat *fs, uint64_t lba, uint32_t n)
{
    if (fs->buf_n == n && fs->buf_lba == lba)
        return 0;
    fs->buf_n = 0;                          /* (a failed read leaves the buffer half-written) */
    if (rd(fs, lba, n, fs->buf))
        return EXFAT_E_IO;
    fs->buf_lba = lba;
    fs->buf_n = n;
    return 0;
}

/* ---- the boot region ---- */

/* The boot sector at b: its fields into fs, or EXFAT_E_BAD when they can't
 * be an exFAT volume's. Nothing read later is trusted further than these
 * checks: FAT sectors and clusters asked for are inside what's declared here. */
static int boot_sector(struct exfat *fs, const uint8_t *b, uint64_t base)
{
    if (b[0] != 0xeb || b[1] != 0x76 || b[2] != 0x90 || memcmp(b + 3, "EXFAT   ", 8) ||
        b[510] != 0x55 || b[511] != 0xaa)
        return EXFAT_E_BAD;
    for (int i = 11; i < 64; i++)           /* MustBeZero: where FAT keeps its BPB, so no FAT volume passes */
        if (b[i])
            return EXFAT_E_BAD;

    uint64_t vol_len = le64(b + 72);        /* (all in the volume's own sectors) */
    uint32_t fat_off = le32(b + 80), fat_len = le32(b + 84);
    uint32_t heap_off = le32(b + 88), count = le32(b + 92), root = le32(b + 96);
    unsigned sec_shift = b[108], spc_shift = b[109], fats = b[110];

    if (b[105] != 1)                        /* FileSystemRevision's major: another one isn't to be read */
        return EXFAT_E_BAD;
    if (sec_shift < 9 || sec_shift > 12 || spc_shift > 25 - sec_shift)
        return EXFAT_E_BAD;
    if (fats != 1 && fats != 2)
        return EXFAT_E_BAD;
    if (!vol_len || vol_len >> 40)          /* (far past any card; keeps every sum below clear of 64 bits) */
        return EXFAT_E_BAD;
    if (fat_off < 24)                       /* (the two boot regions come first) */
        return EXFAT_E_BAD;
    if (!count || count > 0xfffffff5u)
        return EXFAT_E_BAD;
    if ((uint64_t)fat_len << sec_shift < ((uint64_t)count + 2) * 4)
        return EXFAT_E_BAD;                 /* the FAT has an entry for every cluster */
    if (heap_off < (uint64_t)fat_off + (uint64_t)fat_len * fats)
        return EXFAT_E_BAD;
    if (heap_off > vol_len || (uint64_t)count << spc_shift > vol_len - heap_off)
        return EXFAT_E_BAD;                 /* every cluster is inside the volume */
    if (root < 2 || root - 2 >= count)
        return EXFAT_E_BAD;

    /* VolumeFlags' ActiveFat: with two FATs (TexFAT), which one is current */
    if (fats == 2 && (b[106] & 1))
        fat_off += fat_len;                 /* (below heap_off, checked above: no overflow) */

    unsigned to512 = sec_shift - 9;
    fs->sec_shift = (uint8_t)sec_shift;
    fs->clus_shift = (uint8_t)(sec_shift + spc_shift);
    fs->base = base;
    fs->fat_lba = base + ((uint64_t)fat_off << to512);
    fs->heap_lba = base + ((uint64_t)heap_off << to512);
    fs->clusters = count;
    fs->root = root;
    return 0;
}

/* One boot region, 12 volume sectors from card sector base + at: the boot
 * sector's fields into fs, and the checksum (of the first 11 sectors, less
 * VolumeFlags and PercentInUse, which change while a volume is in use)
 * against every copy of it in the 12th. want_shift: the sector size the
 * region was looked for at (the backup's place depends on it), or 0. */
static int boot_region(struct exfat *fs, uint64_t base, uint64_t at, unsigned want_shift)
{
    int r = load(fs, base + at, 1);
    if (r)
        return r;
    r = boot_sector(fs, fs->buf, base);
    if (r)
        return r;
    if (want_shift && fs->sec_shift != want_shift)
        return EXFAT_E_BAD;

    uint32_t per = 1u << (fs->sec_shift - 9);             /* 512-byte sectors in one of the volume's */
    uint32_t sum = 0;
    for (uint32_t i = 0, n; i < 11 * per; i += n) {
        n = 11 * per - i < EXFAT_BUF_SECTORS ? 11 * per - i : EXFAT_BUF_SECTORS;
        r = load(fs, base + at + i, n);
        if (r)
            return r;
        for (uint32_t j = 0; j < n * 512; j++) {
            if (i == 0 && (j == 106 || j == 107 || j == 112))
                continue;
            sum = (sum << 31 | sum >> 1) + fs->buf[j];
        }
    }
    r = load(fs, base + at + 11 * per, per);              /* (8 sectors at most: fits) */
    if (r)
        return r;
    for (uint32_t j = 0; j < per * 512; j += 4)
        if (le32(fs->buf + j) != sum)
            return EXFAT_E_BAD;
    return 0;
}

/* The volume starting at card sector base, if it says it's exFAT: its main
 * boot region, or its backup when the main one fails. The backup is 12 of
 * the volume's sectors in, and the sector size is in the boot sector that
 * just failed: each of the four sizes is tried, and a backup counts only
 * where its own boot sector says that size. */
static int volume(struct exfat *fs, uint64_t base)
{
    int r = load(fs, base, 1);
    if (r)
        return r;
    if (memcmp(fs->buf + 3, "EXFAT   ", 8))
        return EXFAT_E_NONE;

    int io = 0;
    r = boot_region(fs, base, 0, 0);
    for (unsigned shift = 9; r && shift <= 12; shift++) {
        io |= r == EXFAT_E_IO;
        r = boot_region(fs, base, (uint64_t)12 << (shift - 9), shift);
    }
    if (!r)
        return 0;
    return io || r == EXFAT_E_IO ? EXFAT_E_IO : EXFAT_E_BAD;
}

/* GPT's "basic data" type, as stored (EBD0A0A2-B9E5-4433-87C0-68B6B72699C7):
 * FAT, exFAT and NTFS alike, and the only type Rockbox mounts */
static const uint8_t basic_data[16] = {
    0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44, 0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7,
};

#define GPT_ENTRIES 128u                    /* as many as a table normally has; no more are looked at */
#define GPT_TRIES   8                       /* basic data partitions tried (cardfs.c's MAX_PARTS): a table full of
                                             * entries that all say exFAT and aren't must not take a minute */

int exfat_open(struct exfat *fs, exfat_read_fn read, void *ctx)
{
    if (!fs)
        return EXFAT_E_INVAL;
    fs->magic = 0;                          /* (closed, until this open has succeeded) */
    if (!read)
        return EXFAT_E_INVAL;
    fs->read = read;
    fs->ctx = ctx;
    fs->buf_n = 0;
    fs->fat_cached = 0;
    fs->cur_first = 0;

    /* the whole card (no partition table) */
    int r = volume(fs, 0);
    if (r != EXFAT_E_NONE)
        goto out;

    /* a partition table: the partitions Rockbox would try (see cardfs.c), in
     * the table's order, the first that opens. One that says exFAT and fails
     * doesn't stop the others being tried, but is what's reported if none
     * opens. The table's sector is kept in fs->fat (not in use yet): fs->buf
     * is read into by every try. */
    uint8_t *t = fs->fat;
    int said = EXFAT_E_NONE;
    memcpy(t, fs->buf, 512);
    if (t[510] != 0x55 || t[511] != 0xaa)
        return EXFAT_E_NONE;
    int gpt = 0;
    for (int i = 0; i < 4; i++) {
        const uint8_t *e = t + 446 + 16 * i;
        if (e[0] & 0x7f)                    /* an entry starts with 0x00 or 0x80: anything else there is a boot
                                             * sector's code (a FAT volume with no table), not a table (as Linux) */
            return EXFAT_E_NONE;
        gpt |= e[4] == 0xee;
    }
    if (!gpt) {
        for (int i = 0; i < 4; i++) {
            const uint8_t *e = t + 446 + 16 * i;
            uint32_t start = le32(e + 8);
            if (!e[4] || e[4] == 0x05 || e[4] == 0x0f || !start)
                continue;                   /* (unused, or an extended one) */
            r = volume(fs, start);
            if (!r)
                goto out;
            if (r != EXFAT_E_NONE && said != EXFAT_E_BAD)
                said = r;
        }
    } else {
        if (rd(fs, 1, 1, t))
            return EXFAT_E_IO;
        if (memcmp(t, "EFI PART", 8))
            return EXFAT_E_NONE;
        uint64_t at = le64(t + 72);
        uint32_t count = le32(t + 80), size = le32(t + 84);
        unsigned per_shift = size == 128 ? 2 : size == 256 ? 1 : size == 512 ? 0 : 9;
        if (per_shift == 9 || at < 2 || at >> 40)
            return EXFAT_E_NONE;
        if (count > GPT_ENTRIES)
            count = GPT_ENTRIES;
        for (uint32_t i = 0, tries = 0; i < count && tries < GPT_TRIES; i++) {
            uint32_t in_sector = i & ((1u << per_shift) - 1);
            if (!in_sector && rd(fs, at + (i >> per_shift), 1, t)) {
                said = said == EXFAT_E_BAD ? said : EXFAT_E_IO;
                break;
            }
            const uint8_t *e = t + in_sector * size;
            uint64_t start = le64(e + 32);
            if (memcmp(e, basic_data, 16) || le64(e + 48) || start < 34 || start >> 40)
                continue;                   /* (the EFI system partition, one with flags: Rockbox skips them too) */
            tries++;
            r = volume(fs, start);
            if (!r)
                goto out;
            if (r != EXFAT_E_NONE && said != EXFAT_E_BAD)
                said = r;
        }
    }
    return said;

out:
    if (r)
        return r;
    fs->fat_cached = 0;                     /* (it held the partition table) */
    fs->magic = MAGIC;
    return 0;
}

/* ---- clusters and the FAT ---- */

static int cluster_ok(const struct exfat *fs, uint32_t c)
{
    return c >= 2 && c - 2 < fs->clusters;
}

/* a cluster's first sector on the card (c: checked by cluster_ok) */
static uint64_t cluster_lba(const struct exfat *fs, uint32_t c)
{
    return fs->heap_lba + ((uint64_t)(c - 2) << (fs->clus_shift - 9));
}

/* The cluster after c in its chain: *next, END_OF_CHAIN at the chain's end.
 * A FAT entry that isn't a cluster of this volume (free, bad, out of range)
 * is EXFAT_E_BAD. The FAT's sector is read only when it isn't the one from
 * the last call. */
static int fat_next(struct exfat *fs, uint32_t c, uint32_t *next)
{
    if (!cluster_ok(fs, c))
        return EXFAT_E_BAD;
    uint64_t lba = fs->fat_lba + (c >> 7);  /* (128 entries of 4 bytes to a 512-byte sector) */
    if (fs->fat_cached != lba) {
        fs->fat_cached = 0;
        if (rd(fs, lba, 1, fs->fat))
            return EXFAT_E_IO;
        fs->fat_cached = lba;
    }
    uint32_t v = le32(fs->fat + (c & 127) * 4);
    if (v >= 0xfffffff8u)                   /* (0xFFFFFFFF; the few below it are read as the end too, as Linux does) */
        v = END_OF_CHAIN;
    else if (!cluster_ok(fs, v))
        return EXFAT_E_BAD;
    *next = v;
    return 0;
}

/* A chain that goes round, found without remembering every cluster (Brent's
 * way): a marked cluster, moved up to where the walk is at each power of two
 * steps; the walk meeting its mark again has gone round. Finds a loop of n
 * clusters within about 3n steps of entering it, so a damaged FAT costs
 * little before it's given up on (the caps on a walk's length are still what
 * bounds it). A file whose chain joins itself so late that its length is
 * reached before the walk has gone round reads the wrong clusters without an
 * error: nothing in the FAT says which of two files a cluster belongs to. */
static void loop_start(struct exfat_loop *l, uint32_t c)
{
    l->mark = c;
    l->steps = 0;
    l->limit = 1;
}

static int loop_step(struct exfat_loop *l, uint32_t c)
{
    if (c == l->mark)
        return EXFAT_E_BAD;
    if (++l->steps == l->limit) {
        l->mark = c;
        l->steps = 0;
        l->limit <<= 1;
    }
    return 0;
}

/* Cluster number idx (0: the first) of file f: *clu. A contiguous file's is
 * arithmetic; a chained one's is idx steps along the FAT, taken from where
 * the last call for the same file got to when that's not past idx, so that
 * reading a file from its start to its end walks its chain once (and is
 * watched as one walk for going round). */
static int cluster_at(struct exfat *fs, const struct exfat_file *f, uint32_t idx, uint32_t *clu)
{
    if (!cluster_ok(fs, f->first))
        return EXFAT_E_BAD;
    if (f->flags & EXFAT_F_CONTIG) {
        if (idx >= fs->clusters - (f->first - 2))
            return EXFAT_E_BAD;
        *clu = f->first + idx;
        return 0;
    }
    uint32_t c = f->first, i = 0;
    struct exfat_loop l;
    if (fs->cur_first == f->first && fs->cur_idx <= idx) {
        c = fs->cur_clu;
        i = fs->cur_idx;
        l = fs->cur_loop;
    } else {
        loop_start(&l, c);
    }
    while (i < idx) {                       /* (idx is below the volume's cluster count: exfat_read sees to it) */
        uint32_t next;
        int r = fat_next(fs, c, &next);
        if (r)
            return r;
        if (next == END_OF_CHAIN || loop_step(&l, next))
            return EXFAT_E_BAD;             /* (shorter than the file's size, or going round) */
        c = next;
        i++;
    }
    fs->cur_first = f->first;
    fs->cur_idx = idx;
    fs->cur_clu = c;
    fs->cur_loop = l;
    *clu = c;
    return 0;
}

/* ---- folders ---- */

/* An entry set as it's read, one 32-byte entry at a time (a set can cross
 * sectors and clusters, and can be 256 entries long: it's never held whole).
 * `left` is how many of its secondary entries are still to come: 0 between
 * sets. */
struct set {
    uint8_t  left;
    uint8_t  names;                         /* File Name entries still needed for name_len units */
    uint8_t  name_len, got;
    uint8_t  stream;                        /* the Stream Extension entry is the next one */
    uint8_t  sflags;                        /* its GeneralSecondaryFlags */
    uint16_t attr, want, sum;               /* FileAttributes; SetChecksum as stored, and as summed so far */
    uint32_t first;
    uint64_t size, valid;
};

static uint16_t entry_sum(const uint8_t *e, uint16_t sum, int primary)
{
    for (unsigned i = 0; i < ENTRY; i++) {
        if (primary && (i == 2 || i == 3))  /* (the checksum's own two bytes) */
            continue;
        sum = (uint16_t)((uint16_t)(sum << 15 | sum >> 1) + e[i]);
    }
    return sum;
}

enum { FEED_MORE, FEED_END, FEED_SET };

/* The next entry of a folder: FEED_END at the folder's end marker, FEED_SET
 * when e completed a set that holds together (its name is in fs->name),
 * FEED_MORE otherwise.
 *
 * A set holds together when the File entry is followed by exactly the
 * SecondaryCount entries it announces: a Stream Extension, the File Name
 * entries its NameLength needs, then nothing but more File Name entries or
 * benign secondaries (vendor extensions), and all of them sum to
 * SetChecksum. An entry that doesn't fit ends the set unfinished, as a
 * write the power cut short leaves it, and is itself looked at afresh (it
 * may start the next set). Entries not in use (deleted files: bit 7 clear),
 * and the other primaries (bitmap, up-case table, label), are passed over. */
static int feed(struct exfat *fs, struct set *s, const uint8_t *e)
{
    unsigned type = e[0];
    if (s->left) {
        unsigned need = (e[3] + 14u) / 15u; /* (of a Stream Extension: the name entries its NameLength takes) */
        int fits;
        if (s->stream)
            fits = type == E_STREAM && e[3] && need < s->left;
        else if (s->names)
            fits = type == E_NAME;
        else
            fits = type == E_NAME || (type & 0xe0) == 0xe0;
        if (!fits) {
            s->left = 0;                    /* torn: dropped, and e read again as a set's first */
        } else {
            if (s->stream) {
                s->stream = 0;
                s->sflags = e[1];
                s->name_len = e[3];
                s->names = (uint8_t)need;
                s->got = 0;
                s->valid = le64(e + 8);
                s->first = le32(e + 20);
                s->size = le64(e + 24);
            } else if (s->names) {
                s->names--;
                for (unsigned i = 0; i < 15 && s->got < s->name_len; i++)
                    fs->name[s->got++] = le16(e + 2 + 2 * i);
            }
            s->sum = entry_sum(e, s->sum, 0);
            if (--s->left)
                return FEED_MORE;
            return s->sum == s->want ? FEED_SET : FEED_MORE;
        }
    }
    if (type == 0x00)
        return FEED_END;
    if (type == E_FILE && e[1] >= 2) {      /* (a stream entry and a name entry at least) */
        s->left = e[1];
        s->stream = 1;
        s->names = 0;
        s->want = le16(e + 2);
        s->attr = le16(e + 4);
        s->sum = entry_sum(e, 0, 1);
    }
    return FEED_MORE;
}

/* What a completed set says of its file, as an exfat_file: 1, or 0 when the
 * volume can't hold what it says (the set is whole, but written wrong). */
static int set_file(const struct exfat *fs, const struct set *s, struct exfat_file *f)
{
    f->flags = (s->attr & ATTR_DIR ? EXFAT_F_DIR : 0) | (s->sflags & NO_FAT_CHAIN ? EXFAT_F_CONTIG : 0);
    f->size = s->size;
    f->valid = s->valid;
    f->first = s->first;
    if (!(s->sflags & ALLOC_POSSIBLE))      /* no clusters: the first-cluster and length fields mean nothing */
        f->size = 0;
    if (!f->size) {
        f->valid = 0;
        f->first = 0;
        f->flags &= ~EXFAT_F_CONTIG;
        return 1;
    }
    uint64_t csize = (uint64_t)1 << fs->clus_shift;
    if (f->size > (uint64_t)fs->clusters << fs->clus_shift || f->valid > f->size || !cluster_ok(fs, f->first))
        return 0;
    uint64_t n = (f->size + csize - 1) >> fs->clus_shift;
    if ((f->flags & EXFAT_F_CONTIG) && n > fs->clusters - (f->first - 2))
        return 0;                           /* (its run of clusters ends past the volume's last) */
    return 1;
}

/* fn for each whole set of folder d (its name in fs->name, len units; sane:
 * set_file's answer): fn's first answer that isn't 0, or 0 at the folder's
 * end, or <0.
 *
 * Read 4 KB at a time, cluster after cluster: counted for a folder with a
 * size, along the FAT to its end for a chained one. The walk ends at the
 * end marker, at the folder's size, at the chain's end, or as EXFAT_E_BAD
 * when the root's chain goes on past what a folder may be. */
typedef int (*walk_fn)(void *ctx, struct exfat *fs, unsigned len, const struct exfat_file *f, int sane);

static int walk(struct exfat *fs, const struct exfat_file *d, walk_fn fn, void *ctx)
{
    if (!(d->flags & EXFAT_F_DIR))
        return EXFAT_E_INVAL;
    uint32_t limit = DIR_MAX >> fs->clus_shift;
    if (!limit)
        limit = 1;                          /* (clusters of 16 and 32 MB: one of them) */
    if (limit > fs->clusters)
        limit = fs->clusters;
    if (!(d->flags & EXFAT_F_ROOT)) {
        uint64_t n = (d->size >> fs->clus_shift) + ((d->size & (((uint64_t)1 << fs->clus_shift) - 1)) != 0);
        if (n < limit)
            limit = (uint32_t)n;
    }
    if (!limit)
        return 0;                           /* (an empty folder with no cluster) */
    uint32_t clu = d->first;
    if (!cluster_ok(fs, clu))
        return EXFAT_E_BAD;

    uint32_t per = 1u << (fs->clus_shift - 9);            /* a cluster's sectors */
    struct set s;
    struct exfat_loop l;
    memset(&s, 0, sizeof s);                /* (left 0: between sets) */
    loop_start(&l, clu);
    for (uint32_t done = 0; done < limit; done++) {
        uint64_t lba = cluster_lba(fs, clu);
        for (uint32_t at = 0, n; at < per; at += n) {
            n = per - at < EXFAT_BUF_SECTORS ? per - at : EXFAT_BUF_SECTORS;
            int r = load(fs, lba + at, n);
            if (r)
                return r;
            for (uint32_t e = 0; e < n * 512; e += ENTRY) {
                r = feed(fs, &s, fs->buf + e);
                if (r == FEED_END)
                    return 0;
                if (r != FEED_SET)
                    continue;
                struct exfat_file f;
                int sane = set_file(fs, &s, &f);
                r = fn(ctx, fs, s.name_len, &f, sane);
                if (r)
                    return r;
                r = load(fs, lba + at, n);  /* (fn may have read something else into the buffer) */
                if (r)
                    return r;
            }
        }
        if (done + 1 == limit && !(d->flags & EXFAT_F_ROOT))
            break;                          /* (its size's last cluster: what the FAT has after it isn't asked) */
        if (d->flags & EXFAT_F_CONTIG) {
            if (!cluster_ok(fs, ++clu))
                return EXFAT_E_BAD;
        } else {
            uint32_t next;
            int r = fat_next(fs, clu, &next);
            if (r)
                return r;
            if (next == END_OF_CHAIN)
                return 0;
            if (loop_step(&l, next))
                return EXFAT_E_BAD;
            clu = next;
        }
    }
    return d->flags & EXFAT_F_ROOT ? EXFAT_E_BAD : 0;     /* (the root: still chained on after all a folder can be) */
}

static unsigned fold(unsigned c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

struct match {
    const char *name;                       /* one part of a path, len characters */
    unsigned len;
    struct exfat_file *out;
};

static int match_entry(void *ctx, struct exfat *fs, unsigned len, const struct exfat_file *f, int sane)
{
    const struct match *m = ctx;
    if (len != m->len)
        return 0;
    for (unsigned i = 0; i < len; i++) {
        unsigned c = (unsigned char)m->name[i];
        if (c >= 0x80 || fold(fs->name[i]) != fold(c))    /* (a byte of UTF-8 in the path matches nothing) */
            return 0;
    }
    if (!sane)
        return EXFAT_E_BAD;
    *m->out = *f;
    return 1;
}

int exfat_find(struct exfat *fs, const char *path, struct exfat_file *f)
{
    if (!fs || fs->magic != MAGIC || !path || !f)
        return EXFAT_E_INVAL;
    struct exfat_file cur, next;
    cur.size = cur.valid = 0;
    cur.first = fs->root;
    cur.flags = EXFAT_F_DIR | EXFAT_F_ROOT;
    for (const char *p = path;;) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        size_t len = 0;
        while (p[len] && p[len] != '/')
            len++;
        if (!(cur.flags & EXFAT_F_DIR) || len > EXFAT_NAME_MAX)
            return EXFAT_E_NOENT;
        struct match m = {p, (unsigned)len, &next};
        int r = walk(fs, &cur, match_entry, &m);
        if (r <= 0)
            return r ? r : EXFAT_E_NOENT;
        cur = next;
        p += len;
    }
    *f = cur;
    return 0;
}

struct lister {
    exfat_list_fn fn;
    void *ctx;
};

static int list_entry(void *ctx, struct exfat *fs, unsigned len, const struct exfat_file *f, int sane)
{
    const struct lister *l = ctx;
    return sane ? l->fn(l->ctx, fs->name, len, f) : 0;
}

int exfat_list(struct exfat *fs, const struct exfat_file *dir, exfat_list_fn fn, void *ctx)
{
    if (!fs || fs->magic != MAGIC || !dir || !fn)
        return EXFAT_E_INVAL;
    struct lister l = {fn, ctx};
    return walk(fs, dir, list_entry, &l);
}

/* ---- files ---- */

uint64_t exfat_size(const struct exfat_file *f)
{
    return f->size;
}

int exfat_is_dir(const struct exfat_file *f)
{
    return (f->flags & EXFAT_F_DIR) != 0;
}

int exfat_first_lba(struct exfat *fs, const struct exfat_file *f, uint64_t *lba)
{
    if (!fs || fs->magic != MAGIC || !f || !lba || (f->flags & EXFAT_F_DIR))
        return EXFAT_E_INVAL;
    if (!f->valid || f->valid > f->size || f->size > (uint64_t)fs->clusters << fs->clus_shift
        || !cluster_ok(fs, f->first))
        return EXFAT_E_BAD;
    *lba = cluster_lba(fs, f->first);
    return 0;
}

int32_t exfat_read(struct exfat *fs, const struct exfat_file *f, uint64_t off, void *buf, uint32_t len)
{
    if (!fs || fs->magic != MAGIC || !f || (f->flags & EXFAT_F_DIR) || (!buf && len))
        return EXFAT_E_INVAL;
    if (off >= f->size || !len)
        return 0;
    if (len > 0x7fffffffu)
        len = 0x7fffffffu;
    if (len > f->size - off)
        len = (uint32_t)(f->size - off);
    /* (f may not be from exfat_find: what it says is checked here as well.
     * Past this, no cluster number asked for reaches the volume's count.) */
    if (f->size > (uint64_t)fs->clusters << fs->clus_shift || f->valid > f->size || !cluster_ok(fs, f->first))
        return EXFAT_E_BAD;

    /* from the card up to ValidDataLength, zeros from there to the size */
    uint8_t *dst = buf;
    uint32_t n = off < f->valid ? (f->valid - off < len ? (uint32_t)(f->valid - off) : len) : 0;
    memset(dst + n, 0, len - n);

    uint32_t per = 1u << (fs->clus_shift - 9);            /* a cluster's sectors */
    while (n) {
        uint32_t idx = (uint32_t)(off >> fs->clus_shift), clu;
        int r = cluster_at(fs, f, idx, &clu);
        if (r)
            return r;
        uint32_t in_clus = (uint32_t)(off & (((uint64_t)1 << fs->clus_shift) - 1));
        uint32_t sec = in_clus >> 9, in_sec = in_clus & 511;
        uint64_t lba = cluster_lba(fs, clu) + sec;
        uint32_t take;

        if (in_sec || n < 512) {            /* part of a sector: by way of the work buffer */
            r = load(fs, lba, 1);
            if (r)
                return r;
            take = 512 - in_sec < n ? 512 - in_sec : n;
            memcpy(dst, fs->buf + in_sec, take);
        } else {
            /* whole sectors, straight into the caller's buffer: to the end
             * of this cluster, and on through the clusters after it for as
             * long as each is the next one on the card */
            uint32_t want = n >> 9 < EXFAT_RUN_SECTORS ? n >> 9 : EXFAT_RUN_SECTORS;
            uint32_t run = per - sec < want ? per - sec : want;
            uint32_t last = clu;
            while (run < want) {
                uint32_t next;
                r = cluster_at(fs, f, ++idx, &next);
                if (r)
                    return r;
                if (next != last + 1)
                    break;                  /* (the next loop round starts there: cluster_at has it already) */
                last = next;
                run += per < want - run ? per : want - run;
            }
            r = rd(fs, lba, run, dst);
            if (r)
                return r;
            take = run << 9;
        }
        dst += take;
        off += take;
        n -= take;
    }
    return (int32_t)len;
}

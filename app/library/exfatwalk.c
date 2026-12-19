/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * The quick walk of an exFAT card (exfatwalk.h). Everything here follows
 * Linux 6.18's fs/exfat, function by function, since what the library keeps
 * came from that driver's readdir() and stat(): where the driver is lenient
 * this is too, and where what it would show can't be told from the card alone
 * the walk fails (-1) and the caller's ordinary walk takes over.
 *
 * What the driver does, and what's done with it here:
 *
 * The listing (dir.c exfat_readdir, exfat_iterate). A folder is read entry by
 * entry up to the first one of type 0x00, or its end. Only a File entry
 * (0x85) starts something: any other entry met there (deleted ones, type
 * below 0x80; the root's bitmap, upcase table and label; secondaries left
 * without their File entry) is stepped over one at a time. Here too.
 *   A File entry's set is its SecondaryCount entries after it. The driver
 * wants a Stream entry (0xC0) then a File Name entry (0xC1) then more names
 * or benign secondaries (exfat_get_dentry_set); a set that isn't so is
 * skipped, and one of fewer than three entries has an empty name, which ends
 * the listing there (exfat_iterate). The set's checksum is not looked at,
 * by readdir() or by a lookup: a set with a wrong one is listed like any
 * other, and so it is here. The name is the File Name entries' characters up
 * to the first 0x0000 (exfat_get_uniname_from_ext_entry), not the Stream
 * entry's NameLength.
 *   What stat() then shows is found by name, though (namei.c exfat_find,
 * dir.c exfat_find_dir_entry), and by other rules: the Stream entry's
 * NameLength and NameHash must be the looked-up name's, the names must fill
 * the set, and where two sets would do, the one found depends on what was
 * looked up last. So this walk takes only the sets both agree on: a Stream
 * entry, then exactly the File Name entries NameLength asks for and nothing
 * else, no 0x0000 before NameLength characters and one right after them, the
 * NameHash the driver would compute, and no other set of the same name
 * (compared as the driver does, through the card's upcase table) in the
 * folder. Any File entry that heads something else: -1.
 *
 * Names (nls.c exfat_utf16_to_utf8, fs/nls utf16s_to_utf8s), mounted
 * iocharset=utf8, the driver's default: UTF-16 to UTF-8 as stored, case and
 * all; a surrogate pair is one four-byte character. A surrogate without its
 * pair is left out of the name by readdir(), which stat() then can't find:
 * -1. A '/' in a name makes getdents() fail (fs/readdir.c verify_dirent_name):
 * -1. A name ending in '.' is looked up without its dots unless the card is
 * mounted keep_last_dots (namei.c exfat_striptail_len): -1 without that
 * option. (macOS stores such a name with U+F029 in the dot's place, and
 * ?:*"<>| as U+F020 and up: ordinary characters to the driver and here.)
 * Characters the driver calls bad in a new name ("*:<>?\| and below 0x20) are
 * fine in a lookup, and here.
 *
 * Hidden and system files: the driver shows them, and so does this (fatwalk
 * does too); a volume label is an entry of its own type, never a file.
 * Names starting with '.' are skipped, as the library's walk() skips them.
 *
 * The size (exfat_find): the Stream entry's DataLength, not ValidDataLength
 * (a file made longer without being written has ValidDataLength 0 and its
 * full size in stat()). The driver refuses, or shows otherwise, a file whose
 * size needs more clusters than the card has in use, one with a size and no
 * first cluster, a ValidDataLength past the size: -1.
 *
 * The date (misc.c exfat_get_entry_time): LastModified's DOS date and time
 * through mktime64() as they are (no check of month or day), plus the 10 ms
 * field's whole seconds (0, 1 or 2: it isn't checked either). Then the entry's
 * own UTC offset when its top bit says it's valid (quarter hours, seven bits,
 * two's complement: macOS, Windows and Linux all write one), else the mount's
 * time_offset=, 0 by default: local time taken as UTC, which is also what the
 * H2's FAT cards get (fatwalk.c). Mounted sys_tz the driver uses the kernel's
 * own time zone instead, which can't be asked from here: exfatwalk() fails.
 *
 * Folders: one whose Stream entry says NoFatChain (flags 3) is DataLength's
 * clusters in a row from its first; any other (flags 1, and the root) is
 * followed through the FAT to its end, whatever DataLength says
 * (exfat_readdir; fatent.c exfat_ent_get for what the FAT may hold). A
 * folder of DataLength 0 is empty. One of two or more clusters in a row with
 * no end mark (full to its last entry): -1, see read_dir.
 */
#include "exfatwalk.h"
#include "core/bytes.h"
#include "core/utf8.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DIR_PIECE 4096
/* The most of a folder that is read: 65,536 entries, 2 MB, as fatwalk (where
 * it is FAT32's own limit). exFAT's is 8,388,608 entries: a folder past this
 * (some 13,000 files with names of 31 to 45 characters) is left to the
 * kernel. */
#define DIR_MAX (65536u * 32)
#define UPCASE_MAX (256u * 1024)          /* an upcase table is 128 KB at most, written out in full */
#define PATH_CAP 4096                     /* PATH_MAX: stat() fails for a longer path */
#define NAME_CAP (255 * 3 + 1)            /* 255 UTF-16 units as UTF-8 */
#define DEPTH_MAX 16                      /* as the library's walk() and fatwalk */
#define EOC 0xFFFFFFFFu

typedef struct {
    int fd;
    unsigned sec_bits, clu_bits;          /* bytes per sector and per cluster, as powers of two */
    uint32_t num_clusters;                /* ClusterCount + 2: clusters are numbered 2 .. num_clusters - 1 */
    uint32_t root;
    uint64_t fat_off, heap_off;           /* the FAT and cluster 2, bytes from the partition's start */
    uint8_t fat_buf[512];                 /* the piece of the FAT last read */
    int64_t fat_buf_no;
    uint16_t *up[256];                    /* the upcase table, 256 characters a page; NULL: a page of characters that stay as they are */
    uint64_t map_off;                     /* the allocation bitmap */
    uint32_t map_seen, map_used;          /* clusters whose bit was counted so far, and those of them in use */
    exfatwalk_opts_t o;
    fatwalk_cb cb;
    void *ctx;
    int stop;
    int failed;
    char path[PATH_CAP];
} xw_t;

static int fail(xw_t *x, const char *why)
{
    if (!x->failed && x->o.stats) x->o.stats->why = why;
    x->failed = x->stop = 1;
    return -1;
}

static int rd(xw_t *x, uint64_t off, void *buf, size_t n)
{
    return pread(x->fd, buf, n, (off_t)off) == (ssize_t)n ? 0 : -1;
}

static int valid_cluster(const xw_t *x, uint32_t c) { return c >= 2 && c < x->num_clusters; }

static uint64_t cluster_off(const xw_t *x, uint32_t c) { return x->heap_off + ((uint64_t)(c - 2) << x->clu_bits); }

/* The cluster after c, EOC at a chain's end: fatent.c exfat_ent_get. Free, bad,
 * or a number that is no cluster: an error to the driver (-EIO), and here. */
static int next_cluster(xw_t *x, uint32_t c, uint32_t *next)
{
    if (!valid_cluster(x, c)) return fail(x, "a cluster number that is none");
    uint64_t byte = (uint64_t)c * 4;
    int64_t no = (int64_t)(byte / sizeof x->fat_buf);
    if (no != x->fat_buf_no) {
        x->fat_buf_no = -1;
        if (rd(x, x->fat_off + (uint64_t)no * sizeof x->fat_buf, x->fat_buf, sizeof x->fat_buf))
            return fail(x, "the FAT can't be read");
        x->fat_buf_no = no;
    }
    uint32_t v = le32(x->fat_buf + byte % sizeof x->fat_buf);
    if (v > 0xFFFFFFF7u) { *next = EOC; return 0; }
    if (v == 0) return fail(x, "a folder's chain runs into a free cluster");
    if (v == 0xFFFFFFF7u) return fail(x, "a folder's chain runs into a bad cluster");
    if (!valid_cluster(x, v)) return fail(x, "a folder's chain leaves the card");
    *next = v;
    return 0;
}

/* Whether the card has at least n clusters in use, by its allocation bitmap,
 * read only as far as it takes to count n (a 4 KB piece is nearly always
 * enough). The driver counts them all when it mounts (balloc.c
 * exfat_count_used_clusters) and refuses with -EIO any file or folder that
 * would need more than that (exfat_find "data size is invalid",
 * exfat_count_dir_entries). */
static int used_at_least(xw_t *x, uint64_t n)
{
    uint32_t total = x->num_clusters - 2;
    if (n > total) return 0;
    uint8_t b[DIR_PIECE];
    while (x->map_used < n && x->map_seen < total) {
        uint32_t left = total - x->map_seen;
        size_t bytes = left / 8 + (left % 8 != 0);
        if (bytes > sizeof b) bytes = sizeof b;
        if (rd(x, x->map_off + x->map_seen / 8, b, bytes)) {
            fail(x, "the allocation bitmap can't be read");
            return 0;
        }
        for (size_t i = 0; i < bytes; i++) {
            unsigned v = b[i];
            left = total - x->map_seen;
            if (left < 8) v &= (1u << left) - 1;      /* (the last byte's bits past the card's last cluster) */
            for (; v; v &= v - 1) x->map_used++;
            x->map_seen += left < 8 ? left : 8;
        }
    }
    return x->map_used >= n;
}

/* ---------- the upcase table ---------- */

/* A character as the driver compares it: nls.c exfat_toupper (a 0 in the table: as it is) */
static uint32_t upper(const xw_t *x, uint32_t u)
{
    const uint16_t *page = x->up[u >> 8];
    return page && page[u & 0xff] ? page[u & 0xff] : u;
}

/* The card's upcase table, as nls.c exfat_load_upcase_table reads it: whole
 * sectors from its first cluster on (no FAT followed), a 0xFFFF then a count
 * standing for that many characters that stay as they are, until character
 * 0xFFFF is passed; the checksum over the bytes read. A table that doesn't
 * load that way, the driver replaces with one of its own (which isn't kept
 * here): -1. */
static int load_upcase(xw_t *x, const uint8_t *e)
{
    uint32_t want = le32(e + 4), clu = le32(e + 20);
    uint64_t size = le64(e + 24);
    unsigned sec = 1u << x->sec_bits;
    if (!size || size > UPCASE_MAX) return fail(x, "an upcase table of no size the driver takes, or too large a one");
    uint32_t nsec = (uint32_t)((size - 1) >> x->sec_bits) + 1;
    if (!valid_cluster(x, clu) ||
        ((uint64_t)(clu - 2) << x->clu_bits) + ((uint64_t)nsec << x->sec_bits) > (uint64_t)(x->num_clusters - 2) << x->clu_bits)
        return fail(x, "an upcase table outside the card");
    uint8_t b[4096];
    uint32_t index = 0, sum = 0;
    int skip = 0;
    for (uint32_t s = 0; s < nsec && index <= 0xFFFF; s++) {
        if (rd(x, cluster_off(x, clu) + ((uint64_t)s << x->sec_bits), b, sec)) return fail(x, "the upcase table can't be read");
        unsigned i;
        for (i = 0; i < sec && index <= 0xFFFF; i += 2) {
            uint32_t u = le16(b + i);
            if (skip) { index += u; skip = 0; }
            else if (u == index) index++;
            else if (u == 0xFFFF) skip = 1;
            else {
                if (u) {
                    uint16_t **page = &x->up[index >> 8];
                    if (!*page && !(*page = calloc(256, sizeof **page))) return fail(x, "no memory");
                    (*page)[index & 0xff] = (uint16_t)u;
                }
                index++;
            }
        }
        for (unsigned k = 0; k < i; k++) sum = ((sum << 31) | (sum >> 1)) + b[k];
    }
    if (index < 0xFFFF || sum != want) return fail(x, "an upcase table the driver would not load");
    return 0;
}

/* ---------- entry sets ---------- */

/* UTF-16 unit k of the name of the set whose File entry is at e */
static uint32_t name_unit(const uint8_t *e, unsigned k) { return le16(e + 32 * (2 + k / 15) + 2 + 2 * (k % 15)); }

/* A set, for telling two of one name apart: NameHash and NameLength, and where it is */
typedef struct { uint32_t key, at; } xset_t;

static int set_cmp(const xw_t *x, const uint8_t *d, const xset_t *a, const xset_t *b)
{
    if (a->key != b->key) return a->key < b->key ? -1 : 1;
    const uint8_t *ea = d + 32 * (size_t)a->at, *eb = d + 32 * (size_t)b->at;
    for (unsigned k = 0, len = a->key >> 16; k < len; k++) {
        uint32_t ua = upper(x, name_unit(ea, k)), ub = upper(x, name_unit(eb, k));
        if (ua != ub) return ua < ub ? -1 : 1;
    }
    return 0;
}

static void set_sift(const xw_t *x, const uint8_t *d, xset_t *v, size_t i, size_t n)
{
    for (;;) {
        size_t c = 2 * i + 1;
        if (c >= n) return;
        if (c + 1 < n && set_cmp(x, d, &v[c], &v[c + 1]) < 0) c++;
        if (set_cmp(x, d, &v[i], &v[c]) >= 0) return;
        xset_t t = v[i];
        v[i] = v[c];
        v[c] = t;
        i = c;
    }
}

/* The folder's entries d (n of them, up to its end mark) gone through as the
 * driver's readdir() and lookup would: 0 if every File entry heads a set that
 * both show the same way (the long comment above), else the walk has failed. */
static int check_dir(xw_t *x, const uint8_t *d, size_t n)
{
    size_t heads = 0, ns = 0;
    for (size_t i = 0; i < n; i++) {
        heads += d[32 * i] == 0x85;
        if (x->o.stats && d[32 * i] < 0x80) x->o.stats->deleted++;
    }
    if (!heads) return 0;
    xset_t *sets = malloc(heads * sizeof *sets);
    if (!sets) return fail(x, "no memory");
    const char *why = NULL;
    for (size_t i = 0; i < n && !why;) {
        const uint8_t *e = d + 32 * i, *s = e + 32;
        if (e[0] != 0x85) { i++; continue; }
        unsigned count = e[1];
        if (i + 1 + count > n) { why = "an entry set that runs past its folder's end"; break; }
        unsigned len = count ? s[3] : 0;
        if (count < 2 || s[0] != 0xC0 || !len || count != 1 + (len + 14) / 15) {
            why = "an entry set that isn't a Stream entry and its name's entries";
            break;
        }
        for (unsigned k = 2; k <= count && !why; k++)
            if (e[32 * k] != 0xC1) why = "an entry set that isn't a Stream entry and its name's entries";
        if (why) break;
        uint32_t hash = 0;
        for (unsigned k = 0; k < len && !why; k++) {
            uint32_t u = name_unit(e, k);
            if (!u) why = "a name shorter than its length";
            else if (u == '/') why = "a name with a '/' in it";
            else if (u >= 0xD800 && u < 0xDC00) {
                uint32_t lo = k + 1 < len ? name_unit(e, k + 1) : 0;
                if (lo < 0xDC00 || lo > 0xDFFF) why = "a name with half a surrogate pair";
            }
            else if (u >= 0xDC00 && u < 0xE000 && (!k || name_unit(e, k - 1) < 0xD800 || name_unit(e, k - 1) > 0xDBFF))
                why = "a name with half a surrogate pair";
            /* nls.c exfat_utf8_to_utf16: misc.c exfat_calc_chksum16 over the upcased name, low byte first */
            uint32_t up = upper(x, u);
            hash = (((hash << 15) | (hash >> 1)) + (up & 0xff)) & 0xffff;
            hash = (((hash << 15) | (hash >> 1)) + (up >> 8)) & 0xffff;
        }
        if (why) break;
        if (len % 15 && name_unit(e, len)) { why = "a name longer than its length"; break; }
        if (!x->o.keep_last_dots && name_unit(e, len - 1) == '.') { why = "a name ending in '.' (not mounted keep_last_dots)"; break; }
        if (hash != le16(s + 4)) { why = "a name hash that isn't its name's: stat() would not find the file"; break; }
        uint64_t valid = le64(s + 8), size = le64(s + 24);
        uint32_t start = le32(s + 20);
        if (size > (uint64_t)INT64_MAX || valid > size) { why = "a size the driver would not take"; break; }
        if (size) {
            uint64_t need = ((size - 1) >> x->clu_bits) + 1;
            if (!valid_cluster(x, start)) { why = "a size and no first cluster"; break; }
            if (!used_at_least(x, need)) { why = "a size of more clusters than the card has in use"; break; }
            if (le16(e + 4) & 0x10) {                  /* a folder */
                if (size & ((1u << x->clu_bits) - 1)) { why = "a folder's size that isn't whole clusters"; break; }
                if (s[1] != 1 && s[1] != 3) { why = "a folder's allocation flags that are neither kind"; break; }
                if (s[1] == 3 && start + need > x->num_clusters) { why = "a folder that runs past the card's end"; break; }
            }
        }
        sets[ns].key = hash | (uint32_t)len << 16;
        sets[ns++].at = (uint32_t)i;
        i += 1 + count;
    }
    if (x->failed) why = NULL;                         /* (said already: a read that failed) */
    else if (!why && ns > 1) {
        /* two sets of one name: a lookup finds the first from wherever the
         * last one ended (exfat_find_dir_entry's hint), so stat() of either
         * name may show either file. Sorted by hash, length and upcased name;
         * the same then lie side by side. */
        for (size_t i = ns / 2; i-- > 0;) set_sift(x, d, sets, i, ns);
        for (size_t m = ns - 1; m > 0; m--) {
            xset_t t = sets[0];
            sets[0] = sets[m];
            sets[m] = t;
            set_sift(x, d, sets, 0, m);
        }
        for (size_t i = 1; i < ns && !why; i++)
            if (!set_cmp(x, d, &sets[i - 1], &sets[i])) why = "two entries of the same name in a folder";
    }
    free(sets);
    if (why) return fail(x, why);
    return x->failed ? -1 : 0;
}

/* The name of the set at e (checked), as readdir() gives it */
static size_t set_name(const uint8_t *e, char *out)
{
    size_t w = 0;
    for (unsigned k = 0, len = e[32 + 3]; k < len; k++) {
        uint32_t u = name_unit(e, k);
        if (u >= 0xD800 && u < 0xDC00) u = 0x10000 + ((u - 0xD800) << 10) + (name_unit(e, ++k) - 0xDC00);
        w += utf8_encode(u, out + w);
    }
    out[w] = '\0';
    return w;
}

/* kernel/time/time.c mktime64(), its own arithmetic: a month of 0 or 13 to
 * 15, a day of 0, an hour past 23 all come out as the driver has them */
static int64_t mktime64(unsigned year0, unsigned mon0, unsigned day, unsigned hour, unsigned min, unsigned sec)
{
    unsigned mon = mon0, year = year0;
    if (0 >= (int)(mon -= 2)) {
        mon += 12;
        year -= 1;
    }
    return ((((int64_t)(year / 4 - year / 100 + year / 400 + 367 * mon / 12 + day) + year * 365 - 719499) * 24 + hour) * 60 +
            min) * 60 + sec;
}

/* LastModified of the File entry at e: misc.c exfat_get_entry_time */
static int64_t set_mtime(const xw_t *x, const uint8_t *e)
{
    uint32_t t = le16(e + 12), d = le16(e + 14);
    unsigned cs = e[21], tz = e[23];
    int64_t s = mktime64(1980 + (d >> 9), (d >> 5) & 0x0f, d & 0x1f, t >> 11, (t >> 5) & 0x3f, (t & 0x1f) << 1);
    s += cs / 100;
    if (tz & 0x80) {
        tz &= 0x7f;
        if (tz <= 0x3f) s -= (int64_t)tz * 15 * 60;
        else s += (int64_t)(0x80 - tz) * 15 * 60;
    }
    else s -= (int64_t)x->o.time_offset * 60;
    return s;
}

/* ---------- folders ---------- */

/* A folder on the card: where it starts, and how its clusters are found */
typedef struct {
    uint32_t start;
    uint32_t nclu;                /* NoFatChain: this many clusters in a row; chained: not used */
    int chained;
    int empty;                    /* DataLength 0: nothing in it, and no cluster */
} xdir_t;

/* The folder that the checked set at e names */
static xdir_t set_dir(const xw_t *x, const uint8_t *e)
{
    const uint8_t *s = e + 32;
    uint64_t size = le64(s + 24);
    xdir_t r = {le32(s + 20), (uint32_t)(size >> x->clu_bits), s[1] != 3, size == 0};
    return r;
}

/* A folder's entries up to its end mark (an entry of type 0x00) or its last
 * cluster, read into memory, a piece at a time as fatwalk does: an album's
 * dozen files are a kilobyte or two of a cluster that may be 128 KB or more.
 * 0 and *d (the caller frees; NULL when *n is 0), or the walk has failed: a
 * read that didn't work, a chain that loops or leaves the card, no memory, a
 * folder larger than DIR_MAX. */
static int read_dir(xw_t *x, xdir_t dir, uint8_t **d, size_t *n)
{
    uint8_t *buf = NULL;
    size_t len = 0, cap = 0;
    uint32_t c = dir.start, mark = dir.start, steps = 0, lap = 1, visited = 0, csize = 1u << x->clu_bits;
    int ended = dir.empty, split = 0;
    *d = NULL;
    *n = 0;
    while (!ended) {
        if (!valid_cluster(x, c)) { fail(x, "a folder's cluster that is none"); goto bad; }
        visited++;
        /* dir.c exfat_count_dir_entries, run when the folder is looked up
         * (and on the root at mount): more clusters followed than the card
         * has in use is -EIO there. (It counts the steps, one fewer. Not
         * asked while the root is read for where the bitmap is: the walk
         * reads the root again.) */
        if (dir.chained && x->map_off && !used_at_least(x, visited)) {
            fail(x, "a folder of more clusters than the card has in use");
            goto bad;
        }
        for (uint32_t got = 0; got < csize && !ended;) {
            uint32_t piece = csize - got < DIR_PIECE ? csize - got : DIR_PIECE;
            if (len + piece > cap) {
                /* (doubled while small, then 64 KB at a time: a folder of thousands
                 * of files holds little more than its entries) */
                size_t nc = !cap ? DIR_PIECE : cap < 65536 ? cap * 2 : cap + 65536;
                if (nc > DIR_MAX + DIR_PIECE) nc = DIR_MAX + DIR_PIECE;
                uint8_t *nb = realloc(buf, nc);
                if (!nb) { fail(x, "no memory"); goto bad; }
                buf = nb;
                cap = nc;
            }
            if (rd(x, cluster_off(x, c) + got, buf + len, piece)) { fail(x, "a folder can't be read"); goto bad; }
            for (uint32_t o = 0; o < piece; o += 32)
                if (buf[len + o] == 0x00) { ended = 1; piece = o; break; }
            len += piece;
            got += piece;
            if (len > DIR_MAX) { fail(x, "a folder of more than 65,536 entries"); goto bad; }
        }
        if (ended) break;
        if (!dir.chained) {
            if (visited >= dir.nclu) {
                /* Full to its last entry, no end mark. A lookup in such a
                 * folder starts where the last one ended and from there goes
                 * through as many clusters as the folder has (dir.c
                 * exfat_find_dir_entry: the hint's cluster with the whole
                 * chain's size), so past the folder's end, into whatever lies
                 * after it on the card, and may find a name there: what
                 * stat() shows then depends on what was looked up before. */
                if (dir.nclu > 1) { fail(x, "a folder of clusters in a row that is full to its last entry"); goto bad; }
                break;
            }
            c++;
        } else {
            uint32_t next;
            if (next_cluster(x, c, &next)) goto bad;
            if (next == EOC) break;
            if (next != c + 1) split = 1;
            c = next;
            /* (a chain that comes round again: a cluster passed is kept, to be
             * met again, and moved on by doubling steps, as fatwalk) */
            if (c == mark) { fail(x, "a folder's chain of clusters loops"); goto bad; }
            if (++steps == lap) { mark = c; steps = 0; lap *= 2; }
        }
    }
    if (x->o.stats) {
        exfatwalk_stats_t *st = x->o.stats;
        st->dirs++;
        if (dir.chained && dir.start != x->root) { st->chained_dirs++; st->split_dirs += split; }
        if (visited > st->max_clusters) st->max_clusters = visited;
        if (len > st->peak_dir) st->peak_dir = len;
    }
    if (!len) { free(buf); buf = NULL; }
    *d = buf;
    *n = len / 32;
    return 0;
bad:
    free(buf);
    return -1;
}

/* A folder's subfolders, gone into once its own files are given, in name
 * order, and with the folder's entries let go first: fatwalk.c says why. */
typedef struct { char *name; xdir_t dir; } subdir_t;

static int cmp_subdir(const void *a, const void *b)
{
    return strcmp(((const subdir_t *)a)->name, ((const subdir_t *)b)->name);
}

/* The folder `dir`, whose path is the first plen bytes of x->path */
static void walk_dir(xw_t *x, xdir_t dir, size_t plen, int depth)
{
    if (depth > DEPTH_MAX || x->stop) return;
    uint8_t *d;
    size_t n;
    if (read_dir(x, dir, &d, &n)) return;
    if (check_dir(x, d, n)) { free(d); return; }
    subdir_t *sub = NULL;
    size_t nsub = 0, capsub = 0;
    for (size_t i = 0; i < n && !x->stop;) {
        const uint8_t *e = d + 32 * i;
        if (e[0] != 0x85) { i++; continue; }
        i += 1 + e[1];
        char name[NAME_CAP];
        size_t nl = set_name(e, name);
        if (name[0] == '.') continue;                  /* hidden by its name: as walk() */
        if (plen + 1 + nl >= PATH_CAP) continue;       /* (stat() says ENAMETOOLONG: not there for walk() either) */
        if (le16(e + 4) & 0x10) {
            if (nsub == capsub) {
                size_t nc = capsub ? capsub * 2 : 32;
                subdir_t *ns = realloc(sub, nc * sizeof *ns);
                if (!ns) { fail(x, "no memory"); break; }
                sub = ns;
                capsub = nc;
            }
            if (!(sub[nsub].name = strdup(name))) { fail(x, "no memory"); break; }
            sub[nsub++].dir = set_dir(x, e);
        } else {
            x->path[plen] = '/';
            memcpy(x->path + plen + 1, name, nl + 1);
            if (x->cb(x->path, set_mtime(x, e), (int64_t)le64(e + 32 + 24), x->ctx)) x->stop = 1;
        }
    }
    free(d);
    if (nsub > 1) qsort(sub, nsub, sizeof *sub, cmp_subdir);
    for (size_t i = 0; i < nsub; i++) {
        if (!x->stop) {
            size_t nl = strlen(sub[i].name);
            x->path[plen] = '/';
            memcpy(x->path + plen + 1, sub[i].name, nl + 1);
            walk_dir(x, sub[i].dir, plen + 1 + nl, depth + 1);
        }
        free(sub[i].name);
    }
    free(sub);
    x->path[plen] = '\0';
}

/* The folder `name` in `*dir`, put in its place: 0, or -1 (none of that very
 * name, as fatwalk's find(); or the walk has failed) */
static int find(xw_t *x, xdir_t *dir, const char *name)
{
    uint8_t *d;
    size_t n;
    int found = -1;
    if (read_dir(x, *dir, &d, &n)) return -1;
    if (check_dir(x, d, n)) { free(d); return -1; }
    for (size_t i = 0; i < n && found;) {
        const uint8_t *e = d + 32 * i;
        if (e[0] != 0x85) { i++; continue; }
        i += 1 + e[1];
        char nm[NAME_CAP];
        set_name(e, nm);
        if ((le16(e + 4) & 0x10) && !strcmp(nm, name)) {
            *dir = set_dir(x, e);
            found = 0;
        }
    }
    free(d);
    return found;
}

/* The boot region as the driver wants it before it mounts (super.c
 * exfat_read_boot_sector, exfat_verify_boot_region): a card it would refuse
 * is none to read here. */
static int read_boot(xw_t *x)
{
    uint8_t bs[512];
    if (rd(x, 0, bs, sizeof bs)) return fail(x, "the boot sector can't be read");
    if (bs[510] != 0x55 || bs[511] != 0xaa || memcmp(bs + 3, "EXFAT   ", 8)) return fail(x, "not an exFAT boot sector");
    for (int i = 11; i < 64; i++)
        if (bs[i]) return fail(x, "not an exFAT boot sector");
    unsigned nfats = bs[110];
    x->sec_bits = bs[108];
    if (nfats != 1 && nfats != 2) return fail(x, "a boot sector with no FAT, or more than two");
    if (x->sec_bits < 9 || x->sec_bits > 12) return fail(x, "a boot sector with a sector size that is none");
    if (bs[109] > 25 - x->sec_bits) return fail(x, "a boot sector with a cluster size that is none");
    x->clu_bits = x->sec_bits + bs[109];
    uint32_t fat_sec = le32(bs + 80), fat_len = le32(bs + 84), heap_sec = le32(bs + 88), count = le32(bs + 92);
    if (count > 0xFFFFFFF5u) return fail(x, "a boot sector with more clusters than there can be");
    x->num_clusters = count + 2;
    x->root = le32(bs + 96);
    if (((uint64_t)fat_len << x->sec_bits) < (uint64_t)x->num_clusters * 4) return fail(x, "a boot sector with too short a FAT");
    if (heap_sec < (uint64_t)fat_sec + (uint64_t)fat_len * nfats) return fail(x, "a boot sector with its clusters inside the FAT");
    x->fat_off = (uint64_t)fat_sec << x->sec_bits;       /* (the first FAT, whichever the flags call active: as the driver) */
    x->heap_off = (uint64_t)heap_sec << x->sec_bits;
    /* the checksum of the boot region's first eleven sectors, the twelfth full of it */
    uint8_t b[4096];
    unsigned sec = 1u << x->sec_bits;
    uint32_t sum = 0;
    for (unsigned sn = 0; sn < 11; sn++) {
        if (rd(x, (uint64_t)sn << x->sec_bits, b, sec)) return fail(x, "the boot region can't be read");
        for (unsigned i = 0; i < sec; i++) {
            if (!sn && (i == 106 || i == 107 || i == 112)) continue;      /* VolumeFlags, PercentInUse */
            sum = ((sum << 31) | (sum >> 1)) + b[i];
        }
    }
    if (rd(x, (uint64_t)11 << x->sec_bits, b, sec)) return fail(x, "the boot region can't be read");
    for (unsigned i = 0; i < sec; i += 4)
        if (le32(b + i) != sum) return fail(x, "a boot region with a wrong checksum");
    return 0;
}

/* The root's two entries the driver looks for when it mounts: the upcase
 * table (nls.c exfat_create_upcase_table) and the first allocation bitmap
 * (balloc.c exfat_load_bitmap, exfat_allocate_bitmap). */
static int read_tables(xw_t *x)
{
    xdir_t root = {x->root, 0, 1, 0};
    uint8_t *d;
    size_t n;
    const uint8_t *upcase = NULL, *bitmap = NULL;
    /* The root's chain of clusters is followed to its end when the card is
     * mounted, further than its entries go (super.c __exfat_fill_super,
     * fatent.c exfat_count_num_clusters: "failed to count the number of
     * clusters in root", "The cluster chain has a loop"): with one that isn't
     * sound there is no mount. */
    if (!valid_cluster(x, x->root)) return fail(x, "a boot sector whose root folder is at no cluster");
    for (uint32_t c = x->root, mark = c, steps = 0, lap = 1;;) {
        if (next_cluster(x, c, &c)) return -1;
        if (c == EOC) break;
        if (c == mark) return fail(x, "the root folder's chain of clusters loops");
        if (++steps == lap) { mark = c; steps = 0; lap *= 2; }
    }
    if (read_dir(x, root, &d, &n)) return -1;
    if (x->o.stats) x->o.stats->dirs = 0;              /* (read again by the walk itself: counted there) */
    for (size_t i = 0; i < n; i++) {
        const uint8_t *e = d + 32 * i;
        if (e[0] == 0x82 && !upcase) upcase = e;
        if (e[0] == 0x81 && e[1] == 0 && !bitmap) bitmap = e;
    }
    int rc = 0;
    if (!upcase) rc = fail(x, "no upcase table");
    else if (!bitmap) rc = fail(x, "no allocation bitmap");
    else {
        uint32_t clu = le32(bitmap + 20), total = x->num_clusters - 2;
        uint64_t size = le64(bitmap + 24), need = total ? ((uint64_t)total - 1) / 8 + 1 : 0;
        if (!total || size < need || !valid_cluster(x, clu) ||
            ((uint64_t)(clu - 2) << x->clu_bits) + need > (uint64_t)total << x->clu_bits)
            rc = fail(x, "an allocation bitmap the driver would not load");
        else {
            x->map_off = cluster_off(x, clu);
            rc = load_upcase(x, upcase);
        }
    }
    free(d);
    return rc;
}

int exfatwalk_opts(const char *dev, const char *mount, const char *rel, const exfatwalk_opts_t *o,
                   fatwalk_cb cb, void *ctx)
{
    xw_t *x = calloc(1, sizeof *x);
    if (!x) return -1;
    if (o) x->o = *o;
    if (x->o.stats) memset(x->o.stats, 0, sizeof *x->o.stats);
    x->fat_buf_no = -1;
    x->cb = cb;
    x->ctx = ctx;
    x->fd = open(dev, O_RDONLY | O_CLOEXEC);
    if (x->fd < 0) { free(x); return -1; }
#ifdef POSIX_FADV_RANDOM
    posix_fadvise(x->fd, 0, 0, POSIX_FADV_RANDOM);   /* (folders lie all over the card: nothing read ahead) */
#endif
    if (read_boot(x) || read_tables(x)) goto out;
    size_t plen = strlen(mount);
    if (plen >= PATH_CAP) { fail(x, "a mount point too long"); goto out; }
    memcpy(x->path, mount, plen + 1);
    xdir_t dir = {x->root, 0, 1, 0};
    if (rel && *rel) {                          /* down to the start folder */
        char tmp[1024];
        if (strlen(rel) >= sizeof tmp) { fail(x, "a start folder too long"); goto out; }
        strcpy(tmp, rel);
        for (char *save = NULL, *part = strtok_r(tmp, "/", &save); part; part = strtok_r(NULL, "/", &save)) {
            size_t l = strlen(part);
            if (find(x, &dir, part)) { fail(x, "the start folder isn't there"); goto out; }
            if (plen + 1 + l >= PATH_CAP) { fail(x, "a start folder too long"); goto out; }
            x->path[plen] = '/';
            memcpy(x->path + plen + 1, part, l + 1);
            plen += 1 + l;
        }
    }
    walk_dir(x, dir, plen, 0);
out:;
    int rc = x->failed ? -1 : 0;
    for (int i = 0; i < 256; i++) free(x->up[i]);
    close(x->fd);
    free(x);
    return rc;
}

/* The options `mount` is mounted with, of those that change what the kernel
 * shows (super.c exfat_show_options): 0, or -1 for ones this walk has no way
 * to follow. Not in /proc/mounts as exfat (a card image, another system): the
 * driver's defaults, which are what `o` is left at. */
int exfatwalk_mount_opts_from(const char *mounts, const char *mount, exfatwalk_opts_t *o)
{
    FILE *f = fopen(mounts, "re");
    if (!f) return 0;
    char line[2048], mnt[512], type[32], opts[1024];
    int rc = 0;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "%*s %511s %31s %1023s", mnt, type, opts) != 3) continue;
        if (strcmp(mnt, mount) || strcmp(type, "exfat")) continue;
        int utf8 = 0;                                  /* (the last mount there is the one in sight) */
        rc = 0;
        o->time_offset = 0;
        o->keep_last_dots = 0;
        for (char *save = NULL, *p = strtok_r(opts, ",", &save); p; p = strtok_r(NULL, ",", &save)) {
            if (!strcmp(p, "iocharset=utf8")) utf8 = 1;
            else if (!strcmp(p, "keep_last_dots")) o->keep_last_dots = 1;
            else if (!strncmp(p, "time_offset=", 12)) o->time_offset = atoi(p + 12);
            else if (!strcmp(p, "sys_tz")) rc = -1;    /* the kernel's own time zone: not known here */
        }
        if (!utf8) rc = -1;                            /* names through another character set: not done here */
    }
    fclose(f);
    return rc;
}

int exfatwalk_mount_opts(const char *mount, exfatwalk_opts_t *o)
{
    return exfatwalk_mount_opts_from("/proc/mounts", mount, o);
}

int exfatwalk(const char *dev, const char *mount, const char *rel, fatwalk_cb cb, void *ctx)
{
    exfatwalk_opts_t o = {0};
    if (exfatwalk_mount_opts(mount, &o)) return -1;
    return exfatwalk_opts(dev, mount, rel, &o, cb, ctx);
}

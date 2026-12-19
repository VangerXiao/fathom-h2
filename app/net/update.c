/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Updates over Wi-Fi: versions, GitHub's answer, staging, installing (update.h). */
#include "net/update.h"
#include "core/thread.h"
#include "core/fsafe.h"
#include "core/lang.h"   /* N_(): the texts the UI translates */
#include "core/path.h"
#include "core/utf8.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <zlib.h>           /* crc32 */

#include "net/json.h"
#include "net/neturl.h"
#include "net/sha256.h"
#include "net/unzip.h"

/* ---------- versions ---------- */

int update_parse_version(const char *s, int v[3])
{
    if (!s) return -1;
    if (*s == 'v' || *s == 'V') s++;
    for (int i = 0; i < 3; i++) {
        if (!isdigit((unsigned char)*s)) return -1;
        long n = 0;
        while (isdigit((unsigned char)*s)) {
            n = n * 10 + (*s++ - '0');
            if (n > 99999) return -1;
        }
        v[i] = (int)n;
        if (i < 2 && *s++ != '.') return -1;
    }
    if (!*s || *s == '+') return 0;                 /* (build metadata changes nothing) */
    if (*s != '-') return -1;
    if (!strcmp(s, "-dirty")) return 0;
    /* git describe past the tag: -N-gHASH, perhaps -dirty after it */
    const char *p = s + 1;
    if (isdigit((unsigned char)*p)) {
        while (isdigit((unsigned char)*p)) p++;
        if (p[0] == '-' && p[1] == 'g' && isxdigit((unsigned char)p[2])) {
            p += 2;
            while (isxdigit((unsigned char)*p)) p++;
            if (!*p || !strcmp(p, "-dirty")) return 0;
        }
    }
    return 1;                                       /* -rc1, -beta...: a pre-release */
}

int update_is_newer(const char *latest, const char *running)
{
    int l[3], r[3];
    if (update_parse_version(latest, l) != 0) return 0;      /* never offer a pre-release */
    int pr = update_parse_version(running, r);
    if (pr < 0) return 1;
    int cmp = 0;
    for (int i = 0; i < 3 && !cmp; i++) cmp = (l[i] > r[i]) - (l[i] < r[i]);
    /* 0.8.0 is newer than 0.8.0-rc1 (running a pre-release) */
    return cmp > 0 || (cmp == 0 && pr == 1);
}

int update_auto_due(int64_t now, int64_t last_ok, int64_t last_try)
{
    if (now < last_ok || now < last_try) return 1;           /* the clock went back */
    return now - last_ok >= UPDATE_AUTO_EVERY && now - last_try >= UPDATE_AUTO_RETRY;
}

/* ---------- a release's notes ---------- */

/* A point's words without Markdown's marks, into out (cap > 0): its length */
static size_t notes_point(const char *s, size_t n, char *out, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < cap; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '*' || c == '`') continue;                    /* **bold**, `code` */
        if (c == '[') {                                        /* [words](address): the words */
            const char *e = memchr(s + i, ']', n - i);
            if (e && e + 1 < s + n && e[1] == '(' && memchr(e, ')', (size_t)(s + n - e))) continue;
        }
        if (c == ']' && i + 1 < n && s[i + 1] == '(') {
            const char *e = memchr(s + i, ')', n - i);
            if (e) { i = (size_t)(e - s); continue; }
        }
        if (c < 0x20 || c == 0x7F) continue;
        out[o++] = (char)c;
    }
    while (o && out[o - 1] == ' ') o--;
    o = utf8_whole(out, o);
    out[o] = '\0';
    return o;
}

void update_notes_summary(const char *notes, char *out, size_t cap)
{
    size_t o = 0;
    int points = 0;
    if (cap) out[0] = '\0';
    if (!notes || cap < 2) return;
    for (const char *p = notes; *p && points < UPDATE_NOTES_POINTS;) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        const char *line = p;
        p += n + (e != NULL);
        if (n && line[n - 1] == '\r') n--;                     /* (GitHub's notes end their lines \r\n) */
        if (n >= 3 && !strncmp(line, "## ", 3)) break;         /* the first heading: the summary is over */
        size_t in = strspn(line, " ");
        if (in > n) in = n;
        if (n - in < 2 || line[in] != '-' || line[in + 1] != ' ') continue;
        char point[UPDATE_NOTES_POINT + 1];
        size_t len = notes_point(line + in + 2, n - in - 2, point, sizeof point);
        if (!len) continue;
        size_t need = (o ? 1 : 0) + (in ? 2 : 0) + len;
        if (o + need + 1 > cap) break;                         /* (whole points only) */
        if (o) out[o++] = '\n';
        if (in) { out[o++] = ' '; out[o++] = ' '; }
        memcpy(out + o, point, len);
        o += len;
        out[o] = '\0';
        points++;
    }
}

/* ---------- GitHub's answer ---------- */

int update_parse_release(const char *json, size_t len, update_release_t *r)
{
    memset(r, 0, sizeof *r);
    json_t root = json_root(json, len), assets, a;
    if (json_type(root) != JSON_OBJECT) return -1;
    if (json_get_string(root, "tag_name", r->tag, sizeof r->tag) <= 0) return -1;
    if (json_get_bool(root, "draft", 0)) return -1;
    if (json_get_bool(root, "prerelease", 0)) return -1;
    int ver[3];
    if (update_parse_version(r->tag, ver) != 0 || !net_name_ok(r->tag)) return -1;   /* ("v1.0.0+" and anything: kept in the settings) */
    {   /* what's new in it: the summary at the notes' start (their first 4 KB hold it) */
        char body[4096] = "";
        json_get_string(root, "body", body, sizeof body);
        update_notes_summary(body, r->notes, sizeof r->notes);
    }
    if (!json_member(root, "assets", &assets) || json_type(assets) != JSON_ARRAY) return -1;
    /* Each release carries the zip twice, byte for byte: fathom-h2-VERSION.zip
     * for people, OTA_fathom-h2-VERSION for this updater, so GitHub's download
     * counts tell the two apart. (0.12.0 and older know only the zip.) */
    const char *num = r->tag[0] == 'v' || r->tag[0] == 'V' ? r->tag + 1 : r->tag;
    char want[128], ota[128];
    snprintf(want, sizeof want, "fathom-h2-%s.zip", num);
    snprintf(ota, sizeof ota, "OTA_fathom-h2-%s", num);
    int best = 0;                                   /* 3: OTA_; 2: the exact zip; 1: some fathom-h2-*.zip */
    size_t at = 0;
    while (json_next(assets, &at, &a)) {
        char name[128], url[512], state[32] = "", digest[80] = "";
        if (json_get_string(a, "name", name, sizeof name) <= 0) continue;
        if (!net_name_ok(name)) continue;                             /* (it names a file in the stage) */
        int score = !strcmp(name, ota) ? 3 : !strcmp(name, want) ? 2 : !strncmp(name, "fathom-h2-", 10) && path_ends(name, ".zip") ? 1 : 0;
        if (score <= best) continue;
        json_get_string(a, "state", state, sizeof state);
        if (state[0] && strcmp(state, "uploaded")) continue;          /* still uploading */
        if (json_get_string(a, "browser_download_url", url, sizeof url) <= 0) continue;
        long long size = json_get_int(a, "size", -1);
        if (size <= 0) continue;
        json_get_string(a, "digest", digest, sizeof digest);
        int has_digest = !strncmp(digest, "sha256:", 7) && strlen(digest) == 7 + 64;
        /* Over HTTPS. Plain http only for a release served from a computer
         * for testing (update.api set to it): with a digest, and from a host
         * on the home network or the USB link (10.42.0.2), never one out on
         * the internet, where the digest, sent over the same plain http,
         * would prove nothing to anyone on the path. */
        if (!net_url_ok(url, sizeof r->url, 0)) continue;
        int test_server = has_digest && !strncmp(url, "http://", 7) && !net_host_public(url, 1);
        if (strncmp(url, "https://", 8) && !test_server) continue;
        best = score;
        snprintf(r->asset, sizeof r->asset, "%s", name);
        snprintf(r->url, sizeof r->url, "%s", url);
        r->size = size;
        r->sha256[0] = '\0';
        if (has_digest) {
            for (int i = 0; i < 64; i++) r->sha256[i] = (char)tolower((unsigned char)digest[7 + i]);
            r->sha256[64] = '\0';
        }
    }
    return best ? 0 : -1;
}

const char *update_error_text(int err)
{
    switch (err) {
    case UPDATE_OK: return "";
    case UPDATE_ERR_NET: return N_("Couldn't reach GitHub");
    case UPDATE_ERR_ANSWER: return N_("No update file in the latest release");
    case UPDATE_ERR_SPACE: return N_("Not enough space on the card");
    case UPDATE_ERR_DOWNLOAD: return N_("The download failed");
    case UPDATE_ERR_DAMAGED: return N_("The download is damaged");
    case UPDATE_ERR_ZIP: return N_("Couldn't unpack the update");
    case UPDATE_ERR_WRITE: return N_("Couldn't write to the card");
    case UPDATE_ERR_INSTALL: return N_("Couldn't install the update");
    case UPDATE_ERR_CANCELLED: return N_("Update cancelled");
    case UPDATE_ERR_TOO_LONG: return N_("GitHub's answer was too long to read");
    case UPDATE_ERR_UNINSTALL: return N_("An uninstall is waiting: finish or cancel it in Uninstall Fathom");
    default: return N_("Couldn't update");
    }
}

int update_check_error(long n)
{
    if (n > 0) return UPDATE_OK;
    if (n == 0) return UPDATE_ERR_ANSWER;
    if (n == -2) return UPDATE_ERR_TOO_LONG;
    return UPDATE_ERR_NET;
}

/* ---------- files ---------- */

int update_file_sha256(const char *path, char hex[65], http_progress_fn progress, void *ctx,
                       const volatile int *abort)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    uint64_t total = fstat(fd, &st) == 0 ? (uint64_t)st.st_size : 0, done = 0;
    unsigned char *b = malloc(32768);
    if (!b) { close(fd); return -1; }
    sha256_t s;
    sha256_init(&s);
    ssize_t k;
    int ok = 1;
    while ((k = read(fd, b, 32768)) > 0) {
        if (flag_get(abort)) { ok = 0; break; }
        sha256_update(&s, b, (size_t)k);
        done += (uint64_t)k;
        if ((done & 0xFFFFF) < 32768) {             /* each MB */
            file_drop_cache(fd, 0, 0);
            if (progress) progress(done, total, ctx);
        }
    }
    if (k < 0) ok = 0;
    file_drop_cache(fd, 0, 0);
    close(fd);
    free(b);
    if (!ok) return -1;
    uint8_t d[32];
    sha256_final(&s, d);
    sha256_hex(d, hex);
    if (progress) progress(done, total, ctx);
    return 0;
}

int64_t update_free_space(const char *path, long *cluster)
{
    struct statvfs st;
    if (statvfs(path, &st)) return -1;
    if (cluster) *cluster = st.f_bsize ? (long)st.f_bsize : 32768;
    return (int64_t)st.f_bavail * (int64_t)st.f_frsize;
}

/* The names in a folder (not . and ..), malloc'd: their count, -1. Read whole
 * first, so renaming and removing never happens under readdir. */
static int list_dir(const char *path, char ***out)
{
    *out = NULL;
    DIR *d = opendir(path);
    if (!d) return -1;
    int n = 0, cap = 0;
    char **names = NULL;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (n == cap) {
            char **g = realloc(names, sizeof *names * (size_t)(cap = cap ? cap * 2 : 16));
            if (!g) break;
            names = g;
        }
        if (!(names[n] = strdup(de->d_name))) break;
        n++;
    }
    closedir(d);
    *out = names;
    return n;
}

static void free_names(char **names, int n)
{
    for (int i = 0; i < n; i++) free(names[i]);
    free(names);
}

int update_remove_tree(const char *dir)
{
    struct stat st;
    if (lstat(dir, &st)) return errno == ENOENT ? 0 : -1;
    if (!S_ISDIR(st.st_mode)) return unlink(dir);
    char **names;
    int n = list_dir(dir, &names), bad = n < 0;
    for (int i = 0; i < n; i++) {
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        if (update_remove_tree(p)) bad = 1;
    }
    free_names(names, n > 0 ? n : 0);
    return rmdir(dir) || bad ? -1 : 0;
}

/* mkdir -p of path's folders (the last component too if it ends in '/'). */
static int make_dirs(const char *path)
{
    char p[1024];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = '\0';
        if (mkdir(p, 0755) && errno != EEXIST) return -1;
        *s = '/';
    }
    return 0;
}

static int write_marker(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    size_t n = strlen(text);
    int ok = write(fd, text, n) == (ssize_t)n && fsync(fd) == 0;
    return close(fd) || !ok ? -1 : 0;
}

/* h2boot's own count of an update's starts that Linux never saw, on an exFAT
 * card (fathom/boot-count: bootloader/fathom/bootcount.c makes one more of
 * it where it lies, usr/lib/fathom/cardboot.sh makes the file and puts 0
 * back at every start that gets as far as the card): 0 for the kernel being
 * installed, whatever is there. One left at 2 (a card that couldn't be
 * written when it should have gone back to 0) would send this update's first
 * start to uImage.prev, and have it undone before it ran once.
 * Only a file that is there: a FAT32 card has none, and making one is
 * cardboot.sh's. It is made right here as well, all 512 bytes of it, which
 * is all h2boot takes: cardboot.sh reads only its first line (a shell reads
 * a byte at a time). Written over where it is when it has its 512 bytes,
 * anew when it hasn't. */
static void count_zero(const char *path)
{
    char want[513], have[513];
    snprintf(want, sizeof want, "fathom-boot-count 1 tries 0\n%483s\n", "");
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t n = read(fd, have, sizeof have);
    if (n != 512 || memcmp(have, want, 512)) {
        if (n != 512 && ftruncate(fd, 0) != 0)
            n = -1;                                 /* (can't: left as it is) */
        if (n >= 0 && pwrite(fd, want, 512, 0) == 512)
            fsync(fd);
    }
    close(fd);
}

/* ---------- the zip's layout ---------- */

/* A name that's safe to write on the card: relative, no . or .. parts, nothing
 * FAT refuses. */
static int safe_name(const char *s)
{
    if (!*s || *s == '/') return 0;
    for (const char *c = s; *c; c++)
        if ((unsigned char)*c < 0x20 || strchr("\\:*?\"<>|", *c)) return 0;
    for (const char *c = s; *c;) {
        const char *e = strchr(c, '/');
        size_t n = e ? (size_t)(e - c) : strlen(c);
        if ((n == 0 && e && e[1]) || (n == 1 && c[0] == '.') || (n == 2 && c[0] == '.' && c[1] == '.')) return 0;
        if (!e) break;
        c = e + 1;
    }
    return 1;
}

/* The zip's top folder ("fathom-h2-0.8.0/", every entry inside it) into top. */
static int zip_top(zip_t *z, char *top, size_t cap)
{
    zip_entry_t e;
    int r;
    top[0] = '\0';
    zip_rewind(z);
    while ((r = zip_next(z, &e)) == 1) {
        if (!safe_name(e.name)) return -1;
        const char *slash = strchr(e.name, '/');
        if (!slash) return -1;                      /* a file at the top: not a release */
        size_t n = (size_t)(slash - e.name) + 1;
        if (!top[0]) {
            if (n >= cap) return -1;
            memcpy(top, e.name, n);
            top[n] = '\0';
        } else if (strncmp(e.name, top, strlen(top))) {
            return -1;
        }
    }
    zip_rewind(z);
    return r == 0 && top[0] ? 0 : -1;
}

int64_t update_stage_needs(const char *zip_path, long cluster, int64_t kept_size)
{
    zip_t z;
    char top[160], sd[200];
    if (zip_open(&z, zip_path)) return -1;
    if (zip_top(&z, top, sizeof top)) { zip_close(&z); return -1; }
    snprintf(sd, sizeof sd, "%ssd/", top);
    size_t sl = strlen(sd);
    if (cluster <= 0) cluster = 32768;
    int64_t need = 0;
    zip_entry_t e;
    while (zip_next(&z, &e) == 1)
        if (!strncmp(e.name, sd, sl))       /* a folder takes a cluster for its entries */
            need += e.dir ? cluster : ((int64_t)e.usize + cluster - 1) / cluster * cluster;
    zip_close(&z);
    return need + (kept_size + cluster - 1) / cluster * cluster + (1 << 20);   /* + uImage.prev and fathom-player.prev, a margin */
}

/* ---------- staging ---------- */

typedef struct {
    char *path;             /* after "./sd/" */
    char *hash;
    int seen;
} sum_t;

typedef struct {
    int fd;
    sha256_t sha;
    int werr;
    uint64_t since_sync;
    uint64_t *done, total;
    http_progress_fn progress;
    void *ctx;
} sink_t;

static int to_file(const void *data, size_t len, void *ctx)
{
    sink_t *s = ctx;
    const char *p = data;
    for (size_t left = len; left;) {
        ssize_t k = write(s->fd, p, left);
        if (k <= 0) { s->werr = 1; return -1; }
        p += k;
        left -= (size_t)k;
    }
    sha256_update(&s->sha, data, len);
    /* A few MB at a time to the card, not 30 MB of dirty pages at once: the
     * music is read from the same card meanwhile. */
    if ((s->since_sync += len) >= (2u << 20)) {
        s->since_sync = 0;
        if (fdatasync(s->fd)) { s->werr = 1; return -1; }
        file_drop_cache(s->fd, 0, 0);
    }
    *s->done += len;
    if (s->progress) s->progress(*s->done, s->total, s->ctx);
    return 0;
}

typedef struct { char *buf; size_t n, cap; } mem_t;

static int to_mem(const void *data, size_t len, void *ctx)
{
    mem_t *m = ctx;
    if (m->n + len + 1 > m->cap) return -1;
    memcpy(m->buf + m->n, data, len);
    m->n += len;
    m->buf[m->n] = '\0';
    return 0;
}

/* SHA256SUMS ("HASH  ./PATH" lines, as shasum writes them): the sd/ ones, in
 * place in text. Their count, -1. */
static int parse_sums(char *text, sum_t **out)
{
    int n = 0, cap = 0;
    sum_t *s = NULL;
    for (char *line = text; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        size_t len = strlen(line);
        if (len && line[len - 1] == '\r') line[--len] = '\0';
        int hex = 1;
        for (int i = 0; i < 64 && hex; i++) hex = i < (int)len && isxdigit((unsigned char)line[i]);
        if (hex && len > 66 && line[64] == ' ' && (line[65] == ' ' || line[65] == '*')) {
            char *path = line + 66;
            if (!strncmp(path, "./", 2)) path += 2;
            if (!strncmp(path, "sd/", 3) && path[3]) {
                if (n == cap) {
                    sum_t *g = realloc(s, sizeof *s * (size_t)(cap = cap ? cap * 2 : 64));
                    if (!g) { free(s); return -1; }
                    s = g;
                }
                line[64] = '\0';
                for (int i = 0; i < 64; i++) line[i] = (char)tolower((unsigned char)line[i]);
                s[n++] = (sum_t){.path = path + 3, .hash = line};
            }
        }
        line = nl ? nl + 1 : NULL;
    }
    *out = s;
    return n;
}

int update_stage(const char *zip_path, const char *stage, http_progress_fn progress, void *ctx,
                 const volatile int *abort)
{
    zip_t z;
    char top[160], sd[200], name[256], path[1024];
    zip_entry_t e;
    if (zip_open(&z, zip_path)) return UPDATE_ERR_ZIP;
    if (zip_top(&z, top, sizeof top)) { zip_close(&z); return UPDATE_ERR_ZIP; }
    snprintf(sd, sizeof sd, "%ssd/", top);
    snprintf(name, sizeof name, "%sabout/SHA256SUMS", top);
    size_t sl = strlen(sd);

    /* The checksums, and how much there is to unpack */
    int err = UPDATE_ERR_ZIP, found = 0;
    uint64_t total = 0, done = 0;
    mem_t m = {malloc(256 << 10), 0, 256 << 10};   /* (0.7.0's is 16 KB) */
    sum_t *sums = NULL;
    int nsums = 0;
    if (!m.buf) goto out;
    m.buf[0] = '\0';                                /* (an empty SHA256SUMS writes nothing: it was read as it came from malloc) */
    while (zip_next(&z, &e) == 1) {
        if (!strncmp(e.name, sd, sl) && !e.dir) total += e.usize;
        if (!strcmp(e.name, name) && !found) {
            found = 1;
            zip_entry_t sums_e = e;
            uint32_t pos = z.next;
            unsigned seen = z.seen;
            if (zip_extract(&z, &sums_e, to_mem, &m, abort)) goto out;
            z.next = pos;                           /* (carry on through the directory) */
            z.seen = seen;
        }
    }
    if (!found || (nsums = parse_sums(m.buf, &sums)) <= 0) { err = UPDATE_ERR_DAMAGED; goto out; }

    /* A fresh stage */
    snprintf(path, sizeof path, "%s/sd", stage);
    update_remove_tree(path);
    snprintf(path, sizeof path, "%s/READY", stage);
    unlink(path);
    snprintf(path, sizeof path, "%s/sd/", stage);
    if (make_dirs(path)) { err = UPDATE_ERR_WRITE; goto out; }

    int have_kernel = 0, have_player = 0;
    zip_rewind(&z);
    while (zip_next(&z, &e) == 1) {
        if (strncmp(e.name, sd, sl) || !e.name[sl]) continue;
        const char *rel = e.name + sl;
        snprintf(path, sizeof path, "%s/sd/%s", stage, rel);
        if (e.dir) {
            if (make_dirs(path)) { err = UPDATE_ERR_WRITE; goto out; }
            continue;
        }
        sum_t *s = NULL;
        for (int i = 0; i < nsums && !s; i++)
            if (!strcmp(sums[i].path, rel)) s = &sums[i];
        if (!s || s->seen) { err = UPDATE_ERR_DAMAGED; goto out; }   /* a file nobody vouches for */
        if (make_dirs(path)) { err = UPDATE_ERR_WRITE; goto out; }
        sink_t k = {.fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644), .done = &done, .total = total,
                    .progress = progress, .ctx = ctx};
        if (k.fd < 0) { err = UPDATE_ERR_WRITE; goto out; }
        sha256_init(&k.sha);
        int r = zip_extract(&z, &e, to_file, &k, abort);
        if (!r && fsync(k.fd)) { r = -1; k.werr = 1; }
        file_drop_cache(k.fd, 0, 0);
        if (close(k.fd)) { r = -1; k.werr = 1; }
        if (flag_get(abort)) { err = UPDATE_ERR_CANCELLED; goto out; }
        if (r) { err = k.werr ? UPDATE_ERR_WRITE : UPDATE_ERR_DAMAGED; goto out; }
        uint8_t d[32];
        char hex[65];
        sha256_final(&k.sha, d);
        sha256_hex(d, hex);
        if (strcmp(hex, s->hash)) { err = UPDATE_ERR_DAMAGED; goto out; }
        s->seen = 1;
        have_kernel |= !strcmp(rel, "uImage");
        have_player |= !strcmp(rel, "fathom/bin/fathom-player");
    }
    for (int i = 0; i < nsums; i++)
        if (!sums[i].seen) { err = UPDATE_ERR_DAMAGED; goto out; }   /* listed, not in the zip */
    if (!have_kernel || !have_player) { err = UPDATE_ERR_DAMAGED; goto out; }
    snprintf(path, sizeof path, "%s/READY", stage);
    top[strlen(top) - 1] = '\0';
    err = write_marker(path, top) ? UPDATE_ERR_WRITE : UPDATE_OK;
out:
    if (err != UPDATE_OK && flag_get(abort)) err = UPDATE_ERR_CANCELLED;
    free(sums);
    free(m.buf);
    zip_close(&z);
    return err;
}

/* ---------- installing ---------- */

static int copy_file(const char *from, const char *to);

/* Every staged file under from/rel copied to card/rel and then removed from
 * the stage, folders made as needed, the staged folders removed as they
 * empty; the kernel (uImage at the top) is left for last.
 * Copied, not renamed: a rename from one folder to another on exFAT writes
 * the new name, then takes the old one away, and a power cut between the two
 * leaves two names on one file's clusters (removing the stage's then frees
 * what the card's still uses). Each copy goes in beside its file and is
 * renamed over it in its own folder; a cut there can leave the name twice
 * in that folder, which is mended (file_dedupe) when the install is finished
 * at the next start, before anything is copied into the folder again. */
static int move_tree(const char *from, const char *card, const char *rel)
{
    char src[1024], dst[1024];
    snprintf(dst, sizeof dst, "%s%s%s", card, *rel ? "/" : "", rel);
    file_dedupe(dst);
    snprintf(src, sizeof src, "%s%s%s", from, *rel ? "/" : "", rel);
    char **names;
    int n = list_dir(src, &names), bad = n < 0;
    for (int i = 0; i < n && !bad; i++) {
        char sub[1024];
        snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "/" : "", names[i]);
        if (!*rel && !strcmp(names[i], "uImage")) continue;
        snprintf(src, sizeof src, "%s/%s", from, sub);
        snprintf(dst, sizeof dst, "%s/%s", card, sub);
        struct stat st;
        if (lstat(src, &st)) { bad = 1; break; }
        if (S_ISDIR(st.st_mode)) {
            if (mkdir(dst, 0755) && errno != EEXIST) { bad = 1; break; }
            if (move_tree(from, card, sub)) { bad = 1; break; }
            rmdir(src);
        } else if (copy_file(src, dst) || unlink(src)) {
            fprintf(stderr, "update: can't install %s: %s\n", sub, strerror(errno));
            bad = 1;
        }
    }
    free_names(names, n > 0 ? n : 0);
    return bad ? -1 : 0;
}

/* A folder's own entries written (a rename in it, a name gone) */
static void dir_sync(const char *path)
{
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash) return;
    if (slash == dir) slash[1] = '\0';
    else *slash = '\0';
    int fd = open(dir, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) { fsync(fd); close(fd); }
}

/* from copied to to, by way of to.part (so to is whole or as it was), and
 * to's folder written: on the card before anything that follows (the
 * staged file's removal). errno is the failure's (ENOSPC for a full card). */
static int copy_file(const char *from, const char *to)
{
    char part[1024];
    snprintf(part, sizeof part, "%s.part", to);
    int in = open(from, O_RDONLY | O_CLOEXEC), out = in < 0 ? -1 : open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (out < 0) { int e = errno; if (in >= 0) close(in); errno = e; return -1; }
    char *b = malloc(32768);
    ssize_t k = -1;
    int ok = b != NULL, why = b ? 0 : ENOMEM;
    while (ok && (k = read(in, b, 32768)) > 0) {
        ssize_t w = write(out, b, (size_t)k);
        ok = w == k;
        if (!ok) why = w < 0 ? errno : ENOSPC;      /* (a short write: the card is full) */
    }
    if (ok && k < 0) { ok = 0; why = errno; }
    if (ok && fsync(out)) { ok = 0; why = errno; }
    free(b);
    close(in);
    if (close(out) && ok) { ok = 0; why = errno; }
    if (ok && rename(part, to)) { ok = 0; why = errno; }
    if (!ok) { unlink(part); errno = why; return -1; }
    dir_sync(to);
    return 0;
}

/* The biggest file under path (bytes), 0 for none */
static int64_t largest_file(const char *path)
{
    char **names;
    int n = list_dir(path, &names);
    int64_t big = 0;
    for (int i = 0; i < n; i++) {
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", path, names[i]);
        struct stat st;
        if (lstat(p, &st)) continue;
        int64_t k = S_ISDIR(st.st_mode) ? largest_file(p) : (int64_t)st.st_size;
        if (k > big) big = k;
    }
    free_names(names, n > 0 ? n : 0);
    return big;
}

/* The card's Wi-Fi modules copied to modules.prev, beside uImage.prev: the
 * old kernel can only load its own, and h2boot puts both back if the new
 * kernel won't start (bootloader/fathom/bootpick.c). */
static int keep_modules(const char *mods, const char *prev)
{
    update_remove_tree(prev);
    if (mkdir(prev, 0755)) return -1;
    char **names;
    int n = list_dir(mods, &names), bad = n < 0;
    for (int i = 0; i < n && !bad; i++) {
        char a[1024], b[1024];
        snprintf(a, sizeof a, "%s/%s", mods, names[i]);
        snprintf(b, sizeof b, "%s/%s", prev, names[i]);
        bad = copy_file(a, b) != 0;
    }
    free_names(names, n > 0 ? n : 0);
    return bad ? -1 : 0;
}

/* Whether the INSTALLING marker has this word as one of its lines. */
static int marker_has(const char *path, const char *word)
{
    char buf[128];
    FILE *f = fopen(path, "re");
    int has = 0;
    while (f && !has && fgets(buf, sizeof buf, f)) {
        buf[strcspn(buf, "\r\n")] = '\0';
        has = !strcmp(buf, word);
    }
    if (f) fclose(f);
    return has;
}

/* The new player's mark (fathom/player-new): the release's name (READY's,
 * "fathom-h2-0.26.0"), for the message if it has to go. */
static void mark_new_player(const char *stage, const char *path)
{
    char ready[1024], text[200] = "";
    snprintf(ready, sizeof ready, "%s/READY", stage);
    file_first_line(ready, text, sizeof text - 1);
    strcat(text, "\n");
    if (write_marker(path, text)) fprintf(stderr, "update: can't mark the new player: %s\n", strerror(errno));
}

int update_install(const char *card, const char *stage)
{
    char sd[1024], mark[1024], kernel[1024], now[1024], prev[1024];
    char mods[1024], mods_prev[1024], new_mods[1024], boot_new[1024];
    char player[1024], player_prev[1024], new_player[1024], player_mark[1024];
    snprintf(sd, sizeof sd, "%s/sd", stage);
    snprintf(mark, sizeof mark, "%s/INSTALLING", stage);
    snprintf(kernel, sizeof kernel, "%s/sd/uImage", stage);
    snprintf(now, sizeof now, "%s/uImage", card);
    snprintf(prev, sizeof prev, "%s/uImage.prev", card);
    snprintf(mods, sizeof mods, "%s/fathom/wifi/modules", card);
    snprintf(mods_prev, sizeof mods_prev, "%s/fathom/wifi/modules.prev", card);
    snprintf(new_mods, sizeof new_mods, "%s/sd/fathom/wifi/modules", stage);
    snprintf(boot_new, sizeof boot_new, "%s/fathom/boot-new", card);
    snprintf(player, sizeof player, "%s/fathom/bin/fathom-player", card);
    snprintf(player_prev, sizeof player_prev, "%s/fathom/bin/fathom-player.prev", card);
    snprintf(new_player, sizeof new_player, "%s/sd/fathom/bin/fathom-player", stage);
    snprintf(player_mark, sizeof player_mark, "%s/fathom/player-new", card);
    int kept = 0, player_kept = 0;
    if (!file_exists(mark)) {
        char ready[1024];
        snprintf(ready, sizeof ready, "%s/READY", stage);
        if (!file_exists(ready)) return UPDATE_ERR_INSTALL;
        /* The old kernel kept for h2boot's way back, and for a person to go
         * back to by hand (the bootloader always starts uImage). Copied, not
         * moved: uImage never goes missing. Before anything moves: a card
         * that filled since the download (music copied over USB) fails here,
         * with nothing installed, where the copy made after the files had
         * moved left the new player with the old kernel for good. */
        if (file_exists(kernel) && file_exists(now)) {
            if (copy_file(now, prev)) {
                int full = errno == ENOSPC || errno == EDQUOT;
                fprintf(stderr, "update: can't keep the old kernel: %s\n", strerror(errno));
                return full ? UPDATE_ERR_SPACE : UPDATE_ERR_INSTALL;
            }
            kept = 1;
        }
        /* (once, before anything moves: cut short, the card's are the new ones) */
        if (file_exists(kernel) && file_exists(new_mods) && file_exists(mods) && keep_modules(mods, mods_prev)) {
            int full = errno == ENOSPC || errno == EDQUOT;
            fprintf(stderr, "update: can't keep the old modules: %s\n", strerror(errno));
            return full ? UPDATE_ERR_SPACE : UPDATE_ERR_INSTALL;
        }
        /* The player replaced, kept as fathom-player.prev: S90fathom puts it
         * back if the new one can't start (fathom/player-new, below). Copied
         * before anything moves, as the kernel is: once the new one is in,
         * the old one is gone. */
        if (file_exists(new_player) && file_exists(player)) {
            if (copy_file(player, player_prev)) {
                int full = errno == ENOSPC || errno == EDQUOT;
                fprintf(stderr, "update: can't keep the old player: %s\n", strerror(errno));
                return full ? UPDATE_ERR_SPACE : UPDATE_ERR_INSTALL;
            }
            player_kept = 1;
        }
        /* The copies on the card before the marker that says they're there:
         * each copy's data was synced, but not its name (the rename into
         * uImage.prev sits in the card's top folder, which only a sync
         * writes), while the marker's own fsync writes the marker. Power
         * lost between the two left "kept" with no uImage.prev, and a new
         * kernel that won't start had nothing for h2boot to go back to. */
        sync();
        /* Room for the biggest file twice over, as each is copied in beside
         * the one it replaces (move_tree): checked before the marker, so a
         * card too full fails with nothing installed (the copies just made
         * are of what the card has, and harmless) */
        long cluster = 32768;
        int64_t room = update_free_space(card, &cluster), need = largest_file(sd) + 4 * (int64_t)cluster;
        if (room >= 0 && room < need) {
            fprintf(stderr, "update: %lld bytes free, %lld needed to install\n", (long long)room, (long long)need);
            return UPDATE_ERR_SPACE;
        }
        char text[64];
        snprintf(text, sizeof text, "installing\n%s%s", kept ? "kept\n" : "", player_kept ? "player\n" : "");
        if (write_marker(mark, text)) return UPDATE_ERR_INSTALL;
    } else {
        kept = marker_has(mark, "kept");
        player_kept = marker_has(mark, "player");
    }
    sync();
    /* Everything but the kernel: the new modules can't be loaded by the old
     * kernel, but nothing loads them before the restart, and a cut-short
     * install is finished at the next start (update_resume). (No sd/ left:
     * cut short while the stage was being removed, all of it installed.) */
    if (file_exists(new_player)) {
        /* The new player marked before it's in place: it removes the mark
         * once it reaches its main loop (device/updates.c, player_started);
         * until then, three quick exits and S90fathom puts fathom-player.prev
         * back. Only when this install kept the old one: an install begun by
         * a player from before (no "player" in its marker) may have moved the
         * new one in already, and the card's is then no "previous". A mark
         * left from an earlier install goes (its .prev isn't the one before). */
        if (player_kept) mark_new_player(stage, player_mark);
        else unlink(player_mark);
    }
    if (file_exists(sd) && move_tree(sd, card, "")) return UPDATE_ERR_INSTALL;
    sync();
    if (file_exists(kernel)) {
        /* An install begun by a player from before the copy moved up (its
         * marker doesn't say "kept"): made here, as that player would have. */
        if (!kept && file_exists(now)) {
            if (copy_file(now, prev)) return UPDATE_ERR_INSTALL;
            /* (said, so that one cut short below and finished at the next
             * start doesn't keep the new kernel, in place by then, as the old) */
            char text[64];
            snprintf(text, sizeof text, "installing\nkept\n%s", player_kept ? "player\n" : "");
            if (write_marker(mark, text)) return UPDATE_ERR_INSTALL;
            kept = 1;
        }
        sync();
        /* h2boot starts it twice at most without the player getting up (which
         * deletes this), then goes back to uImage.prev and modules.prev. What
         * an earlier fallback left goes. The marker before the kernel: the
         * power cut between the two then leaves the old kernel marked (it
         * starts, and the install is finished from here), where the other
         * way round it left a new kernel with nothing to go back from. */
        char failed[1024];
        snprintf(failed, sizeof failed, "%s/uImage.failed", card);
        unlink(failed);
        snprintf(failed, sizeof failed, "%s/fathom/wifi/modules.failed", card);
        update_remove_tree(failed);
        /* On a card h2boot only reads (exFAT) it is Linux that puts the
         * kernel from before back, at a start (cardboot.sh), and
         * fathom/boot-back says it has begun: h2boot loads uImage.prev for
         * as long as that is there. One left behind (a card that couldn't be
         * written when it should have gone) would send the first start after
         * this install to uImage.prev, the kernel being replaced here, and
         * have it put back for good: the update undone before it ran once. */
        snprintf(failed, sizeof failed, "%s/fathom/boot-back", card);
        unlink(failed);
        snprintf(failed, sizeof failed, "%s/fathom/boot-count", card);
        count_zero(failed);
        if (write_marker(boot_new, "a new kernel: h2boot tries it twice, then the one before\n"))
            fprintf(stderr, "update: can't mark the new kernel: %s\n", strerror(errno));
        /* (copied in beside it, as move_tree does, for the same reason) */
        if (copy_file(kernel, now) || unlink(kernel)) {
            fprintf(stderr, "update: can't install uImage: %s\n", strerror(errno));
            return UPDATE_ERR_INSTALL;
        }
    }
    sync();
    update_remove_tree(sd);
    update_remove_tree(stage);                      /* (INSTALLING with it, last: done) */
    sync();
    /* A card that can't be written any more (made read-only after an error):
     * the marker still there isn't "installed, restart". The player restarts
     * the H2 after an install finished at its start, and with the marker
     * left it did so at every start, for ever. */
    if (file_exists(mark)) {
        fprintf(stderr, "update: the stage can't be removed: %s\n", strerror(errno));
        return UPDATE_ERR_INSTALL;
    }
    return UPDATE_OK;
}

int update_install_begun(const char *stage)
{
    char mark[1024];
    snprintf(mark, sizeof mark, "%s/INSTALLING", stage);
    return file_exists(mark);
}

int update_resume(const char *card, const char *stage)
{
    char mark[1024];
    snprintf(mark, sizeof mark, "%s/INSTALLING", stage);
    if (file_exists(mark)) {
        fprintf(stderr, "update: finishing an install cut short\n");
        return update_install(card, stage) == UPDATE_OK ? 1 : -1;
    }
    if (file_exists(stage)) {
        fprintf(stderr, "update: removing an unfinished update\n");
        update_remove_tree(stage);
    }
    return 0;
}

/* ---------- a newer bootloader, which installs itself ---------- */

static int bootup_id_ok(const char *id)
{
    size_t n = strlen(id);
    if (n < 1 || n > BOOTUP_ID_MAX) return 0;
    for (size_t i = 0; i < n; i++)
        if (!isalnum((unsigned char)id[i]) && id[i] != '.' && id[i] != '-') return 0;
    return 1;
}

/* "89abcdef 112640": 0, -1 */
static int crc_and_size(const char *v, uint32_t *crc, uint32_t *size)
{
    if (strlen(v) < 10 || v[8] != ' ' || strspn(v, "0123456789abcdef") != 8) return -1;
    const char *d = v + 9;
    size_t n = strlen(d);
    if (n < 1 || n > 9 || strspn(d, "0123456789") != n) return -1;
    *crc = (uint32_t)strtoul(v, NULL, 16);
    *size = (uint32_t)strtoul(d, NULL, 10);
    return *size ? 0 : -1;
}

static int64_t size_of(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) ? (int64_t)st.st_size : -1;
}

int bootup_release(const char *card, bootup_release_t *r)
{
    char p[1024], line[128];
    memset(r, 0, sizeof *r);
    snprintf(p, sizeof p, "%s/fathom/boot/h2boot.txt", card);
    FILE *f = fopen(p, "re");
    if (!f) return -1;
    int have = 0, bad = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!strncmp(line, "id=", 3)) {
            if (!bootup_id_ok(line + 3) || (have & 1)) bad = 1;
            else snprintf(r->id, sizeof r->id, "%s", line + 3);
            have |= 1;
        } else if (!strncmp(line, "erosq=", 6)) {
            if (crc_and_size(line + 6, &r->erosq_crc, &r->erosq_size) || (have & 2)) bad = 1;
            have |= 2;
        } else if (!strncmp(line, "uimage=", 7)) {
            if (crc_and_size(line + 7, &r->image_crc, &r->image_size) || (have & 4)) bad = 1;
            have |= 4;
        }
    }
    fclose(f);
    if (bad || have != 7) return -1;
    snprintf(p, sizeof p, "%s/fathom/boot/bootloader.erosq", card);
    if (size_of(p) != (int64_t)r->erosq_size) return -1;
    snprintf(p, sizeof p, "%s/fathom/boot/h2boot.uimage", card);
    return size_of(p) == (int64_t)r->image_size ? 0 : -1;
}

/* The value of " key" in a command line, "" if it isn't a word of it */
static void cmdline_word(const char *line, const char *key, char *out, size_t cap)
{
    size_t k = strlen(key);
    out[0] = '\0';
    for (const char *s = line; s && *s; ) {
        while (*s == ' ' || *s == '\t' || *s == '\n') s++;
        size_t n = strcspn(s, " \t\n");
        if (n > k && !strncmp(s, key, k) && n - k < cap) {
            memcpy(out, s + k, n - k);
            out[n - k] = '\0';
            return;                                 /* (the first: h2boot's own come before the card's) */
        }
        s += n;
    }
}

void bootup_cmdline(const char *line, char *id, size_t id_cap, char *word, size_t word_cap)
{
    cmdline_word(line, "fathom.h2boot=", id, id_cap);
    if (!bootup_id_ok(id)) id[0] = '\0';
    cmdline_word(line, "fathom.blinstall=", word, word_cap);
}

int bootup_usb(const char *line)
{
    char v[8];
    cmdline_word(line, "fathom.usb=", v, sizeof v);
    return !strcmp(v, "1");
}

int bootup_differs(const bootup_release_t *r, const char *running, const char *word)
{
    if (word[0] && strcmp(word, "done") && strcmp(word, "same")) return 1;     /* (the flash's: not known, and not this) */
    return strcmp(r->id, running) != 0;
}

/* A file's CRC-32 (zlib's), -1 if it can't be read whole or isn't `size` long */
static int file_crc_is(const char *path, uint32_t size, uint32_t want)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    unsigned char *b = malloc(32768);
    uLong crc = crc32(0L, Z_NULL, 0);
    uint64_t total = 0;
    ssize_t k = -1;
    while (b && (k = read(fd, b, 32768)) > 0) {
        crc = crc32(crc, b, (uInt)k);
        total += (uint64_t)k;
    }
    free(b);
    close(fd);
    return b && k == 0 && total == size && (uint32_t)crc == want ? 0 : -1;
}

/* Whether a system image is no kernel but an h2boot to start from the card:
 * a uImage named "h2boot <id>" (as bootinstall.c's bi_chain_id reads it). id
 * may be NULL. */
static int is_h2boot(const char *path, char id[BOOTUP_ID_MAX + 1])
{
    unsigned char h[64];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, h, sizeof h);
    close(fd);
    if (n != 64 || h[0] != 0x27 || h[1] != 0x05 || h[2] != 0x19 || h[3] != 0x56 || memcmp(h + 32, "h2boot ", 7)) return 0;
    char name[33];
    memcpy(name, h + 32, 32);
    name[32] = '\0';
    if (!bootup_id_ok(name + 7)) return 0;
    if (id) snprintf(id, BOOTUP_ID_MAX + 1, "%s", name + 7);
    return 1;
}

/* The card as it was before bootup_arm, from wherever arming, the start or
 * a cut left it. Each step only if there is something for it to do, nothing
 * renamed onto a name that is there (exFAT can keep both), and the marker
 * last: while it is there the next start comes here again. It stays there
 * when a step didn't take (a card that refused it): h2boot starts the
 * kernel from beside its place, and the next start does the rest. */
static void bootup_clear(const char *card)
{
    char now[1024], prev[1024], older[1024], p[1024], mods_prev[1024], mods_older[1024];
    snprintf(now, sizeof now, "%s/uImage", card);
    snprintf(prev, sizeof prev, "%s/uImage.prev", card);
    snprintf(older, sizeof older, "%s/uImage.older", card);
    snprintf(mods_prev, sizeof mods_prev, "%s/fathom/wifi/modules.prev", card);
    snprintf(mods_older, sizeof mods_older, "%s/fathom/wifi/modules.older", card);
    /* The new h2boot still in the kernel's place (it never put it back: a
     * start by the menu's "previous system", or none at all) */
    if (is_h2boot(now, NULL) && file_exists(prev) && !is_h2boot(prev, NULL)) {
        unlink(now);                                /* (a cut after this: no /uImage, and h2boot starts /uImage.prev) */
        rename(prev, now);
    } else if (!file_exists(now) && file_exists(prev) && !is_h2boot(prev, NULL)) {
        rename(prev, now);
    }
    /* ... or set aside by h2boot's way back, or by Linux's (cardboot.sh) */
    snprintf(p, sizeof p, "%s/uImage.failed", card);
    if (is_h2boot(p, NULL)) unlink(p);
    snprintf(p, sizeof p, "%s/uImage.new", card);
    unlink(p);
    snprintf(p, sizeof p, "%s/uImage.new.part", card);
    unlink(p);
    /* The kernel not back in its place: nothing more, or the one from
     * before the last update would be taken for somebody's below */
    if (!file_exists(now) && file_exists(prev)) {
        sync();
        return;
    }
    /* The kernel and modules from before the last update, where they were.
     * (With a /uImage.prev there all the same, somebody's: that one stays.) */
    if (file_exists(older)) {
        if (file_exists(prev)) unlink(older);
        else rename(older, prev);
    }
    if (file_exists(mods_older)) {
        if (file_exists(mods_prev)) update_remove_tree(mods_older);
        else rename(mods_older, mods_prev);
    }
    /* What the way back said: it was the new h2boot that didn't start, not a system */
    snprintf(p, sizeof p, "%s/fathom/boot-fell-back", card);
    unlink(p);
    sync();
    if (file_exists(older) || file_exists(mods_older)) return;
    snprintf(p, sizeof p, "%s/fathom/boot-install", card);
    unlink(p);
    sync();
}

int bootup_arm(const char *card, int dry)
{
    char image[1024], erosq[1024], marker[1024], now[1024], prev[1024], older[1024], fresh[1024], p[1024];
    char mods_prev[1024], mods_older[1024], boot_new[1024], id[BOOTUP_ID_MAX + 1];
    bootup_release_t r;
    snprintf(image, sizeof image, "%s/fathom/boot/h2boot.uimage", card);
    snprintf(erosq, sizeof erosq, "%s/fathom/boot/bootloader.erosq", card);
    snprintf(marker, sizeof marker, "%s/fathom/boot-install", card);
    snprintf(now, sizeof now, "%s/uImage", card);
    snprintf(prev, sizeof prev, "%s/uImage.prev", card);
    snprintf(older, sizeof older, "%s/uImage.older", card);
    snprintf(fresh, sizeof fresh, "%s/uImage.new", card);
    snprintf(mods_prev, sizeof mods_prev, "%s/fathom/wifi/modules.prev", card);
    snprintf(mods_older, sizeof mods_older, "%s/fathom/wifi/modules.older", card);
    snprintf(boot_new, sizeof boot_new, "%s/fathom/boot-new", card);

    /* The release's files, whole: what h2boot.txt names, each to the byte,
     * and the image the h2boot it says it is */
    if (bootup_release(card, &r)) return BOOTUP_ERR_FILES;
    if (file_crc_is(image, r.image_size, r.image_crc) || file_crc_is(erosq, r.erosq_size, r.erosq_crc)) return BOOTUP_ERR_FILES;
    if (!is_h2boot(image, id) || strcmp(id, r.id)) return BOOTUP_ERR_FILES;
    /* Nothing else on trial or half undone, and a kernel to go back to */
    static const char *const busy[] = {"boot-new", "boot-try1", "boot-try2", "boot-back", "boot-fell-back", "boot-install",
                                       "update/INSTALLING"};
    for (size_t i = 0; i < sizeof busy / sizeof busy[0]; i++) {
        snprintf(p, sizeof p, "%s/fathom/%s", card, busy[i]);
        if (file_exists(p)) return BOOTUP_ERR_BUSY;
    }
    if (size_of(now) < 64 || is_h2boot(now, NULL)) return BOOTUP_ERR_BUSY;

    /* The marker first: from here on a start clears up whatever is left
     * (bootup_finish), and so does every way out of this below. */
    char text[128];
    snprintf(text, sizeof text, "id=%s\nerosq=%08x %u\n%s", r.id, (unsigned)r.erosq_crc, (unsigned)r.erosq_size, dry ? "dry=1\n" : "");
    int why = BOOTUP_ERR_WRITE;
    if (write_marker(marker, text)) { unlink(marker); return BOOTUP_ERR_WRITE; }
    /* The new h2boot beside the kernel, whole and on the card */
    unlink(fresh);
    if (copy_file(image, fresh)) {
        if (errno == ENOSPC || errno == EDQUOT) why = BOOTUP_ERR_SPACE;
        goto undo;
    }
    /* The kernel and modules from before the last update out of the way */
    unlink(older);
    update_remove_tree(mods_older);
    if (file_exists(prev) && rename(prev, older)) goto undo;
    if (file_exists(mods_prev) && rename(mods_prev, mods_older)) goto undo;
    /* h2boot's count of starts on an exFAT card, and the marker it counts
     * by on any: without it a new h2boot that doesn't come up would be
     * started for ever. On the card before the kernel moves. */
    snprintf(p, sizeof p, "%s/fathom/boot-count", card);
    count_zero(p);
    if (write_marker(boot_new, "a new h2boot, started from the card: tried twice, then the kernel beside it\n")) goto undo;
    sync();
    /* The kernel beside it, the new h2boot in its place. A cut between the
     * two: no /uImage, and h2boot starts /uImage.prev, which is the kernel. */
    if (rename(now, prev)) goto undo_new;
    if (rename(fresh, now)) goto undo_new;
    sync();
    return BOOTUP_OK;

  undo_new:
    unlink(boot_new);
  undo:
    fprintf(stderr, "bootloader: can't set the card up for the new one: %s\n", strerror(errno));
    bootup_clear(card);
    return why;
}

int bootup_finish(const char *card, const char *running, const char *word)
{
    char marker[1024];
    snprintf(marker, sizeof marker, "%s/fathom/boot-install", card);
    if (!file_exists(marker)) return BOOTUP_NONE;
    /* (the new h2boot set aside by a way back: it started, but its menu's
     * "Linux (previous system)" was taken, and nothing was written) */
    char failed[1024];
    snprintf(failed, sizeof failed, "%s/uImage.failed", card);
    int went_back = is_h2boot(failed, NULL);
    bootup_clear(card);
    if (!word || !word[0]) {
        bootup_release_t r;
        return !went_back && running && running[0] && bootup_release(card, &r) == 0 && !strcmp(r.id, running) ? BOOTUP_DONE
                                                                                                                 : BOOTUP_NOT_STARTED;
    }
    if (!strcmp(word, "done")) return BOOTUP_DONE;
    if (!strcmp(word, "same")) return BOOTUP_SAME;
    if (!strcmp(word, "dry-same") || !strcmp(word, "dry-differs")) return BOOTUP_TRIAL;
    if (!strcmp(word, "broken")) return BOOTUP_BROKEN;
    return BOOTUP_UNCHANGED;
}

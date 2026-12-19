/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * A newer bootloader installing itself, both halves on one card: the player's
 * (app/net/update.c: bootup_arm, bootup_finish) and h2boot's own code for a
 * FAT32 card (bootloader/fathom/bootinstall.c, bootinstall-h2boot.c,
 * bootpick.c), built for this computer. The card is a folder, the flash an
 * array, and a start is the calls boot_linux() makes, in its order (patch
 * 0016: h2boot_start below mirrors it, and an h2boot from before the patch
 * is old_start).
 *
 * Each stage (arming, a start from the flash, the new h2boot's start from
 * the card, the player's clearing up) is also run with the power going just
 * before each change it makes to the card, and the starts that follow: the
 * player always comes up on its own kernel, and the card ends as it began.
 *
 * What this can't say: that an h2boot loaded to memory by another comes up
 * on an H2, that the flash's driver writes what it is given, and what a card
 * loses of writes it had been given when the power goes (here every write
 * made before the cut is on the card).
 */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

#include "bootinstall-h2boot.h"
#include "bootpick.h"
#include "h2boot_host.h"
#include "net/update.h"
#include "test_util.h"

/* ---------- every change to the card is a step, and the power can go before any ---------- */

static int g_cut_at, g_steps;

static void step(void)
{
    if (g_cut_at && ++g_steps == g_cut_at)
        _exit(99);
}

static const char *g_no_rename_to;      /* a rename onto a name ending so fails (a card that won't take it) */
static int *g_onto;                     /* renames onto a name that was there (counted across the children) */

int rename(const char *a, const char *b)
{
    size_t n = strlen(b), k = g_no_rename_to ? strlen(g_no_rename_to) : 0;
    if (k && n >= k && !strcmp(b + n - k, g_no_rename_to)) {
        errno = EIO;
        return -1;
    }
    /* (never onto a name that is there: a card's file system may refuse it, and exFAT can keep both) */
    struct stat st;
    if (lstat(b, &st) == 0) {
        if (g_onto)
            ++*g_onto;
        errno = EEXIST;
        return -1;
    }
    step();
    return renameat(AT_FDCWD, a, AT_FDCWD, b);
}
static const char *g_no_unlink;         /* an unlink of a name ending so fails */
int unlink(const char *p)
{
    size_t n = strlen(p), k = g_no_unlink ? strlen(g_no_unlink) : 0;
    if (k && n >= k && !strcmp(p + n - k, g_no_unlink)) {
        errno = EROFS;
        return -1;
    }
    step();
    return unlinkat(AT_FDCWD, p, 0);
}
int rmdir(const char *p) { step(); return unlinkat(AT_FDCWD, p, AT_REMOVEDIR); }
int remove(const char *p)       /* (bootpick.c's rm) */
{
    struct stat st;
    if (lstat(p, &st))
        return -1;              /* (nothing there: no change, no step) */
    size_t n = strlen(p), k = g_no_unlink ? strlen(g_no_unlink) : 0;
    if (k && n >= k && !strcmp(p + n - k, g_no_unlink)) {
        errno = EROFS;
        return -1;
    }
    step();
    return unlinkat(AT_FDCWD, p, S_ISDIR(st.st_mode) ? AT_REMOVEDIR : 0);
}
int fsync(int fd) { (void)fd; step(); return 0; }
void sync(void) { step(); }

#define CUT 99

/* ---------- what both sides of a cut see: the flash, and what a start said ---------- */

#define BLOCK (128u * 1024)
static struct shared {
    uint8_t flash[2 * BLOCK];
    char word[32];              /* fathom.blinstall= of the start that reached Linux */
    char running[32];           /* fathom.h2boot= of it */
    int flash_writes, splashes;
    int onto;
} *sh;

static const struct nand_chip g_chip = {.log2_ppb = 6, .page_size = 2048};
static struct nand_drv g_nand = {&g_chip};
static int g_nand_locks, g_nand_opens, g_nand_inits;

struct nand_drv *nand_init(void) { g_nand_inits++; return &g_nand; }
void nand_lock(struct nand_drv *d) { (void)d; g_nand_locks++; }
void nand_unlock(struct nand_drv *d) { (void)d; g_nand_locks--; }
int nand_open(struct nand_drv *d) { (void)d; g_nand_opens++; return NAND_SUCCESS; }
void nand_close(struct nand_drv *d) { (void)d; g_nand_opens--; }
int nand_read_bytes(struct nand_drv *d, uint32_t addr, uint32_t len, void *buf)
{
    (void)d;
    if (g_nand_opens != 1 || addr + len > sizeof sh->flash)
        return -1;
    memcpy(buf, sh->flash + addr, len);
    return NAND_SUCCESS;
}
int nand_write_bytes(struct nand_drv *d, uint32_t addr, uint32_t len, const void *buf)
{
    (void)d;
    if (g_nand_opens != 1 || addr % BLOCK || len % BLOCK || addr + len > sizeof sh->flash)
        return -1;
    memcpy(sh->flash + addr, buf, len);
    sh->flash_writes++;
    return NAND_SUCCESS;
}

struct buflib_callbacks { int unused; };
struct buflib_callbacks buflib_ops_locked;
static void *g_held[8];
int core_alloc_ex(size_t size, struct buflib_callbacks *ops)
{
    (void)ops;
    for (int i = 0; i < 8; i++)
        if (!g_held[i]) {
            g_held[i] = malloc(size + 3);
            return g_held[i] ? i + 1 : -1;
        }
    return -1;
}
void *core_get_data(int h) { return (uint8_t *)g_held[h - 1] + 3; }      /* (not on a cache line: the glue has to see to it) */
int core_free(int h) { free(g_held[h - 1]); g_held[h - 1] = NULL; return 0; }
static int held(void) { int n = 0; for (int i = 0; i < 8; i++) n += g_held[i] != NULL; return n; }

void splashf(long delay, const char *msg, ...) { (void)delay; (void)msg; sh->splashes++; }

const char *h2boot_host_id = "";
bool h2boot_host_usb;

/* ---------- the card ---------- */

static char g_tmp[256], g_card[300];

static const char *at(const char *rel)
{
    static char p[8][700];
    static int k;
    k = (k + 1) % 8;
    snprintf(p[k], sizeof p[k], "%s%s", g_card, rel);
    return p[k];
}

static void put_bytes(const char *rel, const void *data, size_t n)
{
    char p[700];
    snprintf(p, sizeof p, "%s", at(rel));
    for (char *s = p + strlen(g_card) + 1; *s; s++)
        if (*s == '/') { *s = '\0'; mkdir(p, 0755); *s = '/'; }
    FILE *f = fopen(p, "wb");
    if (!f || fwrite(data, 1, n, f) != n || fclose(f)) { perror(p); exit(1); }
}

static void put(const char *rel, const char *text) { put_bytes(rel, text, strlen(text)); }
static bool has(const char *rel) { struct stat st; return stat(at(rel), &st) == 0; }

/* A system image: a uImage's header with this name, and something after it */
static size_t image(uint8_t *out, const char *name, const char *body)
{
    memset(out, 0, 64);
    out[0] = 0x27, out[1] = 0x05, out[2] = 0x19, out[3] = 0x56;
    snprintf((char *)out + 32, 32, "%s", name);
    size_t n = strlen(body);
    memcpy(out + 64, body, n);
    return 64 + n;
}

/* Which image a file of the card is: 'K' the system's kernel, 'O' the one from before the last update, 'B' the new h2boot,
 * '-' none, '?' something else */
static char what(const char *rel)
{
    uint8_t b[400];
    FILE *f = fopen(at(rel), "rb");
    if (!f)
        return '-';
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = '\0';
    if (n <= 64)
        return '?';
    const char *body = (const char *)b + 64;
    return !strcmp(body, "the kernel") ? 'K' : !strcmp(body, "the older kernel") ? 'O' : !strncmp(body, "the new h2boot", 14) ? 'B' : '?';
}

static bool text_is(const char *rel, const char *text)
{
    char b[200];
    FILE *f = fopen(at(rel), "rb");
    if (!f)
        return false;
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = '\0';
    return !strcmp(b, text);
}

/* ---------- the release's files: an image, the tar for the flash, and what names them ---------- */

#define SPL_LEN 10572u
#define UCL_LEN 93033u
static uint8_t g_tar[200 * 1024], g_spl[SPL_LEN], g_ucl[UCL_LEN], g_want[BLOCK], g_old_flash[2 * BLOCK];
static size_t g_tar_len;

static void tar_add(const char *name, const uint8_t *data, uint32_t size)
{
    uint8_t *h = g_tar + g_tar_len;
    memset(h, 0, 512);
    snprintf((char *)h, 100, "%s", name);
    snprintf((char *)h + 100, 8, "%07o", 0644);
    snprintf((char *)h + 124, 12, "%011o", (unsigned)size);
    h[156] = '0';
    memset(h + 148, ' ', 8);
    unsigned sum = 0;
    for (int i = 0; i < 512; i++)
        sum += h[i];
    snprintf((char *)h + 148, 8, "%06o", sum);
    h[155] = ' ';
    memcpy(h + 512, data, size);
    g_tar_len += 512 + (size + 511u) / 512 * 512;
}

static void fill(uint8_t *p, size_t n, uint32_t seed)
{
    for (size_t i = 0; i < n; i++) {
        seed = seed * 1664525u + 1013904223u;
        p[i] = (uint8_t)(seed >> 24);
    }
}

static uint8_t g_image[400];
static size_t g_image_len;

static void make_release_files(void)
{
    fill(g_spl, SPL_LEN, 3), fill(g_ucl, UCL_LEN, 5), fill(g_old_flash, sizeof g_old_flash, 9);
    g_tar_len = 0;
    memset(g_tar, 0, sizeof g_tar);
    tar_add("spl.erosq", g_spl, SPL_LEN);
    tar_add("bootloader.ucl", g_ucl, UCL_LEN);
    tar_add("bootloader-info.txt", (const uint8_t *)"fathom-v0.29.0\n", 15);
    g_tar_len += 1024;
    g_image_len = image(g_image, "h2boot bnew", "the new h2boot, as the flash's one starts it");
    memcpy(g_want, g_old_flash, BLOCK);
    memset(g_want, 0xff, 12 * 1024), memcpy(g_want, g_spl, SPL_LEN);
    memset(g_want + 0x6800, 0xff, 102 * 1024), memcpy(g_want + 0x6800, g_ucl, UCL_LEN);
}

static void put_release(void)
{
    char txt[200];
    put_bytes("/fathom/boot/h2boot.uimage", g_image, g_image_len);
    put_bytes("/fathom/boot/bootloader.erosq", g_tar, g_tar_len);
    snprintf(txt, sizeof txt, "id=bnew\nerosq=%08lx %zu\nuimage=%08lx %zu\n", crc32(0, g_tar, (uInt)g_tar_len), g_tar_len,
             crc32(0, g_image, (uInt)g_image_len), g_image_len);
    put("/fathom/boot/h2boot.txt", txt);
}

/* A player that has had an update before (updated: the kernel and modules from before it are kept), or never */
static void make_card(bool updated)
{
    char cmd[700];
    uint8_t b[300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s/fathom'", g_card, g_card);
    if (system(cmd))
        exit(1);
    put_bytes("/uImage", b, image(b, "Linux-6.18.63", "the kernel"));
    put("/fathom/wifi/modules/brcmfmac.ko", "a module");
    if (updated) {
        put_bytes("/uImage.prev", b, image(b, "Linux-6.18.60", "the older kernel"));
        put("/fathom/wifi/modules.prev/brcmfmac.ko", "an older module");
    }
    put("/linux_cmdline.txt", "console=ttyS2\n");
    put("/fathom/settings.ini", "ui.theme=Studio Ember\n");
    put("/Music/a.flac", "music");
    put_release();
    memcpy(sh->flash, g_old_flash, sizeof sh->flash);
    sh->flash_writes = sh->splashes = 0;
    sh->word[0] = sh->running[0] = '\0';
}

/* Every file of the card with its checksum, sorted: two cards are the same when these are */
static char *snapshot(void)
{
    char cmd[800];
    static char buf[2][16384];
    static int k;
    k ^= 1;
    snprintf(cmd, sizeof cmd, "cd '%s' && find . \\( -type f -o -type d \\) | LC_ALL=C sort | while read -r f; do "
                              "if [ -f \"$f\" ]; then echo \"$f $(cksum < \"$f\")\"; else echo \"$f/\"; fi; done", g_card);
    FILE *p = popen(cmd, "r");
    size_t n = p ? fread(buf[k], 1, sizeof buf[k] - 1, p) : 0;
    if (p)
        pclose(p);
    buf[k][n] = '\0';
    return buf[k];
}

/* ---------- the stages ---------- */

enum { R_LINUX = 1, R_CHAIN, R_MENU, R_WRONG };

static bool loads(const char *rel) { char w = what(rel); return w == 'K' || w == 'O' || w == 'B'; }

static const char *g_started;           /* the image the last h2boot_start() started Linux from */

/* boot_linux() of an h2boot with patch 0016 (and 0021: /uImage.prev where the card won't take it back), on a
 * FAT32 card */
static int h2boot_start(const char *me)
{
    const char *word = NULL;
    const char *image = "/uImage";
    h2boot_host_id = me;
    sh->word[0] = '\0';
    g_started = NULL;
    snprintf(sh->running, sizeof sh->running, "%s", me);
    int chain = fathom_chain_fat(&word);
    if (chain < 0)
        return R_MENU;
    if (chain == FATHOM_CHAIN_PREV)
        image = "/uImage.prev";
    int fell = chain == FATHOM_CHAIN_PREV ? 0 : fathom_boot_pick();
    if (chain == 1 && !fell) {
        if (loads("/uImage"))
            return R_CHAIN;
        int r = fathom_chain_fat_failed(&word);
        if (r < 0)
            return R_MENU;
        if (r == FATHOM_CHAIN_PREV)
            image = "/uImage.prev";
    }
    bool prev = !strcmp(image, "/uImage.prev");
    if (!loads(image) && !(!prev && !fell && fathom_boot_fall_back() == 0 && loads("/uImage")))
        return R_MENU;
    if (word)
        snprintf(sh->word, sizeof sh->word, "%s", word);
    g_started = image;
    return what(image) == 'B' ? R_WRONG : R_LINUX;
}

/* ... and of one from before it (0.9.0 to 0.28.0): it counts an update's starts, and starts whatever /uImage is.
 * Its count is bootpick.c's as it was then: at the third start the marker went before the files were put back
 * (which is what fathom_boot_fall_back() still does, for the menu's "previous system"). */
static int old_pick(void)
{
    if (has("/fathom/boot-new")) {
        remove(at("/fathom/boot-try1"));
        rename(at("/fathom/boot-new"), at("/fathom/boot-try1"));
        return 0;
    }
    if (has("/fathom/boot-try1")) {
        remove(at("/fathom/boot-try2"));
        rename(at("/fathom/boot-try1"), at("/fathom/boot-try2"));
        return 0;
    }
    return has("/fathom/boot-try2") ? fathom_boot_fall_back() == 0 : 0;
}

static int old_start(void)
{
    sh->word[0] = sh->running[0] = '\0';
    int fell = old_pick();
    if (!loads("/uImage") && !(!fell && fathom_boot_fall_back() == 0 && loads("/uImage")))
        return R_MENU;
    return what("/uImage") == 'B' ? R_CHAIN : R_LINUX;
}

static int g_flash_patched, g_dry;

static bool flash_is_new(void) { return !memcmp(sh->flash, g_want, BLOCK); }

static int s_arm(void) { return bootup_arm(g_card, g_dry); }
static int s_flash(void) { return flash_is_new() ? h2boot_start("bnew") : g_flash_patched ? h2boot_start("bold") : old_start(); }
static int s_chain(void) { return h2boot_start("bnew"); }

/* The player, up: an update's markers go as its screen comes on (device/updates.c, boot_started), then this */
static int s_player(void)
{
    unlink(at("/fathom/boot-new")), unlink(at("/fathom/boot-try1")), unlink(at("/fathom/boot-try2"));
    return bootup_finish(g_card, sh->running, sh->word);
}

/* fn, with the power going just before its cut-th change to the card (0: not at all): what it gave, or CUT */
static int stage(int (*fn)(void), int cut)
{
    if (!cut)
        return fn();
    fflush(NULL);
    pid_t pid = fork();
    if (pid == 0) {
        g_cut_at = cut, g_steps = 0;
        _exit(fn());
    }
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : R_WRONG;
}

/* ---------- a whole run ---------- */

struct run {
    bool patched;           /* the h2boot in the flash has patch 0016 (else: one from before it) */
    bool updated;           /* the card has a kernel from before the last update */
    bool hangs;             /* the new h2boot, started from the card, never comes up */
    bool dry;
    int cut_stage, cut_step;        /* the power goes in the cut_stage-th stage run (from 0), before its cut_step-th change; -1: never */
    /* what came of it */
    int result, starts, chain_starts, linux_starts;
    bool cut_hit, stuck;
    bool menu;              /* it took the bootloader's menu ("Linux (previous system)") to get the kernel back */
};

static const char *const RESULT[] = {"none", "done", "same", "trial", "not started", "unchanged", "broken"};

static void run(struct run *r)
{
    int n = 0;
    g_flash_patched = r->patched, g_dry = r->dry;
    make_card(r->updated);
    r->result = -1, r->starts = r->chain_starts = r->linux_starts = 0, r->cut_hit = r->stuck = r->menu = false;
    int dark = 0;           /* starts in a row that ended on a dark screen */
#define STAGE(fn) stage(fn, n++ == r->cut_stage ? r->cut_step : 0)
#define WAS_CUT(v) ((v) == CUT && n - 1 == r->cut_stage && (r->cut_hit = true))
    int a = STAGE(s_arm);
    if (!WAS_CUT(a) && a != BOOTUP_OK) {
        r->result = -2;
        return;
    }
    /* the restart, or the power back on; and again for as long as it takes */
    for (; r->starts < 12; ) {
        r->starts++;
        int s = STAGE(s_flash);
        if (WAS_CUT(s))
            continue;
        if (s == R_CHAIN) {
            r->chain_starts++;
            if (r->hangs) {
                /* a dark screen: Power held for ten seconds, and on again. After four of them the owner
                 * holds Vol+ for the menu and picks "Linux (previous system)" (boot_linux_prev) */
                if (++dark == 4) {
                    r->menu = true;
                    if (fathom_boot_fall_back() < 0) {
                        r->stuck = true;
                        return;
                    }
                }
                continue;
            }
            s = STAGE(s_chain);
            if (WAS_CUT(s))
                continue;
        }
        if (s != R_LINUX) {
            r->stuck = true;            /* the menu, or an h2boot started as a kernel */
            return;
        }
        r->linux_starts++;
        /* the kernel that runs is the system's own, with its own modules in place */
        if (what("/uImage") != 'K' && !(what("/uImage") == '-' && 0))
            r->stuck = true;
        if (!text_is("/fathom/wifi/modules/brcmfmac.ko", "a module"))
            r->stuck = true;
        int p = STAGE(s_player);
        if (WAS_CUT(p))
            continue;
        if (r->result < 0 || p != BOOTUP_NONE)
            r->result = p;
        if (p == BOOTUP_NONE || r->starts >= 11)
            break;
        /* (once more: the start after it is an ordinary one, and finds nothing to do) */
    }
#undef STAGE
#undef WAS_CUT
}

static void check_card_as_before(const struct run *r, const char *label)
{
    CHECKF(what("/uImage") == 'K', "%s: /uImage is '%c'", label, what("/uImage"));
    CHECKF(what("/uImage.prev") == (r->updated ? 'O' : '-'), "%s: /uImage.prev is '%c'", label, what("/uImage.prev"));
    CHECKF(text_is("/fathom/wifi/modules/brcmfmac.ko", "a module"), "%s: the modules", label);
    CHECKF(r->updated ? text_is("/fathom/wifi/modules.prev/brcmfmac.ko", "an older module") : !has("/fathom/wifi/modules.prev"),
           "%s: the modules from before the last update", label);
    static const char *const gone[] = {"/fathom/boot-install", "/fathom/boot-new", "/fathom/boot-try1", "/fathom/boot-try2",
                                       "/fathom/boot-fell-back", "/fathom/boot-back", "/uImage.failed", "/uImage.new", "/uImage.new.part",
                                       "/uImage.older", "/fathom/wifi/modules.older", "/fathom/wifi/modules.failed"};
    for (unsigned i = 0; i < sizeof gone / sizeof gone[0]; i++)
        CHECKF(!has(gone[i]), "%s: %s left on the card", label, gone[i]);
}

static char g_clean[2][16384];

static void whole_runs(void)
{
    int runs = 0, cuts = 0, done = 0, not_started = 0, menus = 0;
    for (int updated = 0; updated < 2; updated++) {
        struct run r0 = {.updated = updated, .cut_stage = -1};
        make_card(updated);
        snprintf(g_clean[updated], sizeof g_clean[updated], "%s", snapshot());
        (void)r0;
    }
    for (int patched = 0; patched < 2; patched++)
        for (int updated = 0; updated < 2; updated++)
            for (int hangs = 0; hangs < 2; hangs++)
                for (int dry = 0; dry < 2; dry++) {
                    char label[200];
                    snprintf(label, sizeof label, "the flash's h2boot %s, %s, the new one %s%s", patched ? "has the patch" : "is an older one",
                             updated ? "a card updated before" : "a card never updated", hangs ? "never comes up" : "comes up",
                             dry ? ", a trial" : "");
                    /* nothing goes wrong */
                    struct run r = {.patched = patched, .updated = updated, .hangs = hangs, .dry = dry, .cut_stage = -1};
                    run(&r);
                    runs++;
                    CHECKF(!r.stuck && r.linux_starts >= 1 && !r.menu, "%s: the player never came up by itself (%d starts)", label, r.starts);
                    int want = hangs ? BOOTUP_NOT_STARTED : dry ? BOOTUP_TRIAL : BOOTUP_DONE;
                    CHECKF(r.result == want, "%s: \"%s\", not \"%s\"", label, r.result >= 0 ? RESULT[r.result] : "?", RESULT[want]);
                    CHECKF(flash_is_new() == (!hangs && !dry), "%s: the flash %s", label, flash_is_new() ? "was written" : "wasn't written");
                    CHECKF(flash_is_new() || !memcmp(sh->flash, g_old_flash, sizeof g_old_flash), "%s: the flash is neither", label);
                    CHECKF(!memcmp(sh->flash + BLOCK, g_old_flash + BLOCK, BLOCK), "%s: the flash's second block", label);
                    CHECKF(sh->flash_writes == (!hangs && !dry), "%s: %d writes of the flash", label, sh->flash_writes);
                    /* the new h2boot gets two starts, and one when it comes up */
                    CHECKF(r.chain_starts == (hangs ? 2 : 1), "%s: started from the card %d times", label, r.chain_starts);
                    CHECKF(r.starts == (hangs ? 4 : 2), "%s: %d starts", label, r.starts);
                    check_card_as_before(&r, label);
                    CHECKF(!strcmp(snapshot(), g_clean[updated]), "%s: the card isn't as it was", label);
                    CHECKF(held() == 0 && g_nand_locks == 0 && g_nand_opens == 0, "%s: memory or the flash still held", label);
                    done += r.result == BOOTUP_DONE, not_started += r.result == BOOTUP_NOT_STARTED;

                    /* the power goes before each change to the card, in each stage */
                    for (int cs = 0; cs < 9; cs++)
                        for (int step_no = 1; step_no < 60; step_no++) {
                            struct run c = r;
                            c.cut_stage = cs, c.cut_step = step_no;
                            run(&c);
                            if (!c.cut_hit)
                                break;          /* (that stage has no more steps, or wasn't run) */
                            runs++, cuts++;
                            char cl[300];
                            snprintf(cl, sizeof cl, "%s, the power gone in stage %d before change %d", label, cs, step_no);
                            CHECKF(!c.stuck && c.linux_starts >= 1, "%s: the player never came up (%d starts)", cl, c.starts);
                            CHECKF(c.result >= 0, "%s: no end to it", cl);
                            /* The one place it doesn't end by itself: an h2boot from before this in the flash, a new one that
                             * never comes up, and the power gone at the third start between that h2boot's taking its marker
                             * away and its putting the kernel back. Nothing here can change what is in those players' flash;
                             * the way out is the bootloader's menu. */
                            if (c.menu) {
                                menus++;
                                CHECKF(!patched && hangs && cs == 3, "%s: it took the menu to get the kernel back", cl);
                            } else
                                CHECKF(c.starts <= 6 && c.chain_starts <= 3, "%s: %d starts, %d of the new h2boot", cl, c.starts,
                                       c.chain_starts);
                            CHECKF(flash_is_new() || !memcmp(sh->flash, g_old_flash, sizeof g_old_flash), "%s: the flash is neither", cl);
                            CHECKF(!flash_is_new() || (!hangs && !dry), "%s: the flash was written", cl);
                            /* said to be done only when it is; and when it is, never said to have failed */
                            CHECKF((c.result == BOOTUP_DONE || c.result == BOOTUP_SAME) == flash_is_new() || c.result == BOOTUP_NONE,
                                   "%s: \"%s\" with the flash %s", cl, RESULT[c.result], flash_is_new() ? "written" : "as it was");
                            CHECKF(c.result != BOOTUP_NONE || !flash_is_new() || 1, "%s", cl);
                            check_card_as_before(&c, cl);
                            CHECKF(!strcmp(snapshot(), g_clean[updated]), "%s: the card isn't as it was", cl);
                            if (t_fails > 15)
                                return;
                        }
                }
    printf("bootup: %d runs from arming to the player up again, %d of them with the power going at some change to the card;\n"
           "        without a cut: %d installed, %d where the new h2boot never came up;\n"
           "        %d cuts (an older h2boot in the flash, at its third start of a new one that never comes up) took the menu\n",
           runs, cuts, done, not_started, menus);
    CHECKF(menus > 0 && menus <= 8, "%d cuts took the menu", menus);
}

/* ---------- arming refused: the card as it was ---------- */

static void refusals(void)
{
    static const char *const busy[] = {"/fathom/boot-new", "/fathom/boot-try1", "/fathom/boot-try2", "/fathom/boot-back",
                                       "/fathom/boot-fell-back", "/fathom/boot-install", "/fathom/update/INSTALLING"};
    char *before;
    for (unsigned i = 0; i < sizeof busy / sizeof busy[0]; i++) {
        make_card(true);
        put(busy[i], "x");
        before = snapshot();
        CHECKF(bootup_arm(g_card, 0) == BOOTUP_ERR_BUSY && !strcmp(before, snapshot()), "armed over %s, or the card changed", busy[i]);
    }
    uint8_t b[300];
    /* no kernel, or an h2boot where it should be */
    make_card(true);
    unlink(at("/uImage"));
    before = snapshot();
    CHECK(bootup_arm(g_card, 0) == BOOTUP_ERR_BUSY && !strcmp(before, snapshot()));
    make_card(true);
    put_bytes("/uImage", b, image(b, "h2boot bnew", "the new h2boot"));
    before = snapshot();
    CHECK(bootup_arm(g_card, 0) == BOOTUP_ERR_BUSY && !strcmp(before, snapshot()));

    /* the release's files: none, one missing, one a byte short, a byte long, a bit wrong; a list that says less, or twice */
    static const char *const files[] = {"/fathom/boot/h2boot.txt", "/fathom/boot/h2boot.uimage", "/fathom/boot/bootloader.erosq"};
    bootup_release_t rel;
    make_card(true);
    CHECK(bootup_release(g_card, &rel) == 0 && !strcmp(rel.id, "bnew") && rel.erosq_size == g_tar_len && rel.image_size == g_image_len &&
          rel.erosq_crc == (uint32_t)crc32(0, g_tar, (uInt)g_tar_len) && rel.image_crc == (uint32_t)crc32(0, g_image, (uInt)g_image_len));
    for (int i = 0; i < 3; i++) {
        make_card(true);
        unlink(at(files[i]));
        before = snapshot();
        CHECKF(bootup_release(g_card, &rel) < 0 && bootup_arm(g_card, 0) == BOOTUP_ERR_FILES && !strcmp(before, snapshot()),
               "armed without %s", files[i]);
    }
    for (int how = 0; how < 3; how++)
        for (int which = 0; which < 2; which++) {
            make_card(true);
            const uint8_t *src = which ? g_tar : g_image;
            size_t len = which ? g_tar_len : g_image_len;
            uint8_t *copy = malloc(len + 1);
            memcpy(copy, src, len), copy[len] = 0;
            if (how == 2)
                copy[len - 3] ^= 0x10;
            put_bytes(files[1 + which], copy, how == 0 ? len - 1 : how == 1 ? len + 1 : len);
            free(copy);
            before = snapshot();
            CHECKF(bootup_arm(g_card, 0) == BOOTUP_ERR_FILES && !strcmp(before, snapshot()), "armed with %s %s", files[1 + which],
                   how == 0 ? "a byte short" : how == 1 ? "a byte long" : "a bit wrong");
            CHECKF((bootup_release(g_card, &rel) == 0) == (how == 2), "%s, %d", files[1 + which], how);
        }
    static const char *const lists[] = {
        "", "id=bnew\n", "id=bnew\nerosq=00000000 5\n", "erosq=00000000 5\nuimage=00000000 5\n",
        "id=b new\nerosq=00000000 5\nuimage=00000000 5\n", "id=bnew\nid=bnew\nerosq=00000000 5\nuimage=00000000 5\n",
        "id=bnew\nerosq=0000000 5\nuimage=00000000 5\n", "id=bnew\nerosq=00000000 0\nuimage=00000000 5\n",
        "id=bnew\nerosq=0000000G 5\nuimage=00000000 5\n", "id=1234567890123456789012345\nerosq=00000000 5\nuimage=00000000 5\n",
    };
    for (unsigned i = 0; i < sizeof lists / sizeof lists[0]; i++) {
        make_card(true);
        put("/fathom/boot/h2boot.txt", lists[i]);
        put("/fathom/boot/bootloader.erosq", "12345"), put("/fathom/boot/h2boot.uimage", "12345");
        CHECKF(bootup_release(g_card, &rel) < 0 && bootup_arm(g_card, 0) == BOOTUP_ERR_FILES, "the list \"%s\" is taken", lists[i]);
    }
    /* the image isn't the h2boot the list says: by its name, or no uImage at all */
    for (int how = 0; how < 2; how++) {
        char txt[200];
        make_card(true);
        size_t n = how ? image(b, "h2boot bother", "the new h2boot") : (size_t)snprintf((char *)b, sizeof b, "%0100d", 7);
        put_bytes("/fathom/boot/h2boot.uimage", b, n);
        snprintf(txt, sizeof txt, "id=bnew\nerosq=%08lx %zu\nuimage=%08lx %zu\n", crc32(0, g_tar, (uInt)g_tar_len), g_tar_len,
                 crc32(0, b, (uInt)n), n);
        put("/fathom/boot/h2boot.txt", txt);
        before = snapshot();
        CHECK(bootup_release(g_card, &rel) == 0 && bootup_arm(g_card, 0) == BOOTUP_ERR_FILES && !strcmp(before, snapshot()));
    }

    /* armed: what the card holds for the start */
    make_card(true);
    CHECK(bootup_arm(g_card, 0) == BOOTUP_OK);
    CHECK(what("/uImage") == 'B' && what("/uImage.prev") == 'K' && what("/uImage.older") == 'O');
    CHECK(text_is("/fathom/wifi/modules.older/brcmfmac.ko", "an older module") && !has("/fathom/wifi/modules.prev"));
    CHECK(has("/fathom/boot-new") && !has("/uImage.new"));
    char want[200];
    snprintf(want, sizeof want, "id=bnew\nerosq=%08lx %zu\n", crc32(0, g_tar, (uInt)g_tar_len), g_tar_len);
    CHECK(text_is("/fathom/boot-install", want));
    /* ... which h2boot's own reading takes as asked for */
    struct bi_marker m;
    CHECK(bi_marker_parse(want, strlen(want), &m) == 0 && !strcmp(m.id, "bnew") && m.size == g_tar_len && !m.dry);
    /* ... and not armed twice */
    CHECK(bootup_arm(g_card, 0) == BOOTUP_ERR_BUSY);
    make_card(true);
    CHECK(bootup_arm(g_card, 1) == BOOTUP_OK);
    snprintf(want, sizeof want, "id=bnew\nerosq=%08lx %zu\ndry=1\n", crc32(0, g_tar, (uInt)g_tar_len), g_tar_len);
    CHECK(text_is("/fathom/boot-install", want) && bi_marker_parse(want, strlen(want), &m) == 0 && m.dry);
    /* an exFAT card's count of starts (h2boot's, in place): 0 for this */
    char two[513], zero[513];
    snprintf(two, sizeof two, "fathom-boot-count 1 tries 2\n%483s\n", "");
    snprintf(zero, sizeof zero, "fathom-boot-count 1 tries 0\n%483s\n", "");
    make_card(true);
    put("/fathom/boot-count", two);
    CHECK(bootup_arm(g_card, 0) == BOOTUP_OK && text_is("/fathom/boot-count", zero) == false);
    FILE *f = fopen(at("/fathom/boot-count"), "rb");
    char got[600] = "";
    size_t n = f ? fread(got, 1, sizeof got - 1, f) : 0;
    if (f)
        fclose(f);
    CHECK(n == 512 && !memcmp(got, zero, 512));
}

/* ---------- what a start says, and what is made of it ---------- */

static void words(void)
{
    char id[32], word[32];
    bootup_cmdline("fathom.h2boot=b15ad9d29299 fathom.blinstall=done console=ttyS2 quiet", id, sizeof id, word, sizeof word);
    CHECK_STR(id, "b15ad9d29299");
    CHECK_STR(word, "done");
    bootup_cmdline("fathom.boot=ro,prev fathom.h2boot=bx rd_start=0x81c00000 rd_size=0x3f000 console=ttyS2\n", id, sizeof id, word, sizeof word);
    CHECK_STR(id, "bx");
    CHECK_STR(word, "");
    bootup_cmdline("console=ttyS2 quiet", id, sizeof id, word, sizeof word);            /* (an h2boot from before) */
    CHECK(!id[0] && !word[0]);
    bootup_cmdline("", id, sizeof id, word, sizeof word);
    CHECK(!id[0] && !word[0]);
    /* loaded over USB: said by both kinds of card's start, and read back */
    char front[96];
    h2boot_host_id = "b15ad9d29299";
    h2boot_host_usb = true;
    fathom_chain_words(front, sizeof front, "done");
    CHECK_STR(front, "fathom.h2boot=b15ad9d29299 fathom.blinstall=done fathom.usb=1 ");
    fathom_chain_words(front, sizeof front, NULL);
    CHECK_STR(front, "fathom.h2boot=b15ad9d29299 fathom.usb=1 ");
    h2boot_host_usb = false;
    fathom_chain_words(front, sizeof front, NULL);
    CHECK_STR(front, "fathom.h2boot=b15ad9d29299 ");
    CHECK(bootup_usb("fathom.boot=ro fathom.h2boot=bx fathom.usb=1 console=ttyS2\n"));
    CHECK(bootup_usb("fathom.usb=1"));
    CHECK(!bootup_usb("fathom.h2boot=bx console=ttyS2 quiet") && !bootup_usb("fathom.usb=0") && !bootup_usb("xfathom.usb=1") &&
          !bootup_usb("fathom.usb=12") && !bootup_usb(""));
    /* h2boot's own come first: the same words in the card's own line, after them, aren't taken */
    bootup_cmdline("fathom.h2boot=bflash console=ttyS2 fathom.h2boot=bcard fathom.blinstall=done", id, sizeof id, word, sizeof word);
    CHECK_STR(id, "bflash");
    CHECK_STR(word, "done");            /* (only when h2boot gave none: the card's line is the owner's) */
    bootup_cmdline("xfathom.h2boot=b1 fathom.h2boot= fathom.h2boot=b/2", id, sizeof id, word, sizeof word);
    CHECK(!id[0]);
    bootup_cmdline("fathom.h2boot=1234567890123456789012345", id, sizeof id, word, sizeof word);
    CHECK(!id[0]);

    bootup_release_t rel = {.id = "bnew"};
    CHECK(bootup_differs(&rel, "bnew", "") == 0 && bootup_differs(&rel, "bold", "") == 1 && bootup_differs(&rel, "", "") == 1);
    /* started from the card: the flash has it only when it says so */
    CHECK(bootup_differs(&rel, "bnew", "done") == 0 && bootup_differs(&rel, "bnew", "same") == 0);
    static const char *const no[] = {"dry-differs", "dry-same", "restored", "broken", "stale", "bad-file", "flash-read", "no-load"};
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++)
        CHECKF(bootup_differs(&rel, "bnew", no[i]) == 1, "\"%s\" taken for installed", no[i]);

    /* every word h2boot can give (bootinstall.c's bi_word), as the player reads it */
    static const struct { enum bi_result r; int want; } W[] = {
        {BI_DONE, BOOTUP_DONE}, {BI_SAME, BOOTUP_SAME}, {BI_DRY_SAME, BOOTUP_TRIAL}, {BI_DRY_DIFFERS, BOOTUP_TRIAL},
        {BI_STALE, BOOTUP_UNCHANGED}, {BI_NOT_ME, BOOTUP_UNCHANGED}, {BI_BAD_MARKER, BOOTUP_UNCHANGED}, {BI_NO_FILE, BOOTUP_UNCHANGED},
        {BI_BAD_FILE, BOOTUP_UNCHANGED}, {BI_NO_MEMORY, BOOTUP_UNCHANGED}, {BI_FLASH_READ, BOOTUP_UNCHANGED},
        {BI_RESTORED, BOOTUP_UNCHANGED}, {BI_BROKEN, BOOTUP_BROKEN},
    };
    CHECK(sizeof W / sizeof W[0] == BI_BROKEN + 1);
    for (unsigned i = 0; i < sizeof W / sizeof W[0]; i++) {
        make_card(true);
        CHECK(bootup_arm(g_card, 0) == BOOTUP_OK);
        /* (as h2boot leaves it: the kernel back in place) */
        fathom_boot_root(g_card);
        CHECK(fathom_chain_put_back() == 0);
        int got = bootup_finish(g_card, "bnew", bi_word(W[i].r));
        CHECKF(got == W[i].want, "\"%s\" is read as \"%s\"", bi_word(W[i].r), RESULT[got]);
        CHECK(bootup_finish(g_card, "bnew", bi_word(W[i].r)) == BOOTUP_NONE);            /* (said once) */
    }
    /* nothing armed: nothing looked at but the marker, nothing changed, whatever the word */
    make_card(true);
    put("/uImage.older", "somebody's"), put("/fathom/boot-fell-back", "an update's");
    char *before = snapshot();
    CHECK(bootup_finish(g_card, "bnew", "done") == BOOTUP_NONE && !strcmp(before, snapshot()));

    /* an exFAT card: h2boot starts the kernel beside it as the previous system, and Linux puts it in place
     * (cardboot.sh, cardboot_finish): the new h2boot set aside as uImage.failed, boot-fell-back said */
    make_card(true);
    char *clean = snapshot();
    static char keep[16384];
    snprintf(keep, sizeof keep, "%s", clean);
    CHECK(bootup_arm(g_card, 0) == BOOTUP_OK);
    CHECK(renameat(AT_FDCWD, at("/uImage"), AT_FDCWD, at("/uImage.failed")) == 0);
    CHECK(renameat(AT_FDCWD, at("/uImage.prev"), AT_FDCWD, at("/uImage")) == 0);
    put("/fathom/boot-fell-back", "the new system didn't start: the previous one is back\n");
    unlinkat(AT_FDCWD, at("/fathom/boot-new"), 0);
    CHECK(bootup_finish(g_card, "bnew", "done") == BOOTUP_DONE);
    CHECKF(!strcmp(keep, snapshot()), "after an exFAT card's way: the card isn't as it was");
    /* ... a kernel that failed before all this isn't the new h2boot: kept */
    make_card(true);
    uint8_t b[300];
    put_bytes("/uImage.failed", b, image(b, "Linux-6.18.70", "a kernel that didn't start"));
    CHECK(bootup_arm(g_card, 0) == BOOTUP_OK);
    fathom_boot_root(g_card);
    CHECK(fathom_chain_put_back() == 0 && bootup_finish(g_card, "bnew", "done") == BOOTUP_DONE && what("/uImage.failed") == '?');

    /* cleared up by a start that lost the word (the power went while the player cleared up after "done"):
     * the h2boot that started this one is the release's, so it is in the flash */
    make_card(true);
    CHECK(bootup_arm(g_card, 0) == BOOTUP_OK && fathom_chain_put_back() == 0);
    CHECK(bootup_finish(g_card, "bnew", "") == BOOTUP_DONE);
    make_card(true);
    CHECK(bootup_arm(g_card, 0) == BOOTUP_OK && fathom_chain_put_back() == 0);
    CHECK(bootup_finish(g_card, "bold", "") == BOOTUP_NOT_STARTED);
    make_card(true);
    CHECK(bootup_arm(g_card, 0) == BOOTUP_OK && fathom_chain_put_back() == 0);
    CHECK(bootup_finish(g_card, "", "") == BOOTUP_NOT_STARTED);
    /* the new h2boot started from the card, but its own menu's "Linux (previous system)" was taken (Vol+ held,
     * or a start over USB): it said nothing, and wrote nothing; its id on the command line all the same */
    make_card(true);
    CHECK(bootup_arm(g_card, 0) == BOOTUP_OK);
    fathom_boot_root(g_card);
    CHECK(fathom_boot_fall_back_asked() == 0 && what("/uImage") == 'K');
    CHECKF(bootup_finish(g_card, "bnew", "") == BOOTUP_NOT_STARTED, "the menu's previous system taken for an update");
    CHECK(what("/uImage") == 'K' && !has("/uImage.failed") && !has("/fathom/boot-install"));
}

/* ---------- cards nothing here leaves, and a card that fails ---------- */

static void odd_cards(void)
{
    static char clean[16384];
    uint8_t b[300];
    g_flash_patched = 1, g_dry = 0;

    /* The new h2boot as /uImage and asked for, but no update's marker to count its starts by (taken off the card
     * by hand, or by an h2boot from before this at a cut): the flash's one doesn't start what it couldn't stop
     * starting; the kernel goes back, and the player says nothing has changed */
    make_card(true);
    snprintf(clean, sizeof clean, "%s", snapshot());
    CHECK(s_arm() == BOOTUP_OK);
    unlinkat(AT_FDCWD, at("/fathom/boot-new"), 0);
    int s = h2boot_start("bold");
    CHECKF(s == R_LINUX && !strcmp(sh->word, "stale") && what("/uImage") == 'K' && !has("/uImage.prev"),
           "asked for, not on trial: start %d, word \"%s\", /uImage '%c'", s, sh->word, what("/uImage"));
    CHECK(s_player() == BOOTUP_UNCHANGED && !strcmp(clean, snapshot()) && sh->flash_writes == 0);

    /* This very h2boot as /uImage and nothing asking for it: "stale", the flash not so much as opened */
    make_card(true);
    CHECK(s_arm() == BOOTUP_OK);
    unlinkat(AT_FDCWD, at("/fathom/boot-install"), 0);
    int inits = g_nand_inits;
    s = h2boot_start("bnew");
    CHECKF(s == R_LINUX && !strcmp(sh->word, "stale") && what("/uImage") == 'K' && g_nand_inits == inits && sh->flash_writes == 0,
           "mine, not asked for: start %d, word \"%s\", the flash opened %d times", s, sh->word, g_nand_inits - inits);

    /* ... and with a marker that asks for another one: "not-me", the flash not opened either */
    make_card(true);
    CHECK(s_arm() == BOOTUP_OK);
    put("/fathom/boot-install", "id=bother\nerosq=00000000 1024\n");
    inits = g_nand_inits;
    s = h2boot_start("bnew");
    CHECKF(s == R_LINUX && !strcmp(sh->word, "not-me") && what("/uImage") == 'K' && g_nand_inits == inits && sh->flash_writes == 0,
           "mine, another asked for: start %d, word \"%s\", the flash opened %d times", s, sh->word, g_nand_inits - inits);
    CHECK(s_player() == BOOTUP_UNCHANGED);

    /* The new h2boot's image damaged on the card after it was checked (its name whole, its body not): the
     * flash's one can't load it, puts the kernel back at once and says so; nothing set aside, nothing said of a
     * system that didn't start */
    make_card(true);
    snprintf(clean, sizeof clean, "%s", snapshot());
    CHECK(s_arm() == BOOTUP_OK);
    put_bytes("/uImage", b, image(b, "h2boot bnew", "a damaged one"));
    s = h2boot_start("bold");
    CHECKF(s == R_LINUX && !strcmp(sh->word, "no-load") && what("/uImage") == 'K' && !has("/uImage.failed") &&
           !has("/fathom/boot-fell-back") && !has("/fathom/boot-try1"),
           "an image that doesn't load: start %d, word \"%s\", /uImage '%c'", s, sh->word, what("/uImage"));
    CHECK(s_player() == BOOTUP_UNCHANGED && !strcmp(clean, snapshot()));

    /* A card that fails while the player sets it up: each rename in turn refused. Not armed, and the card as it
     * was: no marker left to count starts by, the kernel where it was. */
    static const char *const refused[] = {"/uImage.older", "/modules.older", "/uImage.prev", "/uImage"};
    for (unsigned i = 0; i < sizeof refused / sizeof refused[0]; i++) {
        make_card(true);
        snprintf(clean, sizeof clean, "%s", snapshot());
        g_no_rename_to = refused[i];
        int r = s_arm();
        g_no_rename_to = NULL;
        CHECKF(r == BOOTUP_ERR_WRITE && !has("/fathom/boot-new") && !has("/uImage.new") &&
               (what("/uImage") == 'K' || (what("/uImage") == '-' && what("/uImage.prev") == 'K')),
               "armed (%d) with the rename onto %s refused, or left: /uImage '%c', beside it '%c'", r, refused[i], what("/uImage"),
               what("/uImage.prev"));
        /* What the card refused to undo as well is left for the next start, the marker with it (so nothing
         * else is armed over it): the kernel from before the last update isn't lost for it */
        bool left = strcmp(clean, snapshot()) != 0;
        CHECKF(left == (i >= 2) && left == has("/fathom/boot-install"), "the rename onto %s refused: left %d, the marker %d",
               refused[i], left, has("/fathom/boot-install"));
        if (left) {
            CHECK(what("/uImage.older") == 'O' && s_arm() == BOOTUP_ERR_BUSY);
            s = h2boot_start("bold");
            CHECKF(s == R_LINUX && what("/uImage") == 'K', "after it: start %d, /uImage '%c'", s, what("/uImage"));
            sh->running[0] = '\0';
            CHECK(s_player() == BOOTUP_NOT_STARTED && s_player() == BOOTUP_NONE);
        }
        CHECKF(!strcmp(clean, snapshot()), "the rename onto %s refused: the card isn't as it was", refused[i]);
    }

    /* The card won't take the kernel's rename back into place once the new h2boot has written the flash (gone
     * read-only, or the rename alone refused): /uImage.prev started where it is, rather than the menu; the
     * player, with the card taking writes again, puts it back and says the bootloader is updated */
    for (int ro = 0; ro < 2; ro++) {
        make_card(true);
        g_flash_patched = 1, g_dry = 0;
        CHECK(s_arm() == BOOTUP_OK && s_flash() == R_CHAIN);
        g_no_rename_to = "/uImage";
        g_no_unlink = ro ? "/uImage" : NULL;
        s = s_chain();
        g_no_rename_to = g_no_unlink = NULL;
        CHECKF(s == R_LINUX && g_started && !strcmp(g_started, "/uImage.prev") && what("/uImage.prev") == 'K' &&
               what("/uImage") == (ro ? 'B' : '-') && flash_is_new() && !strcmp(sh->word, "done"),
               "the put-back refused (%d): start %d from %s, /uImage '%c', word \"%s\"", ro, s, g_started ? g_started : "-",
               what("/uImage"), sh->word);
        CHECKF(s_player() == BOOTUP_DONE && what("/uImage") == 'K' && what("/uImage.prev") == 'O',
               "the put-back refused (%d): after the player, /uImage '%c', beside it '%c'", ro, what("/uImage"),
               what("/uImage.prev"));
    }

    /* The player up with the card still as it was armed (an exFAT card whose Linux couldn't move the files, a
     * kernel started some other way), or with no /uImage at all: the kernel back in its place, all as it was */
    for (int gone = 0; gone < 2; gone++) {
        make_card(true);
        snprintf(clean, sizeof clean, "%s", snapshot());
        CHECK(s_arm() == BOOTUP_OK);
        if (gone)
            unlinkat(AT_FDCWD, at("/uImage"), 0);
        unlinkat(AT_FDCWD, at("/fathom/boot-new"), 0);
        CHECK(bootup_finish(g_card, "bold", "") == BOOTUP_NOT_STARTED);
        CHECKF(!strcmp(clean, snapshot()), "the player up on an armed card (%s): the card isn't as it was",
               gone ? "no /uImage" : "the h2boot as /uImage");
    }
}

/* ---------- the files a bootloader build made here, if there is one ---------- */

static void real_files(void)
{
    static const char *const names[] = {"h2boot.txt", "h2boot.uimage", "bootloader.erosq"};
    static uint8_t buf[300 * 1024];
    make_card(true);
    for (int i = 0; i < 3; i++) {
        char p[300];
        snprintf(p, sizeof p, "build/bootloader/boot/%s", names[i]);
        FILE *f = fopen(p, "rb");
        if (!f) {
            printf("bootup: no build/bootloader/boot here: a build's own files not tried\n");
            return;
        }
        size_t n = fread(buf, 1, sizeof buf, f);
        fclose(f);
        snprintf(p, sizeof p, "/fathom/boot/%s", names[i]);
        put_bytes(p, buf, n);
    }
    bootup_release_t rel;
    CHECK(bootup_release(g_card, &rel) == 0);
    CHECK(bootup_arm(g_card, 0) == BOOTUP_OK);
    /* started by an h2boot from before, it finds itself and the marker, and writes the flash from the build's own tar */
    fathom_boot_root(g_card);
    const char *word = NULL;
    h2boot_host_id = rel.id;
    CHECK(fathom_chain_fat(&word) == 0 && word && !strcmp(word, "done"));
    CHECK(bootup_finish(g_card, rel.id, word) == BOOTUP_DONE);
    FILE *f = fopen("build/bootloader/erosqnative_v4/bootloader.ucl", "rb");
    if (f) {
        size_t n = fread(buf, 1, sizeof buf, f);
        fclose(f);
        CHECKF(n > 0 && n <= 102 * 1024 && !memcmp(sh->flash + 0x6800, buf, n) && sh->flash[0x6800 + n] == 0xff,
               "the flash at 0x6800 isn't the build's bootloader.ucl (%zu bytes)", n);
    }
    f = fopen("build/bootloader/erosqnative_v4/spl.erosq", "rb");
    if (f) {
        size_t n = fread(buf, 1, sizeof buf, f);
        fclose(f);
        CHECKF(n > 0 && n <= 12 * 1024 && !memcmp(sh->flash, buf, n), "the flash at 0 isn't the build's SPL (%zu bytes)", n);
    }
    printf("bootup: build/bootloader/boot (h2boot %s) armed, installed into the flash as the test holds it, and cleared up\n", rel.id);
}

int main(void)
{
    sh = mmap(NULL, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    if (sh == MAP_FAILED)
        return 1;
    t_mkdtemp(g_tmp, sizeof g_tmp, "fathom-bootup");
    snprintf(g_card, sizeof g_card, "%s/card", g_tmp);
    fathom_boot_root(g_card);
    g_onto = &sh->onto;
    make_release_files();
    words();
    refusals();
    whole_runs();
    odd_cards();
    real_files();
    CHECKF(sh->onto == 0, "%d renames onto a name that was there", sh->onto);
    update_remove_tree(g_tmp);
    return t_result();
}

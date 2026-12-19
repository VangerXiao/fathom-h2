/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * h2boot's fallback to the previous kernel (bootloader/fathom/bootpick.c),
 * the same code on a folder standing in for the card: an update's kernel
 * tried twice, then the one before put back with its Wi-Fi modules.
 */
#define _DEFAULT_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../bootloader/fathom/bootpick.h"
#include "test_util.h"

static char g_root[400];
static int g_onto;      /* renames onto a name that was there */

/* The power going before a rename: -1 never, 0 before the next one, 1 before
 * the one after it... (in a child, which stops there with 99) */
static int g_renames_left = -1;

int rename(const char *a, const char *b)
{
    struct stat st;
    if (g_renames_left == 0) _exit(99);
    if (g_renames_left > 0) g_renames_left--;
    /* (never onto a name that is there: a card's file system may refuse it, or keep both) */
    if (lstat(b, &st) == 0) {
        g_onto++;
        return -1;
    }
    return renameat(AT_FDCWD, a, AT_FDCWD, b);
}

static const char *at(const char *rel)
{
    static char p[4][600];
    static int k;
    k = (k + 1) % 4;
    snprintf(p[k], sizeof p[k], "%s%s", g_root, rel);
    return p[k];
}

static void put(const char *rel, const char *text)
{
    if (t_write_text(at(rel), text)) { printf("FAIL: can't write %s\n", rel); exit(1); }
}

static int is(const char *rel, const char *text)
{
    char b[200] = "";
    FILE *f = fopen(at(rel), "rb");
    if (!f) return 0;
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = '\0';
    return !strcmp(b, text);
}

static int has(const char *rel) { struct stat st; return stat(at(rel), &st) == 0; }

/* (what a file holds, or "" if there is none) */
static const char *content(const char *rel)
{
    static char b[200];
    b[0] = '\0';
    FILE *f = fopen(at(rel), "rb");
    if (!f) return b;
    b[fread(b, 1, sizeof b - 1, f)] = '\0';
    fclose(f);
    return b;
}

/* A card just updated: new kernel and modules, the old ones beside them */
static void card(int with_prev, int with_mods_prev)
{
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s/fathom/wifi/modules'", g_root, g_root);
    if (system(cmd)) {}
    put("/uImage", "new kernel");
    put("/fathom/wifi/modules/brcmfmac.ko", "new module");
    put("/fathom/wifi/modules/cfg80211.ko", "new module 2");
    if (with_prev) put("/uImage.prev", "old kernel");
    if (with_mods_prev) {
        mkdir(at("/fathom/wifi/modules.prev"), 0755);
        put("/fathom/wifi/modules.prev/brcmfmac.ko", "old module");
        put("/fathom/wifi/modules.prev/cfg80211.ko", "old module 2");
    }
    put("/fathom/boot-new", "a new kernel\n");
}

/* A card h2boot only reads: which image, and what it tells Linux. `seen`
 * as letters: n boot-new, 1 boot-try1, 2 boot-try2, b boot-back, m the menu,
 * s stuck (two starts in a row that Linux never saw, by h2boot's own count). */
static unsigned seen_of(const char *letters)
{
    unsigned s = 0;
    for (; *letters; letters++)
        s |= *letters == 'n' ? FATHOM_BOOT_NEW : *letters == '1' ? FATHOM_BOOT_TRY1 : *letters == '2' ? FATHOM_BOOT_TRY2
           : *letters == 'b' ? FATHOM_BOOT_BACK : *letters == 'm' ? FATHOM_BOOT_ASKED : *letters == 's' ? FATHOM_BOOT_STUCK : 0;
    return s;
}

static void read_only(void)
{
    static const struct {
        const char *seen;
        int image_loads, prev_loads;
        const char *image, *word;           /* NULL: nothing to start */
    } rows[] = {
        /* no update waiting */
        {"", 1, 1, "/uImage", "fathom.boot=ro"},
        {"", 1, 0, "/uImage", "fathom.boot=ro"},
        /* an update's kernel: two starts, the third is the one before */
        {"n", 1, 1, "/uImage", "fathom.boot=ro"},
        {"1", 1, 1, "/uImage", "fathom.boot=ro"},
        {"2", 1, 1, "/uImage.prev", "fathom.boot=ro,prev"},
        /* ...with nothing to go back to, or one that won't load: the new one, and said so */
        {"2", 1, 0, "/uImage", "fathom.boot=ro"},
        /* a marker left by an earlier update doesn't count against this one */
        {"n2", 1, 1, "/uImage", "fathom.boot=ro"},
        {"12", 1, 1, "/uImage", "fathom.boot=ro"},
        {"n12", 1, 1, "/uImage", "fathom.boot=ro"},
        /* going back has begun: the previous one whatever else is there, while there is one */
        {"b", 1, 1, "/uImage.prev", "fathom.boot=ro,prev"},
        {"nb", 1, 1, "/uImage.prev", "fathom.boot=ro,prev"},
        {"2b", 1, 1, "/uImage.prev", "fathom.boot=ro,prev"},
        {"2b", 0, 1, "/uImage.prev", "fathom.boot=ro,prev"},      /* (cut between the two renames: no /uImage) */
        {"2b", 1, 0, "/uImage", "fathom.boot=ro"},                /* (renamed already: /uImage is it) */
        /* the menu's "Linux (previous system)" */
        {"m", 1, 1, "/uImage.prev", "fathom.boot=ro,prev,asked"},
        {"nm", 1, 1, "/uImage.prev", "fathom.boot=ro,prev,asked"},
        {"m", 1, 0, "/uImage", "fathom.boot=ro"},
        {"m", 1, 0, "/uImage", "fathom.boot=ro"},
        /* the update's kernel twice didn't get Linux as far as the card: the one before */
        {"ns", 1, 1, "/uImage.prev", "fathom.boot=ro,prev"},
        {"1s", 1, 1, "/uImage.prev", "fathom.boot=ro,prev"},
        {"n2s", 1, 1, "/uImage.prev", "fathom.boot=ro,prev"},
        {"ns", 1, 0, "/uImage", "fathom.boot=ro"},                /* (nothing to go back to) */
        /* /uImage won't load at all: the one before, at once */
        {"", 0, 1, "/uImage.prev", "fathom.boot=ro,prev"},
        {"n", 0, 1, "/uImage.prev", "fathom.boot=ro,prev"},
        /* neither */
        {"", 0, 0, NULL, NULL},
        {"2", 0, 0, NULL, NULL},
        {"bm", 0, 0, NULL, NULL},
    };
    for (size_t i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        const char *image = "unset", *word = "unset";
        int rc = fathom_boot_ro_pick(seen_of(rows[i].seen), rows[i].image_loads, rows[i].prev_loads, &image, &word);
        if (!rows[i].image)
            CHECKF(rc == -1 && !strcmp(image, "unset") && !strcmp(word, "unset"), "read-only, seen \"%s\": %d", rows[i].seen, rc);
        else
            CHECKF(rc == 0 && !strcmp(image, rows[i].image) && !strcmp(word, rows[i].word), "read-only, seen \"%s\" (%d %d): %d, %s, %s",
                   rows[i].seen, rows[i].image_loads, rows[i].prev_loads, rc, image, word);
    }

    /* every combination: the two images in one order or the other, the
     * previous first exactly when asked, begun, or boot-try2 alone of the
     * three; and what starts is the first that loads, the word by its name */
    for (unsigned seen = 0; seen < 64; seen++) {
        const char *order[2] = {NULL, NULL};
        fathom_boot_ro_order(seen, order);
        int prev_first = (seen & 32) || (seen & 16) || (seen & 8) || (seen & 7) == 4;
        /* h2boot's own count applies to a start of the update's own kernel
         * and to no other: one of its markers there, nothing sending the
         * start to the previous system */
        CHECKF(fathom_boot_ro_trial(seen) == ((seen & 7) && !prev_first), "read-only, on trial for %u: %d", seen,
               fathom_boot_ro_trial(seen));
        CHECKF(order[0] && order[1] && !strcmp(order[0], prev_first ? "/uImage.prev" : "/uImage")
               && !strcmp(order[1], prev_first ? "/uImage" : "/uImage.prev"), "read-only, order for %u", seen);
        for (int loads = 0; loads < 4; loads++) {
            const char *image = NULL, *word = NULL;
            int rc = fathom_boot_ro_pick(seen, loads & 1, loads >> 1, &image, &word);
            int first_loads = prev_first ? loads >> 1 : loads & 1;
            if (!loads) { CHECKF(rc == -1, "read-only, %u: nothing loads", seen); continue; }
            /* (",asked" only on the previous system, and only when the menu sent the start there) */
            int asked = (seen & 16) && image && !strcmp(image, "/uImage.prev");
            CHECKF(rc == 0 && image == order[first_loads ? 0 : 1] && word
                   && !strcmp(word, asked ? "fathom.boot=ro,prev,asked" : fathom_boot_ro_word(image)), "read-only, %u, loads %d", seen, loads);
        }
    }
    CHECK(FATHOM_BOOT_STARTS == 2);         /* (as many as Linux's count gives: boot-new, boot-try1) */
    /* the word goes by the name, not by the pointer; anything else is "ro" */
    char name[] = "/uImage.prev";
    CHECK_STR(fathom_boot_ro_word(name), "fathom.boot=ro,prev");
    CHECK_STR(fathom_boot_ro_word("/uImage"), "fathom.boot=ro");
    CHECK_STR(fathom_boot_ro_word(NULL), "fathom.boot=ro");
}

int main(void)
{
    read_only();
    snprintf(g_root, sizeof g_root, "%s/fathom-bootpick-%d", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (int)getpid());
    fathom_boot_root(g_root);

    /* the new kernel starts and the player gets up (deleting the marker) */
    card(1, 1);
    CHECK(fathom_boot_pick() == 0 && is("/uImage", "new kernel") && has("/fathom/boot-try1") && !has("/fathom/boot-new"));
    unlink(at("/fathom/boot-try1"));               /* (the player) */
    CHECK(fathom_boot_pick() == 0 && is("/uImage", "new kernel") && !has("/fathom/boot-fell-back"));

    /* the power went during the first start: a second try, then it works */
    card(1, 1);
    CHECK(fathom_boot_pick() == 0);
    CHECK(fathom_boot_pick() == 0 && has("/fathom/boot-try2") && !has("/fathom/boot-try1") && is("/uImage", "new kernel"));
    unlink(at("/fathom/boot-try2"));
    CHECK(fathom_boot_pick() == 0 && is("/uImage", "new kernel"));

    /* it never gets up: the third start goes back to the kernel and modules before */
    card(1, 1);
    CHECK(fathom_boot_pick() == 0);
    CHECK(fathom_boot_pick() == 0);
    CHECK(fathom_boot_pick() == 1);
    CHECK(is("/uImage", "old kernel") && is("/uImage.failed", "new kernel") && !has("/uImage.prev"));
    CHECK(is("/fathom/wifi/modules/brcmfmac.ko", "old module") && is("/fathom/wifi/modules/cfg80211.ko", "old module 2"));
    CHECK(is("/fathom/wifi/modules.failed/brcmfmac.ko", "new module") && !has("/fathom/wifi/modules.prev"));
    CHECK(has("/fathom/boot-fell-back") && !has("/fathom/boot-try1") && !has("/fathom/boot-try2"));
    /* and the starts after it: the old kernel, nothing more moved */
    unlink(at("/fathom/boot-fell-back"));
    CHECK(fathom_boot_pick() == 0 && is("/uImage", "old kernel") && is("/fathom/wifi/modules/brcmfmac.ko", "old module"));

    /* an update from before modules were kept: the kernel alone goes back */
    card(1, 0);
    fathom_boot_pick(), fathom_boot_pick();
    CHECK(fathom_boot_pick() == 1 && is("/uImage", "old kernel") && is("/fathom/wifi/modules/brcmfmac.ko", "new module"));

    /* no kernel to go back to: the new one stays, tried every time */
    card(0, 1);
    fathom_boot_pick(), fathom_boot_pick();
    CHECK(fathom_boot_pick() == 0 && is("/uImage", "new kernel") && !has("/fathom/boot-fell-back"));

    /* /uImage won't load at all: back at once */
    card(1, 1);
    CHECK(fathom_boot_pick() == 0);
    CHECK(fathom_boot_fall_back() == 0 && is("/uImage", "old kernel") && !has("/fathom/boot-try1"));
    CHECK(is("/fathom/wifi/modules/brcmfmac.ko", "old module") && has("/fathom/boot-fell-back"));
    CHECK(strncmp(content("/fathom/boot-fell-back"), "asked", 5));
    /* a second fallback later replaces the first one's leftovers */
    put("/uImage.prev", "older kernel");
    mkdir(at("/fathom/wifi/modules.prev"), 0755);
    put("/fathom/wifi/modules.prev/brcmfmac.ko", "older module");
    CHECK(fathom_boot_fall_back() == 0 && is("/uImage", "older kernel") && is("/uImage.failed", "old kernel"));
    CHECK(is("/fathom/wifi/modules.failed/brcmfmac.ko", "old module") && is("/fathom/wifi/modules.failed/cfg80211.ko", "old module 2"));

    /* the menu's "Linux (previous system)": the same, and the note says it was asked for */
    card(1, 1);
    CHECK(fathom_boot_fall_back_asked() == 0 && is("/uImage", "old kernel") && !has("/fathom/boot-try1"));
    CHECK(!strncmp(content("/fathom/boot-fell-back"), "asked", 5));

    /* a card copied by hand: no markers, nothing touched */
    card(1, 1);
    unlink(at("/fathom/boot-new"));
    CHECK(fathom_boot_pick() == 0 && is("/uImage", "new kernel") && is("/uImage.prev", "old kernel"));
    /* not a Fathom card */
    char cmd[600];
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s'", g_root, g_root);
    if (system(cmd)) {}
    put("/uImage", "someone's kernel");
    CHECK(fathom_boot_pick() == 0 && fathom_boot_fall_back() == -1 && is("/uImage", "someone's kernel"));

    t_rm_rf(g_root);
    /* ---- /uImage is an h2boot that has had its start (bootinstall.c): the kernel back ---- */
    for (int marker = 0; marker < 4; marker++) {
        static const char *const M[] = {"/fathom/boot-new", "/fathom/boot-try1", "/fathom/boot-try2", NULL};
        card(1, 0);
        unlink(at("/fathom/boot-new"));
        put("/uImage", "an h2boot"), put("/uImage.prev", "the kernel");
        CHECK(fathom_boot_on_trial() == 0);
        if (M[marker]) {
            put(M[marker], "");
            CHECKF(fathom_boot_on_trial() == 1, "%s isn't a trial", M[marker]);
        }
        CHECK(fathom_chain_put_back() == 0);
        CHECK(is("/uImage", "the kernel") && !has("/uImage.prev") && !has("/uImage.failed"));
        CHECK(!has("/fathom/boot-new") && !has("/fathom/boot-try1") && !has("/fathom/boot-try2") && !has("/fathom/boot-fell-back"));
        /* the modules are the kernel's own: not touched */
        CHECK(is("/fathom/wifi/modules/brcmfmac.ko", "new module") && !has("/fathom/wifi/modules.failed"));
        /* and the start after it is an ordinary one */
        CHECK(fathom_boot_on_trial() == 0 && fathom_boot_pick() == 0 && is("/uImage", "the kernel"));
    }
    /* The third start of an update that doesn't come up, with the power
     * going before each of the way back's renames in turn (a child that
     * stops there). Whatever it left, the starts after it end with the
     * kernel from before in place: the marker goes only once the files are
     * back. (Up to 0.28.0 it went first, and a cut before the first rename
     * left the new kernel in place for good.) */
    for (int mods = 0; mods < 2; mods++) {
        for (int cut = 0; cut < 6; cut++) {
            card(1, mods);
            unlink(at("/fathom/boot-new"));
            put("/fathom/boot-try2", "");
            fflush(NULL);
            pid_t pid = fork();
            if (pid == 0) {
                g_renames_left = cut;
                fathom_boot_pick();
                _exit(0);
            }
            int st = 0;
            waitpid(pid, &st, 0);
            int was_cut = WIFEXITED(st) && WEXITSTATUS(st) == 99;
            /* the start after it, and no more than that */
            if (was_cut) {
                fathom_boot_pick();
                /* (no /uImage: it can't be loaded, and boot_linux() goes back at once) */
                if (!has("/uImage")) fathom_boot_fall_back();
            }
            CHECKF(is("/uImage", "old kernel") && !has("/fathom/boot-try2") && !has("/uImage.prev"),
                   "the third start %s rename %d: /uImage is%s the kernel from before, boot-try2 %s", was_cut ? "cut before" : "whole, under",
                   cut + 1, is("/uImage", "old kernel") ? "" : " not", has("/fathom/boot-try2") ? "left" : "gone");
            /* ... with its own modules, the update's set aside, and the player told (a cut after the kernel
             * went back stopped there for good: the old kernel with the new modules, nothing said) */
            CHECKF(is("/uImage.failed", "new kernel"), "cut before rename %d: the update's kernel not kept aside", cut + 1);
            CHECKF(!mods || (is("/fathom/wifi/modules/brcmfmac.ko", "old module") && is("/fathom/wifi/modules.failed/brcmfmac.ko", "new module") &&
                             !has("/fathom/wifi/modules.prev")),
                   "cut before rename %d: the modules not the old kernel's", cut + 1);
            CHECKF(has("/fathom/boot-fell-back"), "cut before rename %d: nothing said", cut + 1);
            unlink(at("/fathom/boot-fell-back"));
            CHECKF(was_cut || cut >= (mods ? 4 : 2), "the way back has only %d renames", cut);
            if (!was_cut) break;
        }
    }
    /* no kernel beside it: nothing changed, the markers neither */
    card(0, 0);
    put("/uImage", "an h2boot");
    CHECK(fathom_chain_put_back() < 0 && is("/uImage", "an h2boot") && has("/fathom/boot-new"));
    /* cut between the two renames (no /uImage, the kernel still beside it):
     * the next start can't load /uImage and goes back to it at once */
    card(1, 0);
    unlink(at("/uImage"));
    put("/uImage.prev", "the kernel");
    CHECK(fathom_boot_fall_back() == 0 && is("/uImage", "the kernel") && !has("/uImage.prev") && !has("/uImage.failed"));
    /* an h2boot that never comes up, started by one that counts: the third
     * start puts the kernel back, and the modules stay (the player set the
     * older ones aside: no modules.prev) */
    card(1, 0);
    put("/uImage", "an h2boot"), put("/uImage.prev", "the kernel");
    CHECK(fathom_boot_pick() == 0 && fathom_boot_pick() == 0 && fathom_boot_pick() == 1);
    CHECK(is("/uImage", "the kernel") && is("/uImage.failed", "an h2boot") && has("/fathom/boot-fell-back"));
    CHECK(is("/fathom/wifi/modules/brcmfmac.ko", "new module") && !has("/fathom/wifi/modules.failed"));

    CHECKF(g_onto == 0, "%d renames onto a name that was there", g_onto);
    return t_result();
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * h2boot (Fathom): going back to the previous kernel when an update's won't
 * start.
 *
 * An update over Wi-Fi (app/net/update.c) keeps the kernel it replaces as
 * /uImage.prev and its Wi-Fi modules as /fathom/wifi/modules.prev (the old
 * kernel can load only its own), and leaves /fathom/boot-new. At each start
 * that marker moves on, boot-new to boot-try1 to boot-try2; the player
 * deletes it once it's up. So a third start that finds boot-try2 means the
 * new kernel twice didn't get as far as the player (a panic restarts the H2
 * by itself; a hang needs Power held): the kernel and modules from before go
 * back in place, the new ones kept as .failed, and /fathom/boot-fell-back
 * tells the player to say so. Two tries, so that the power going during the
 * first start doesn't undo a good update.
 *
 * Without the markers (a card copied by hand) nothing changes: /uImage.
 *
 * All of that writes to the card. On one h2boot only reads (exFAT) it picks
 * the kernel from the same markers without touching them, and tells Linux
 * which it started; Linux moves the markers and the files (the last part of
 * this file, and usr/lib/fathom/cardboot.sh).
 *
 * Written against the calls Rockbox's file API and POSIX share, so the same
 * code runs in tests/test_bootpick.c (BOOTPICK_HOST).
 */
#include "bootpick.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#ifdef BOOTPICK_HOST
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#define BP_CREATE(p) open((p), O_WRONLY | O_CREAT | O_TRUNC, 0644)
static char bp_root[200];
void fathom_boot_root(const char *root) { snprintf(bp_root, sizeof bp_root, "%s", root); }
const char *fathom_boot_root_dir(void) { return bp_root; }
#else
#include "file.h"
#include "dir.h"
#define BP_CREATE(p) open((p), O_WRONLY | O_CREAT | O_TRUNC)
static const char bp_root[] = "";
#endif

#define NEW   "/fathom/boot-new"
#define TRY1  "/fathom/boot-try1"
#define TRY2  "/fathom/boot-try2"
#define FELL  "/fathom/boot-fell-back"
#define MODS  "/fathom/wifi/modules"

static void at(char *out, size_t cap, const char *rel) { snprintf(out, cap, "%s%s", bp_root, rel); }

static bool has_file(const char *rel)
{
    char p[256];
    at(p, sizeof p, rel);
    int fd = open(p, O_RDONLY);
    if(fd < 0)
        return false;
    close(fd);
    return true;
}

static bool has_dir(const char *rel)
{
    char p[256];
    at(p, sizeof p, rel);
    DIR *d = opendir(p);
    if(!d)
        return false;
    closedir(d);
    return true;
}

static int mv(const char *from, const char *to)
{
    char a[256], b[256];
    at(a, sizeof a, from);
    at(b, sizeof b, to);
    return rename(a, b);
}

static void rm(const char *rel)
{
    char p[256];
    at(p, sizeof p, rel);
    remove(p);
}

/* A folder of files (the modules: no folders inside), and the folder */
static void rm_dir(const char *rel)
{
    char p[256], f[320];
    at(p, sizeof p, rel);
    DIR *d = opendir(p);
    if(!d)
        return;
    struct dirent *e;
    while((e = readdir(d))) {
        if(!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        snprintf(f, sizeof f, "%s/%s", p, e->d_name);
        remove(f);
    }
    closedir(d);
    rmdir(p);
}

static void mark(const char *rel, const char *text)
{
    char p[256];
    at(p, sizeof p, rel);
    int fd = BP_CREATE(p);
    if(fd < 0)
        return;
    if(write(fd, text, strlen(text)) < 0) { /* (the fallback itself is done) */ }
    close(fd);
}

/* The kernel and its modules from before the update back in place, and the
 * player told why (the note's first word: "asked" when the menu asked for it) */
/* The modules from before the update in place: also after a cut between the
 * two renames (no modules, the old ones beside them) */
static void modules_back(void)
{
    if(!has_dir(MODS ".prev"))
        return;
    if(!has_dir(MODS)) {
        mv(MODS ".prev", MODS);
        return;
    }
    rm_dir(MODS ".failed");
    if(mv(MODS, MODS ".failed") == 0 && mv(MODS ".prev", MODS) < 0)
        mv(MODS ".failed", MODS);
}

static int fall_back(const char *why)
{
    if(!has_file("/uImage.prev"))
        return -1;
    /* (no /uImage: a cut after it was set aside, and uImage.failed is the
     * update's kernel, kept) */
    if(has_file("/uImage")) {
        rm("/uImage.failed");
        if(mv("/uImage", "/uImage.failed") < 0)
            return -1;
    }
    if(mv("/uImage.prev", "/uImage") < 0) {
        mv("/uImage.failed", "/uImage");          /* (as it was) */
        return -1;
    }
    modules_back();
    mark(FELL, why);
    return 0;
}

int fathom_boot_pick(void)
{
    if(!has_dir("/fathom"))                       /* not a Fathom card */
        return 0;
    if(has_file(NEW)) {
        rm(TRY1);
        mv(NEW, TRY1);
        return 0;
    }
    if(has_file(TRY1)) {
        rm(TRY2);
        mv(TRY1, TRY2);
        return 0;
    }
    if(has_file(TRY2)) {
        /* The files first, the marker after: with the marker gone first (as
         * it was up to 0.28.0), a cut between the two left a system that
         * doesn't start with nothing to say so, started for ever after
         * (tests/test_bootup.c found it). A cut inside fall_back(): this
         * again at the next start, which goes on where it stopped (the
         * kernel's renames by fall_back(), the modules and the note after
         * the kernel went back below). */
        static const char why[] = "the new kernel didn't start twice: the previous one is back\n";
        int back = fall_back(why) == 0;
        /* (a cut after the kernel went back: the modules and the note still
         * to come. The kernel from before in place, the update's beside it.) */
        if(!back && !has_file("/uImage.prev") && has_file("/uImage") && has_file("/uImage.failed")) {
            modules_back();
            mark(FELL, why);
            back = 1;
        }
        rm(TRY2);
        return back;
    }
    return 0;
}

static int fall_back_now(const char *why)
{
    if(!has_dir("/fathom"))
        return -1;
    rm(NEW);
    rm(TRY1);
    rm(TRY2);
    return fall_back(why);
}

int fathom_boot_fall_back(void)
{
    return fall_back_now("the new kernel couldn't be loaded: the previous one is back\n");
}

int fathom_boot_fall_back_asked(void)
{
    return fall_back_now("asked for in the menu: the previous system is back\n");
}

int fathom_boot_on_trial(void)
{
    return has_file(NEW) || has_file(TRY1) || has_file(TRY2);
}

int fathom_chain_put_back(void)
{
    if(!has_file("/uImage.prev"))
        return -1;
    rm(NEW);
    rm(TRY1);
    rm(TRY2);
    /* A cut after this: no /uImage. The next start can't load it, and goes
     * back to /uImage.prev at once (fathom_boot_fall_back): the same end. */
    rm("/uImage");
    return mv("/uImage.prev", "/uImage") < 0 ? -1 : 0;
}

/* ---- a card that is only read ----
 * No file is opened here: the caller says what it saw, and loads the images
 * itself. Three starts as above, counted by Linux: the first two find
 * boot-new and boot-try1 and get /uImage; the third finds boot-try2 and gets
 * /uImage.prev, and that system, running, renames itself into place. From
 * then until it has finished, boot-back keeps this on /uImage.prev (while
 * there is one: once it is renamed there isn't, and /uImage is it).
 * A start Linux never sees isn't counted by it: h2boot counts those itself,
 * in a sector of the card (bootcount.c), and the caller says with
 * FATHOM_BOOT_STUCK that there were two in a row. */
#define IMAGE "/uImage"
#define PREV  "/uImage.prev"

static bool ro_prev(unsigned seen)
{
    bool third = (seen & FATHOM_BOOT_TRY2) && !(seen & (FATHOM_BOOT_NEW | FATHOM_BOOT_TRY1));
    return third || (seen & (FATHOM_BOOT_BACK | FATHOM_BOOT_ASKED | FATHOM_BOOT_STUCK));
}

int fathom_boot_ro_trial(unsigned seen)
{
    return (seen & (FATHOM_BOOT_NEW | FATHOM_BOOT_TRY1 | FATHOM_BOOT_TRY2)) && !ro_prev(seen);
}

void fathom_boot_ro_order(unsigned seen, const char *order[2])
{
    bool prev = ro_prev(seen);
    order[0] = prev ? PREV : IMAGE;
    order[1] = prev ? IMAGE : PREV;         /* (one that won't load at all: the other, at once) */
}

const char *fathom_boot_ro_word(const char *image)
{
    return image && !strcmp(image, PREV) ? "fathom.boot=ro,prev" : "fathom.boot=ro";
}

/* (",asked": the menu's "Linux (previous system)", which Linux, putting
 * itself back, tells the player of as that and not as an update that didn't
 * start) */
const char *fathom_boot_ro_word_seen(unsigned seen, const char *image)
{
    if((seen & FATHOM_BOOT_ASKED) && image && !strcmp(image, PREV))
        return "fathom.boot=ro,prev,asked";
    return fathom_boot_ro_word(image);
}

int fathom_boot_ro_pick(unsigned seen, int image_loads, int prev_loads, const char **image, const char **word)
{
    const char *order[2];
    fathom_boot_ro_order(seen, order);
    for(int i = 0; i < 2; i++) {
        if(!strcmp(order[i], PREV) ? !prev_loads : !image_loads)
            continue;
        *image = order[i];
        *word = fathom_boot_ro_word_seen(seen, order[i]);
        return 0;
    }
    return -1;
}

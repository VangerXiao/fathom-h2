/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The player on the H2: updates (Settings > About > Check for updates, the
 * quiet checks, what a start finds of an update's install) and Uninstall
 * Fathom: the player's side of updater.c and uninstaller.c (main_int.h). Out
 * of main.c, where it stood. */
#include "main_int.h"

#include <errno.h>

/* ---- updates (Settings > About > Check for updates) ----
 * When asked, or a quiet check by itself three times a day with Check automatically
 * on (auto_update_poll); downloads and installs only ever when asked.
 * settings.ini keeps: update.auto (0/1), update.checked (the last answer's
 * time), update.found (a newer release seen, "" if none) and update.told (the
 * one the wake-up toast has announced: each is said once). */


static int g_update_asked;          /* a check from the screen: what it finds is seen there */

/* An install cut short by the battery going is the one that can leave the
 * card's files half moved (finished at the next start, but a cut inside one
 * of the card's writes can damage a file).
 * It takes seconds, and then a restart: not below this, unless on power. */
#define UPDATE_MIN_BATTERY 15       /* % */

void hook_update_do(int what)
{
    if (what == UI_UPD_INSTALL && !g_charging && g_bat_pct >= 0 && g_bat_pct < UPDATE_MIN_BATTERY) {
        ui_toast("Charge the player to 15 % or plug it in first", 3000);   /* (the update stays ready) */
        return;
    }
    if (what == UI_UPD_CHECK && !net_up()) {
        /* (not for an update that is on the card already: after "no room to
         * install", Try again fetches nothing, and with Wi-Fi off or away it
         * was answered with a Wi-Fi message, the update given up at the next
         * restart and downloaded again) */
        ui_update_t st;
        updater_ui_state(&st);
        if (!st.no_net) {
            updater_refuse(net_why());
            return;
        }
    }
    if (what == UI_UPD_CHECK) g_update_asked = 1;
    updater_do(what);
}

/* What a check found (tag: newer, or "" for up to date), and whether its owner has seen it. */
static void update_found(const char *tag, int seen)
{
    settings_set_i64("update.checked", (long long)time(NULL));   /* (64 bits: past 2038) */
    settings_set("update.found", tag);
    if (seen && tag[0]) settings_set("update.told", tag);
    settings_save();
}

/* The screen turned on by Power: a newer release found by the automatic
 * check, once (on two lines: a long version number may not leave room for
 * the second half on the first in the wider themes). */
void update_announce(void)
{
    const char *tag = settings_get("update.found", "");
    if (!tag[0] || !strcmp(tag, settings_get("update.told", ""))) return;
    char t[160];
    tr_fill(t, sizeof t, "Fathom %s is available\nSettings > About", tag, NULL);
    ui_toast(t, 4000);
    fprintf(stderr, "update: told %s is available\n", tag);
    settings_set("update.told", tag);
    settings_save();
}

/* The player is up: an update's new kernel started (h2boot, bootloader/
 * fathom/bootpick.c, gives it two starts to get here before going back to the
 * one before); or it didn't, and the H2 went back: said once.
 * On a card h2boot only reads (exFAT) the same markers are counted on by
 * Linux, at each start (usr/lib/fathom/cardboot.sh), and it is the old system
 * itself, started from uImage.prev, that puts its files back and leaves
 * boot-fell-back. What the player does is the same on both. One more marker
 * there, fathom/boot-back ("going back has begun"), is cardboot.sh's alone:
 * never deleted here. It keeps h2boot on the kernel from before until the
 * files are in place, and a player that took it away half-way would leave
 * that kernel with the other one's modules. */
/* An update's kernel started: its markers go as soon as the screen is up, not
 * after the library has opened. Bringing a big library up to date (a minute
 * and more, once, after an update) or a first scan came before, and forcing
 * the H2 off twice during it made the bootloader put the old kernel back
 * under the new player. */
void boot_started(void)
{
    static const char *const tried[] = {"boot-new", "boot-try1", "boot-try2"};   /* (not boot-back: see above) */
    char p[300];
    /* Not the new system: the one before, started by h2boot from beside it on
     * an exFAT card (fathom.boot=ro,prev). cardboot.sh has put its files back
     * and taken the markers already; if it couldn't (the card came up too late
     * for it), they stay, so the next start goes back again, and not to the
     * kernel that failed for good. */
    char line[4200] = "";
    FILE *f = fopen("/proc/cmdline", "re");
    if (f) {
        if (!fgets(line, sizeof line, f)) line[0] = '\0';
        fclose(f);
    }
    const char *w = strstr(line, "fathom.boot=ro,prev");
    if (w && (w == line || w[-1] == ' ') && strchr(" ,\n", w[19])) {    /* (the end, too) */
        fprintf(stderr, "update: started as the previous system: the markers left to cardboot\n");
        return;
    }
    for (size_t i = 0; i < sizeof tried / sizeof tried[0]; i++) {
        snprintf(p, sizeof p, CARD_DIR "/fathom/%s", tried[i]);
        if (!unlink(p)) fprintf(stderr, "update: the new system started (%s)\n", tried[i]);
    }
}

/* ---- an update's new player (fathom/player-new) ----
 * The install keeps the player it replaces (fathom/bin/fathom-player.prev)
 * and leaves this mark, the release's name in it (net/update.c). The player
 * removes it once it reaches its main loop. Until then S90fathom counts its
 * quick exits, and after three it puts the one before back, the mark moved to
 * player-fell-back for that one to say so (boot_markers). Not once the new
 * player has begun bringing the library up to date: the one before would
 * open a database it can't read (one it doesn't know is newer, and writes
 * into as if it were its own), so S90fathom then leaves things as they are. */
#define PLAYER_NEW CARD_DIR "/fathom/player-new"
#define PLAYER_FELL_BACK CARD_DIR "/fathom/player-fell-back"

void player_started(void)
{
    if (!unlink(PLAYER_NEW)) fprintf(stderr, "update: the new player started\n");
}

/* (library_open, just before it changes the database's schema: from 0 for a
 * new one) "library" added to the mark, on the card before anything of the
 * upgrade is. If it can't be added, the mark goes: no going back either way. */
void player_library_upgrade(int from)
{
    if (access(PLAYER_NEW, F_OK)) return;
    int fd = open(PLAYER_NEW, O_WRONLY | O_APPEND | O_CLOEXEC);
    int ok = fd >= 0 && write(fd, "library\n", 8) == 8 && fsync(fd) == 0;
    if (fd >= 0 && close(fd)) ok = 0;
    if (!ok && unlink(PLAYER_NEW)) fprintf(stderr, "update: can't note the library's upgrade by the new player: %s\n", strerror(errno));
    fprintf(stderr, "update: the new player brings the library up from version %d: the one before can't be put back now\n", from);
}

/* The new player didn't start, and S90fathom put this one back: said once,
 * with the version that didn't start (the release's name in the mark). */
static void player_fell_back(void)
{
    FILE *f = fopen(PLAYER_FELL_BACK, "re");
    if (!f) return;
    char rel[160] = "";
    if (!fgets(rel, sizeof rel, f)) rel[0] = '\0';
    fclose(f);
    rel[strcspn(rel, "\r\n")] = '\0';
    const char *v = strncmp(rel, "fathom-h2-", 10) ? rel : rel + 10;
    fprintf(stderr, "update: the new player (%s) didn't start: S90fathom put this one back\n", rel[0] ? rel : "?");
    char t[300];
    if (v[0]) tr_fill(t, sizeof t, "Fathom %s couldn't start, so the version before is back. Its log is fathom/player-crash.log on the card.", v, NULL);
    else snprintf(t, sizeof t, "%s", tr("The update couldn't start, so the version before is back. Its log is fathom/player-crash.log on the card."));
    ui_toast(t, 8000);
    unlink(PLAYER_FELL_BACK);
}

/* The card can't be written (the kernel made it read-only after an error, or
 * its lock switch is on): nothing is saved, which would otherwise go unsaid.
 * Once a session. (/proc/mounts: statvfs would read the whole FAT first.)
 * Nor is anything set this session when settings.ini was there but not read
 * whole at the start (a read error, a moment without memory), until it
 * reads: settings_unsaved looks again, and a save merges then. Said once too. */
void card_writable_check(void)
{
    static int said, said_settings;
    if (said) return;
    FILE *f = fopen("/proc/mounts", "re");
    if (!f) return;
    char dev[128], mnt[256], type[32], opts[256];
    int ro = 0;
    while (fscanf(f, "%127s %255s %31s %255s %*[^\n]", dev, mnt, type, opts) == 4)
        if (!strcmp(mnt, CARD_DIR)) ro = !strncmp(opts, "ro", 2) && (opts[2] == ',' || !opts[2]);
    fclose(f);
    if (!ro) {
        if (!said_settings && settings_unsaved()) {
            said_settings = 1;
            fprintf(stderr, "settings: not read whole at the start: nothing saved for now\n");
            ui_toast("Settings couldn't be read, so changes aren't saved for now. Check the card on a computer.", 8000);
        }
        return;
    }
    said = 1;
    fprintf(stderr, "card: mounted read-only: nothing can be saved\n");
    ui_toast("The card can't be written, so nothing is saved. Check it on a computer.", 8000);
}

/* An update's copies of the kernel and its Wi-Fi modules go by way of
 * NAME.part (net/update.c, copy_file): a power cut during one left the .part
 * on the card for good (MBs: the kernel's), until another update copied the
 * same name. Removed at a start with no install to finish (update_resume
 * said so: nothing is copying), and only those names. */
void update_parts_clean(void)
{
    if (!unlink(CARD_DIR "/uImage.prev.part")) fprintf(stderr, "update: uImage.prev.part, from a copy cut short, removed\n");
    if (!unlink(CARD_DIR "/fathom/bin/fathom-player.prev.part"))
        fprintf(stderr, "update: fathom-player.prev.part, from a copy cut short, removed\n");
    DIR *d = opendir(CARD_DIR "/fathom/wifi/modules.prev");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        size_t n = strlen(e->d_name);
        if (n <= 5 || strcmp(e->d_name + n - 5, ".part")) continue;
        char p[600];
        snprintf(p, sizeof p, CARD_DIR "/fathom/wifi/modules.prev/%s", e->d_name);
        if (!unlink(p)) fprintf(stderr, "update: modules.prev/%s, from a copy cut short, removed\n", e->d_name);
    }
    if (d) closedir(d);
}

void boot_markers(void)
{
    char p[300];
    boot_started();
    snprintf(p, sizeof p, CARD_DIR "/fathom/boot-fell-back");
    if (!access(p, F_OK)) {
        /* Its first word "asked": the recovery menu's "Linux (previous
         * system)" (bootpick.c, cardboot.sh), not an update that failed */
        char why[16] = "";
        FILE *f = fopen(p, "r");
        if (f) {
            if (!fgets(why, sizeof why, f)) why[0] = 0;
            fclose(f);
        }
        if (!strncmp(why, "asked", 5)) {
            fprintf(stderr, "update: the system from before, asked for in the bootloader menu, is back in place\n");
            ui_toast("The previous system is back, as chosen in the bootloader menu.", 6000);   /* (the menu's words) */
        } else {
            fprintf(stderr, "update: the new system didn't start twice: h2boot went back to the one before\n");
            /* (only the kernel and its Wi-Fi modules went back: the player is the new one) */
            ui_toast("The new system didn't start, so the player kept the one before. Fathom itself is up to date.", 8000);
        }
        unlink(p);
    }
    player_fell_back();
}

/* ---- a newer bootloader (Settings > About > Update bootloader) ----
 * The bootloader, h2boot, is in the H2's flash, which Linux can't reach: an
 * update over Wi-Fi leaves it as it is. A release brings what a new one
 * needs to install itself in the card's fathom/boot/, and the row is there
 * while that one isn't the one in the flash (the kernel's command line says
 * which started it). Asked to, the player sets the card up (net/update.c,
 * bootup_arm) and restarts: the h2boot in the flash starts the new one from
 * the card as it would a kernel, the new one writes itself to the flash and
 * starts the system, and the start after that says here what came of it
 * (bootloader/fathom/bootinstall.c has the whole of it).
 *
 * Offered only where a new h2boot that doesn't come up is undone by the one
 * in the flash by itself, after two starts: one that says which it is (it
 * has this), or one that has left fathom/stock-version on the card (0.10.0's
 * and later: the way back from an update that won't start came with
 * 0.9.0's). With an older one the card would need a computer.
 *
 * The write takes a second or two, and a start: not below this, unless on
 * power. A file fathom/boot-install-dry on the card makes it a trial:
 * everything but the write. */
#define BOOTLOADER_MIN_BATTERY 30   /* % */

static int g_bl_ready;
static char g_bl_running[BOOTUP_ID_MAX + 8], g_bl_word[32];

int hook_bootloader_ready(void) { return g_bl_ready; }

/* The card set up for the new one, and the restart (by itself: what goes
 * wrong is only logged, and the About row stays) */
static void bootloader_install(int by_itself)
{
    int dry = access(CARD_DIR "/fathom/boot-install-dry", F_OK) == 0;
    int r = bootup_arm(CARD_DIR, dry);
    if (r != BOOTUP_OK) {
        fprintf(stderr, "bootloader: the card not set up for the new one (%d)\n", r);
        if (!by_itself)
            ui_toast(r == BOOTUP_ERR_SPACE ? "No room on the card for the bootloader update"
                     : r == BOOTUP_ERR_BUSY ? "An update is still settling in. Restart the player and try again."
                     : r == BOOTUP_ERR_WRITE ? "The card can't be written"
                                             : "The bootloader update's files on the card are damaged", 5000);
        return;
    }
    fprintf(stderr, "bootloader: the card set up for the new one%s%s, restarting\n", dry ? " (a trial: nothing is written)" : "",
            by_itself ? " (by itself, after an update)" : "");
    /* (tried: never again by itself, whatever comes of it; bootloader_auto_poll has set it already) */
    bootup_release_t rel;
    if (!by_itself && bootup_release(CARD_DIR, &rel) == 0) settings_set("update.bootloader_auto", rel.id);
    g_powering_off = 1;
    save_state(1);
    screen_set(1);
    lv_obj_t *msg = by_itself
        ? ui_message_screen("Finishing the update", "The player restarts to update its bootloader, and starts again. Don't turn it off.")
        : ui_message_screen("Restarting", "The player updates its bootloader and starts again. Don't turn it off.");
    if (restart_now() == 0) return;
    /* (no restart: the card as it was, and the player as it was, Power-hold included) */
    bootup_finish(CARD_DIR, "", "");
    if (msg) lv_obj_delete(msg);
    g_powering_off = 0;
    ui_toast("The player couldn't restart. Nothing has changed.", 5000);
}

void hook_bootloader_do(void)
{
    if (!g_charging && g_bat_pct >= 0 && g_bat_pct < BOOTLOADER_MIN_BATTERY) {
        ui_toast("Charge the player to 30 % or plug it in first", 3000);
        return;
    }
    if (updater_busy() || uninstaller_pending()) {
        ui_toast("Not while an update or Uninstall Fathom is waiting", 3000);
        return;
    }
    bootloader_install(0);
}

/* ---- the bootloader updated by itself ----
 * An update that brings a new bootloader installs it too: at the start after
 * the update (any start that finds on the card one the flash doesn't have,
 * not tried this way before), BOOTLOADER_AUTO_MS in and once What's new (or
 * any panel over the screen) is closed, the player does what Update
 * bootloader does, saying why. Only with nothing playing, nothing else
 * waiting (an update, Uninstall Fathom), not in USB drive or DAC mode or on
 * the charging screen, and on power or with BOOTLOADER_MIN_BATTERY; if not,
 * at a later start. Once for each new one (update.bootloader_auto: the one
 * tried): one that didn't come up, or couldn't be written, is left to the
 * About row, and the start after says what came of it as for the row. */
#define BOOTLOADER_AUTO_MS 10000

static char g_bl_auto[BOOTUP_ID_MAX + 1];  /* the one to install by itself at this start, "" none */

void bootloader_auto_poll(void)
{
    static uint32_t since;
    if (!since) since = clock_ms32() | 1;
    if (!g_bl_auto[0] || clock_ms32() - since < BOOTLOADER_AUTO_MS) return;
    if (ui_covered()) return;               /* (What's new, the first scan's panel: once they're closed) */
    char id[sizeof g_bl_auto];
    snprintf(id, sizeof id, "%s", g_bl_auto);
    g_bl_auto[0] = '\0';                    /* (one look a start) */
    player_now_t n = {0};
    if (g_player) player_now(g_player, &n);
    int low = !g_charging && g_bat_pct < BOOTLOADER_MIN_BATTERY;    /* (not read: as low, by itself) */
    if (n.playing || low || g_usb_drive || g_relay || g_charge_mode || updater_busy() || uninstaller_pending() || share_busy() ||
        packs_busy()) {
        fprintf(stderr, "bootloader: %s left for a later start (%s)\n", id,
                n.playing ? "playing" : low ? "battery" : g_charge_mode ? "charging screen" : "busy");
        return;
    }
    settings_set("update.bootloader_auto", id);
    settings_save();
    bootloader_install(1);
}

/* At a start: what came of one asked for before it, said once, the card as
 * it was before; then whether there is one to offer. Before boot_markers:
 * the way back from a new h2boot that didn't come up leaves the same
 * boot-fell-back an update's kernel does, and that isn't what happened. */
void bootloader_started(void)
{
    char line[4200] = "";
    FILE *f = fopen("/proc/cmdline", "re");
    if (f) {
        if (!fgets(line, sizeof line, f)) line[0] = '\0';
        fclose(f);
    }
    bootup_cmdline(line, g_bl_running, sizeof g_bl_running, g_bl_word, sizeof g_bl_word);
    int r = bootup_finish(CARD_DIR, g_bl_running, g_bl_word);
    if (r != BOOTUP_NONE)
        fprintf(stderr, "bootloader: asked to install itself: %d (it said \"%s\"; started by h2boot %s)\n", r, g_bl_word,
                g_bl_running[0] ? g_bl_running : "from before it said which");
    switch (r) {
    case BOOTUP_DONE: ui_toast("The bootloader is updated", 5000); break;
    case BOOTUP_SAME: ui_toast("The bootloader was up to date already", 5000); break;
    case BOOTUP_TRIAL: ui_toast("Bootloader trial: it started from the card. Nothing was written.", 8000); break;
    case BOOTUP_NOT_STARTED: ui_toast("The new bootloader didn't start. Nothing has changed.", 8000); break;
    case BOOTUP_UNCHANGED: ui_toast("The bootloader couldn't be updated. Nothing has changed.", 8000); break;
    case BOOTUP_BROKEN:
        ui_toast("The bootloader couldn't be written, and the player may not start again once it's off. "
                 "Install the bootloader from a computer: see the install guide.", 30000);
        break;
    default: break;
    }
    bootup_release_t rel;
    /* (an h2boot loaded over USB, for a trial: the flash's is not known, and the player offers
     * and installs nothing; the next start from the flash knows again) */
    int usb = bootup_usb(line);
    if (usb) fprintf(stderr, "bootloader: started by an h2boot loaded over USB: no bootloader update offered\n");
    /* (the word stays on the command line for the whole start: a player started again after one,
     * USB drive mode or a crash, finds r NONE, and must not offer or try again what just failed) */
    g_bl_ready = !usb && r != BOOTUP_BROKEN && strcmp(g_bl_word, "broken") && bootup_release(CARD_DIR, &rel) == 0 &&
                 bootup_differs(&rel, g_bl_running, g_bl_word) &&
                 (g_bl_running[0] || access(CARD_DIR "/fathom/stock-version", F_OK) == 0);
    g_bl_auto[0] = '\0';
    if (g_bl_ready && r == BOOTUP_NONE && !g_bl_word[0] && strcmp(settings_get("update.bootloader_auto", ""), rel.id))
        snprintf(g_bl_auto, sizeof g_bl_auto, "%s", rel.id);    /* (by itself: bootloader_auto_poll) */
    /* (said once for each new one, at a start with nothing else to say about it, when it isn't
     * about to be installed by itself) */
    if (g_bl_ready && r == BOOTUP_NONE && !g_bl_auto[0] && strcmp(settings_get("update.bootloader_told", ""), rel.id)) {
        ui_toast("A bootloader update is ready\nSettings > About", 5000);
        settings_set("update.bootloader_told", rel.id);
        settings_save();
    }
}

/* Installed: the new kernel needs a restart, as power-off does it (init's
 * scripts stop the player, which closes the library). */
void update_poll(lv_timer_t *t)
{
    (void)t;
    packs_poll();
    static unsigned seen;
    unsigned s = updater_seq();
    if (s != seen) {
        seen = s;
        ui_update_changed();
        ui_update_t st;
        updater_ui_state(&st);
        if (g_update_asked && st.state == UI_UPD_AVAILABLE) { g_update_asked = 0; update_found(st.latest, 1); }
        else if (g_update_asked && st.state == UI_UPD_LATEST) { g_update_asked = 0; update_found("", 1); }
        else if (st.state == UI_UPD_FAILED || st.state == UI_UPD_IDLE) g_update_asked = 0;   /* (or cancelled) */
    }
    if (!updater_installed()) return;
    fprintf(stderr, "update: installed, restarting\n");
    g_powering_off = 1;                /* "Restarting" stays on the screen */
    save_state(1);
    screen_set(1);
    restart_now();
}

/* ---- Uninstall Fathom (Settings > About > Uninstall Fathom) ----
 * The battery is checked here, before the file is made ready and again before
 * the restart: HiBy's updater then rewrites the flash, and must not run out
 * half way. The restart goes straight into HiBy's recovery (h2boot honours
 * HiBy's own signal, uninstaller_ask_recovery); if the signal can't be set, the
 * H2 switches off and the toast says how to get there by hand. */

void hook_uninstall_do(int what)
{
    if ((what == UI_UNI_APPLY || what == UI_UNI_RESTART) && !g_charging && g_bat_pct >= 0 &&
        g_bat_pct < UNINSTALL_MIN_BATTERY) {
        ui_toast("Charge the player to 50 % or plug it in first", 3000);
        return;
    }
    if (what != UI_UNI_RESTART) {
        uninstaller_do(what);
        return;
    }
    if (uninstaller_ask_recovery()) {
        power_off("Hold <Vol+> as you turn the player on, then choose Boot select > HibyOS Recovery");
        return;
    }
    fprintf(stderr, "uninstall: restarting into HiBy's recovery\n");
    g_powering_off = 1;
    save_state(1);
    screen_set(1);
    ui_message_screen("Restarting", "HiBy's recovery puts its firmware back. Don't turn the player off.");
    restart_now();
}

void uninstall_poll(void)
{
    static unsigned seen;
    unsigned s = uninstaller_seq();
    if (s != seen) {
        seen = s;
        ui_uninstall_changed();
    }
}

/* ---- automatic update checks (Settings > About > Check automatically) ----
 * On unless the owner turns it off (UI_UPDATE_AUTO_DEFAULT). At most every
 * 8 hours, so three times a day (UPDATE_AUTO_EVERY; a failed try again after
 * an hour, UPDATE_AUTO_RETRY: update_auto_due), only on Wi-Fi
 * already joined and while the H2 rests: the screen off for a minute,
 * nothing playing unless it's charging, no download, network-drive transfer,
 * USB drive or DAC mode. It only asks GitHub: a newer release is said by a
 * toast the next time Power turns the screen on, and offered in Settings >
 * About. */

#define AUTO_UPDATE_REST_MS 60000

void auto_update_poll(void)
{
    static int64_t tried;            /* (since this start: a restart tries again at once) */
    char tag[32];
    int r = updater_quiet_result(tag, sizeof tag);
    if (r) {
        fprintf(stderr, "update: checked by itself: %s\n", r < 0 ? "no answer" : tag[0] ? tag : "up to date");
        if (r > 0) update_found(tag, 0);
    }
    if (!settings_get_int("update.auto", UI_UPDATE_AUTO_DEFAULT) || g_screen_on || clock_ms32() - g_last_input < AUTO_UPDATE_REST_MS) return;
    if (!wifi_connected() || share_busy() || updater_busy() || packs_busy() || g_usb_drive || g_relay || g_charge_mode) return;
    player_now_t n = {0};
    if (g_player) player_now(g_player, &n);
    if (n.playing && !usb_powered()) return;
    int64_t now = (int64_t)time(NULL);
    if (!update_auto_due(now, settings_get_i64("update.checked", 0), tried)) return;
    if (updater_check_quiet()) tried = now;
}

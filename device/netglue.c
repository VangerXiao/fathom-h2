/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The player on the H2: what ties it to the network. Whether the network can
 * be used, Wi-Fi's news for the screens, the network drive's and SSH's
 * switches and passwords, and the twice-a-second look at them (main_int.h).
 * Out of main.c, where it stood. */
#include "main_int.h"

/* The network can be used: Wi-Fi has an address (on hw3 without Wi-Fi
 * hardware: the "Wi-Fi" switch is the USB link's, and wifi_connected() says
 * whether usb0 has a computer attached), or (on the bench, over USB) a proxy
 * is set: http_proxy=http://10.42.0.2:PORT. */
int net_up(void) { return wifi_connected() || getenv("http_proxy") != NULL; }

/* Why it can't, for what was asked while it couldn't */
const char *net_why(void)
{
    if (wifi_usb_mode())
        return wifi_on() ? "Connect the USB cable to a computer" : "Network is off: Settings > Wi-Fi";
    return !wifi_on() ? "Wi-Fi is off: Settings > Wi-Fi" : "Not connected yet: Settings > Wi-Fi";
}

/* Every 250 ms: Wi-Fi's news (a network joined, an error) and its screens. */
void wifi_poll(lv_timer_t *t)
{
    (void)t;
    wifi_usb_poll();                 /* (USB network mode: the cable came or went) */
    static unsigned seen;
    unsigned s = wifi_seq();
    if (s == seen) return;
    seen = s;
    char msg[200];
    if (wifi_take_message(msg, sizeof msg)) {
        int ms = 2000 + 40 * (int)strlen(msg);     /* (long enough to read: why a join failed is a sentence or two) */
        ui_toast(msg, ms > 7000 ? 7000 : ms);
    }
    radio_net_feed();   /* (first: what the UI kept for the connection starts with the network known to be there) */
    ui_wifi_changed();
}

/* ---- the network drive (Settings > Network drive) ---- */

/* Its password, and SSH's: made up the first time, kept in the settings (on
 * the card, like the Wi-Fi passwords: readable by anyone holding it). Letters
 * and digits that can't be mistaken for one another on the screen. */
const char *made_up_password(const char *key, int fresh)
{
    static char pw[2][65];             /* (a password hand-written in settings.ini: up to 64 bytes, as fathom-ssh takes) */
    char *p = pw[!strcmp(key, "ssh.password")];
    snprintf(p, sizeof pw[0], "%s", settings_get(key, ""));
    if (fresh || strlen(p) < 8) {
        static const char set[] = "abcdefghjkmnpqrstuvwxyz23456789";
        rng_t r;
        rng_seed(&r, rng_os_seed(), (uint64_t)clock_ms32());
        for (int i = 0; i < 8; i++) p[i] = set[rng_below(&r, (uint32_t)(sizeof set - 1))];
        p[8] = '\0';
        settings_set(key, p);
        settings_save();                /* (fathom-ssh reads it at the next start) */
    }
    return p;
}
const char *share_password(int fresh) { return made_up_password("share.password", fresh); }

void hook_share_do(int what)
{
    int on = settings_get_int("share.on", 0);
    if (what == UI_SHARE_TOGGLE) {
        on = !on;
        settings_set_int("share.on", on);
        share_set(on, share_password(0));
    } else if (what == UI_SHARE_NEW_PASSWORD) {
        share_set(on, share_password(1));
    }
}

/* ---- SSH (Settings > SSH) ---- */

void hook_ssh_do(int what)
{
    int on = settings_get_int("ssh.on", 0);
    if (what == UI_SSH_TOGGLE) {
        on = !on;
        settings_set_int("ssh.on", on);
        settings_save();                /* (and fathom-ssh's start-up, before the player's) */
        ssh_set(on, made_up_password("ssh.password", 0));
    } else if (what == UI_SSH_NEW_PASSWORD) {
        ssh_set(on, made_up_password("ssh.password", 1));
    }
}

/* Twice a second: the drive follows Wi-Fi; music copied to it (or moved,
 * deleted) is picked up once the copying has stopped for a while; and the
 * clock, when NTP (fathom-ntp) or an HTTPS answer has just set it, is kept
 * for the next start. */
static int g_share_rescan;
static int g_usb_ntp_was;            /* the USB link was up at the last look */

/* NTP over the USB link: the udhcpc hook runs for wlan0's leases; USB has no
 * DHCP client here (the H2 is the server), so the link coming up starts the
 * same loop for usb0 (fathom-ntp usb). It exits by itself when the link goes. */
#define FATHOM_NTP "/usr/share/udhcpc/default.script.d/fathom-ntp"

void net_poll(lv_timer_t *t)
{
    (void)t;
    static unsigned seen;
    int up = wifi_connected();
    share_set_wifi(up);
    if (wifi_usb_mode()) {
        if (up && !g_usb_ntp_was) sh_run(FATHOM_NTP " usb >/dev/null 2>&1", NULL, 0);
        else if (!up && g_usb_ntp_was)           /* (the switch off or the cable out: stop trying) */
            sh_run("kill $(cat /var/run/fathom-ntp.lock/pid 2>/dev/null) 2>/dev/null", NULL, 0);
        g_usb_ntp_was = up;
    }
    unsigned s = share_seq();
    if (s != seen) { seen = s; ui_share_changed(); }
    static unsigned ssh_seen;
    unsigned ss = ssh_seq();
    if (ss != ssh_seen) { ssh_seen = ss; ui_ssh_changed(); }
    if (share_take_changes()) g_share_rescan = 1;
    if (g_share_rescan && !g_scan_state && !g_usb_drive) {
        g_share_rescan = 0;
        fprintf(stderr, "share: music changed over the network: rescanning\n");
        sync();                         /* the scan reads the FAT directly */
        scan_start();
    }
    clock_poll();
}

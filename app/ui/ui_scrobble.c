/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Settings > Library > Scrobbling: ListenBrainz, set up from the user's token
 * in a file on the card (fathom/listenbrainz.txt), and Libre.fm, signed in to
 * by a QR code scanned with a phone; signing out; the plays waiting to be
 * sent (net/scrobble.h does the sending). The sessions are kept in the
 * settings; the song now playing is told to the services from here. */
#include "ui/ui_internal.h"
#include "core/settings.h"
#include "net/scrobble.h"
#include "src/libs/qrcode/qrcodegen.h"   /* (LVGL's: LV_USE_QRCODE) */

static const char *const KEY_USER[SCROB_N] = {[SCROB_LISTENBRAINZ] = "scrobble.listenbrainz.user",
                                               [SCROB_LIBREFM] = "scrobble.librefm.user"};
static const char *const KEY_SESSION[SCROB_N] = {[SCROB_LISTENBRAINZ] = "scrobble.listenbrainz.token",
                                                  [SCROB_LIBREFM] = "scrobble.librefm.session"};
#define LB_FILE "listenbrainz.txt"        /* ListenBrainz's token, in the data folder (fathom/ on the card) */
static char g_lb_path[600];
static scrob_state_t g_was[SCROB_N];      /* (each service's state at the last tick: a check's end told) */

enum { SR_WAITING = SCROB_N };            /* the rows: a service each, then the plays waiting */

static unsigned g_seq;                    /* scrob_seq() as last drawn */
static uint32_t g_out_armed;              /* "Press again to sign out" */
static int g_out_svc = -1;
static int64_t g_told_id = -1;            /* the song told as now playing */

/* the sign-in screen */
static lv_obj_t *g_ov;
static int g_ov_svc = -1;
static char g_ov_drawn[256];              /* what it shows: the page's address, or what it says */
static uint16_t *g_qr_px;
static lv_image_dsc_t g_qr_dsc;

void ui_scrobble_start(const char *data_dir, const char *db_path, int (*net_up)(void), int (*clock_sure)(void))
{
    snprintf(g_lb_path, sizeof g_lb_path, "%s/" LB_FILE, data_dir);
    for (int i = 0; i < SCROB_N; i++)
        scrob_set_session((scrob_service_t)i, settings_get(KEY_USER[i], ""), settings_get(KEY_SESSION[i], ""));
    scrob_start(db_path, net_up, clock_sure);
}

static int signed_in(const scrob_status_t *st) { return st->state == SCROB_ON || st->state == SCROB_EXPIRED; }

/* Settings > Library's row: the services signed in to, or Off */
void scrobble_setting_row(char *main, size_t mn, char *meta, size_t tn)
{
    snprintf(main, mn, "%s", tr("Scrobbling"));
    size_t o = 0;
    meta[0] = '\0';
    for (int i = 0; i < SCROB_N; i++) {
        scrob_status_t st;
        scrob_status((scrob_service_t)i, &st);
        if (signed_in(&st) && o + 2 < tn) o += (size_t)snprintf(meta + o, tn - o, "%s%s", o ? ", " : "", scrob_name((scrob_service_t)i));
    }
    if (!o) snprintf(meta, tn, "%s", tr("Off"));
}

/* ---------- the page ---------- */

static int any_signed_in(int *pending)
{
    int any = 0, n = 0;
    for (int i = 0; i < SCROB_N; i++) {
        scrob_status_t st;
        scrob_status((scrob_service_t)i, &st);
        if (signed_in(&st)) {
            any = 1;
            if (st.pending > 0) n += st.pending;
        }
    }
    if (pending) *pending = n;
    return any;
}

int scrobble_count(void) { return SCROB_N + any_signed_in(NULL); }

void scrobble_row(int i, char *main, size_t mn, char *meta, size_t tn)
{
    if (i == SR_WAITING) {
        int n = 0;
        any_signed_in(&n);
        snprintf(main, mn, "%s", tr("Waiting to be sent"));
        snprintf(meta, tn, "%d", n);
        return;
    }
    if (i < 0 || i >= SCROB_N) return;
    scrob_status_t st;
    scrob_status((scrob_service_t)i, &st);
    snprintf(main, mn, "%s", scrob_name((scrob_service_t)i));
    int lb = i == SCROB_LISTENBRAINZ;
    const char *m = st.state == SCROB_ASKING && lb ? tr("Checking")
                  : st.state == SCROB_ASKING || st.state == SCROB_WAITING ? tr("Signing in")
                  : st.state == SCROB_EXPIRED ? tr(lb ? "Token not accepted" : "Sign in again")
                  : st.state == SCROB_ON ? st.user : tr(lb ? "Set up" : "Sign in");
    snprintf(meta, tn, "%s", m);
}

const char *scrobble_help(int i)
{
    static char h[240];
    if (i == SR_WAITING) return "Songs you played, sent when Wi-Fi is on. <Play> sends them now.";
    if (i < 0 || i >= SCROB_N) return NULL;
    scrob_status_t st;
    scrob_status((scrob_service_t)i, &st);
    int lb = i == SCROB_LISTENBRAINZ;
    if (st.state == SCROB_EXPIRED) return NULL;     /* (Menu: its own menu, sign in again or out) */
    if (st.state == SCROB_ON) {
        /* (what went wrong last, if anything, then how to sign out) */
        char who[160];
        tr_fill(who, sizeof who, "Signed in as %s.", st.user, NULL);
        snprintf(h, sizeof h, "%s%s%s %s", st.problem[0] ? tr(st.problem) : "", st.problem[0] ? ". " : "", who,
                 tr_keys("<Play> twice signs out."));
        return h;
    }
    if (lb)
        return "Sends the songs you listen to to ListenBrainz. Copy your user token from listenbrainz.org/settings "
               "into a file named listenbrainz.txt in the card's fathom folder, then press <Play>.";
    tr_fill(h, sizeof h, "Adds the songs you listen to to your %s profile. <Play> shows a code to scan with your phone.",
            scrob_name((scrob_service_t)i), NULL);
    return h;
}

static void sign_in(scrob_service_t s);

int scrobble_menu_svc(int sel)
{
    if (sel < 0 || sel >= SCROB_N) return -1;
    scrob_status_t st;
    scrob_status((scrob_service_t)sel, &st);
    return st.state == SCROB_EXPIRED ? sel : -1;
}

void scrobble_sign_out_svc(int s)
{
    if (s < 0 || s >= SCROB_N) return;
    scrob_sign_out((scrob_service_t)s);
    settings_set(KEY_USER[s], "");
    settings_set(KEY_SESSION[s], "");
    ui_toast("Signed out", 1500);
    page_changed(L_SCROBBLE, 0);
}

void scrobble_ok(int sel)
{
    if (sel == SR_WAITING) {
        int n = 0;
        any_signed_in(&n);
        if (n <= 0) { ui_toast("Nothing waiting", 1500); return; }
        if (!net_or_ask(WT_OK, "Sending needs Wi-Fi")) return;
        scrob_send_now();
        ui_toast("Sending", 1500);
        return;
    }
    if (sel < 0 || sel >= SCROB_N) return;
    scrob_service_t s = (scrob_service_t)sel;
    scrob_status_t st;
    scrob_status(s, &st);
    if (st.state == SCROB_ON) {
        if (g_out_svc != sel) g_out_armed = 0;
        g_out_svc = sel;
        if (!press_twice(&g_out_armed, "Press again to sign out")) return;
        scrobble_sign_out_svc(sel);
        return;
    }
    if (s == SCROB_LISTENBRAINZ) {           /* its token, from the card */
        char text[512] = "", token[37];
        FILE *f = fopen(g_lb_path, "r");
        size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
        if (f) fclose(f);
        text[n] = '\0';
        if (!f) { ui_toast("Put your token in fathom/listenbrainz.txt first", 3000); return; }
        if (scrob_token_find(text, token)) { ui_toast("No token in fathom/listenbrainz.txt", 3000); return; }
        if (!net_or_ask(WT_OK, "Signing in needs Wi-Fi")) return;
        if (scrob_sign_in(s, token) != 0) { ui_toast("Couldn't sign in", 2000); return; }
        g_was[s] = SCROB_ASKING;
        ui_toast("Checking the token", 2000);
        page_changed(L_SCROBBLE, 0);
        return;
    }
    if (!net_or_ask(WT_OK, "Signing in needs Wi-Fi")) return;
    sign_in(s);
}

/* ---------- the sign-in screen: a QR code for the phone ---------- */

static void ov_close(void)
{
    overlay_close(&g_ov);
    if (g_qr_px) {
        lv_image_cache_drop(&g_qr_dsc);
        free(g_qr_px);
        g_qr_px = NULL;
    }
    g_ov_svc = -1;
    g_ov_drawn[0] = '\0';
}

/* The code for `text`, drawn into g_qr_px: its side in px (0: it doesn't fit) */
static int qr_draw(const char *text, int max_px)
{
    uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(10)], tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(10)];
    if (!qrcodegen_encodeText(text, tmp, qr, qrcodegen_Ecc_LOW, 1, 10, qrcodegen_Mask_AUTO, true)) return 0;
    int n = qrcodegen_getSize(qr), quiet = 2, cells = n + 2 * quiet;
    int scale = max_px / cells;
    if (scale < 2) return 0;
    int side = cells * scale;
    free(g_qr_px);
    g_qr_px = malloc((size_t)side * side * sizeof *g_qr_px);
    if (!g_qr_px) return 0;
    for (int y = 0; y < side; y++)
        for (int x = 0; x < side; x++) {
            int mx = x / scale - quiet, my = y / scale - quiet;
            int dark = mx >= 0 && my >= 0 && mx < n && my < n && qrcodegen_getModule(qr, mx, my);
            g_qr_px[y * side + x] = dark ? 0x0000 : 0xFFFF;   /* (black on white whatever the theme: phones read it so) */
        }
    lv_image_cache_drop(&g_qr_dsc);
    image_dsc(&g_qr_dsc, LV_COLOR_FORMAT_RGB565, side, side, g_qr_px, (size_t)side * side * sizeof *g_qr_px);
    return side;
}

/* The screen as the service's sign-in stands: the code once it has one,
 * what it's waiting for before. Closed when signed in, or given up. */
static void ov_update(void)
{
    if (g_ov_svc < 0) return;
    scrob_status_t st;
    scrob_status((scrob_service_t)g_ov_svc, &st);
    if (st.state == SCROB_ON) {
        char t[120];
        tr_fill(t, sizeof t, "Signed in as %s", st.user, NULL);
        ov_close();
        ui_toast(t, 2500);
        page_changed(L_SCROBBLE, 0);
        return;
    }
    if (st.state != SCROB_ASKING && st.state != SCROB_WAITING) {   /* (given up: why) */
        ov_close();
        ui_toast(st.problem[0] ? st.problem : "Not signed in", 3000);
        page_changed(L_SCROBBLE, 0);
        return;
    }
    const char *what = st.state == SCROB_WAITING ? st.approve : st.problem[0] ? st.problem : "Getting a code\xE2\x80\xA6";
    if (g_ov && !strcmp(what, g_ov_drawn)) return;
    snprintf(g_ov_drawn, sizeof g_ov_drawn, "%s", what);
    overlay_close(&g_ov);
    const theme_t *t = T();
    g_ov = overlay_new();
    ui_cover_changed();                       /* (what is under it stops) */
    /* the title across the top; under it the code on the left, what to do beside it */
    char head[80];
    tr_fill(head, sizeof head, "Sign in to %s", scrob_name((scrob_service_t)g_ov_svc), NULL);
    lv_obj_t *title = lv_label_create(g_ov);
    style_label(title, S.f->body, t->text);
    lv_obj_set_width(title, UI_W - 24);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_label_set_text(title, head);
    lv_obj_set_pos(title, 12, 8);
    lv_obj_update_layout(title);
    int top = 8 + lv_obj_get_height(title) + 8, room = UI_H - top - 8;
    int qr_side = st.state == SCROB_WAITING ? qr_draw(st.approve, room) : 0;
    if (qr_side) {
        lv_obj_t *img = picture(g_ov);
        lv_image_set_src(img, &g_qr_dsc);
        lv_obj_set_pos(img, 12, top + (room - qr_side) / 2);
    }
    int tx = qr_side ? 12 + qr_side + 12 : 16, tw = UI_W - tx - (qr_side ? 8 : 16);
    lv_obj_t *col = box(g_ov, tx, top, tw, room);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(col, 12, 0);
    for (int k = 0; k < 2; k++) {
        lv_obj_t *l = lv_label_create(col);
        style_label(l, S.f->meta, k ? t->text_muted : t->text);
        lv_obj_set_width(l, tw);
        lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(l, qr_side ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_text(l, k ? tr_keys("<Back> cancels") : qr_side ? tr("Scan the code with your phone and allow Fathom.") : tr(what));
    }
    lv_obj_move_background(g_ov);             /* toasts and the volume bar stay over it */
}

static void sign_in(scrob_service_t s)
{
    if (scrob_sign_in(s, NULL) != 0) { ui_toast("Couldn't sign in", 2000); return; }
    ov_close();
    g_ov_svc = (int)s;
    ov_update();
}

/* (the checks: -1 no sign-in screen; else the side of its QR code in px, 0 none yet) */
int ui_test_scrobble_qr(void) { return !g_ov ? -1 : g_qr_px && g_ov_drawn[0] && !strncmp(g_ov_drawn, "http", 4) ? (int)g_qr_dsc.header.w : 0; }

/* A key while the sign-in screen is up: 1 if it was the screen's */
int scrobble_overlay_key(ui_key_t k)
{
    if (!g_ov) return 0;
    switch (k) {
    case KEYS_PLAYERS:
        return 0;                              /* the music's and the screen's, as anywhere */
    case UI_KEY_BACK: case UI_KEY_BACK_LONG:
        if (g_ov_svc >= 0) scrob_sign_in_cancel((scrob_service_t)g_ov_svc);
        ov_close();
        page_changed(L_SCROBBLE, 0);
        return 1;
    default:
        return 1;
    }
}

/* ---------- once a second ---------- */

void ui_scrobble_tick(void)
{
    /* a session given: kept in the settings */
    scrob_service_t s;
    char user[64], key[64];
    while (scrob_take_session(&s, user, sizeof user, key, sizeof key)) {
        settings_set(KEY_USER[s], user);
        settings_set(KEY_SESSION[s], key);
    }
    /* the settings reset: signed out of everything (not one just signed in to, its session on its way here) */
    for (int i = 0; i < SCROB_N; i++) {
        scrob_status_t st;
        scrob_status((scrob_service_t)i, &st);
        if (signed_in(&st) && !st.unsaved && !settings_get(KEY_SESSION[i], "")[0]) scrob_sign_out((scrob_service_t)i);
    }
    unsigned q = scrob_seq();
    if (q != g_seq) {
        g_seq = q;
        ov_update();
        /* ListenBrainz's token checked: how it went (Libre.fm's sign-in has its screen for that) */
        scrob_status_t st;
        scrob_status(SCROB_LISTENBRAINZ, &st);
        if (g_was[SCROB_LISTENBRAINZ] == SCROB_ASKING && st.state != SCROB_ASKING) {
            char t[120];
            if (st.state == SCROB_ON) tr_fill(t, sizeof t, "Signed in as %s", st.user, NULL);
            else snprintf(t, sizeof t, "%s", tr(st.problem[0] ? st.problem : "Not signed in"));
            ui_toast(t, 3000);
        }
        g_was[SCROB_LISTENBRAINZ] = st.state;
        if (S.stack[S.depth - 1].kind == L_SCROBBLE || S.stack[S.depth - 1].kind == L_LIBRARY) page_changed(S.stack[S.depth - 1].kind, 0);
    }
    if (g_ov && (S.stack[S.depth - 1].kind != L_SCROBBLE || S.now_playing_view)) {   /* (moved away from under it: Now Playing's key) */
        if (g_ov_svc >= 0) scrob_sign_in_cancel((scrob_service_t)g_ov_svc);
        ov_close();
    }
    /* a song started: told as now playing (the library's songs, not the radio's or a podcast's) */
    if (S.player && S.now.playing && !S.now.radio && !S.now.podcast && S.now.track.id > 0 && S.now.track.id != g_told_id) {
        g_told_id = S.now.track.id;
        scrob_now_playing(S.now.track.artist, S.now.track.title, S.now.track.album, (int)(S.now.track.duration_ms / 1000));
    }
}

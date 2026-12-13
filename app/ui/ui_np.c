/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Now Playing: its parts and its cover, what it and every layout are told (the calls and states), and the timer of what moves in one. */
#include "ui/ui_internal.h"

#include <sys/stat.h>

/* Now Playing's parts, made from its layout: Fathom's own (ui/layout.h), in
 * the theme's colours and with its [shape] switches (np_build) */
layout_t g_np_layout;

/* The checks' and the screenshots' meter: these bands, not the player's (what
 * the simulator plays depends on the moment: its pictures would) */
static int g_meter_fixed;
static uint8_t g_meter_bands[METER_BANDS];

int ui_test_meter_level(void) { return S.now_playing_view ? lay_meter_level(&S.np_view) : -1; }
int ui_test_meter_on(void) { return S.meter_on; }
int ui_test_dial(void) { return S.now_playing_view ? lay_dial_tenths(&S.np_view) : INT32_MIN; }
int ui_test_spin(void) { return S.spin_at; }

void ui_test_meter(const uint8_t *bands)
{
    g_meter_fixed = bands != NULL;
    if (bands) memcpy(g_meter_bands, bands, sizeof g_meter_bands);
}

/* A layout's strips of frames (an image with frames): moved 25 times a
 * second, each at its own fps, while the header or Now Playing showing has
 * one and the screen is lit; else the timer sleeps. Now Playing's spectrum
 * meters too: the bands of what is heard (the player measures them only then) */
static void meter_step(uint32_t ms)
{
    if (!S.now_playing_view || !S.np_view.n_meter || ui_covered()) return;
    uint8_t b[METER_BANDS];
    int ok = g_meter_fixed ? (S.now.playing && (memcpy(b, g_meter_bands, sizeof b), 1))
                           : S.player && player_meter(S.player, b);
    S.meter_busy = lay_meter(&S.np_view, ok ? b : NULL, METER_BANDS, ms);   /* (still falling, or lit) */
}

/* The music's level ([progress] source = level, level_left, level_right; a dial's, a strip's), as a
 * VU meter's needle moves: towards what is heard, by a first-order lag of 65 ms (99 % of a step in
 * 300 ms, up and down alike), 25 times a second. Paused or between songs, it falls to 0; DSD sent
 * as DoP has none (the engine doesn't measure it) and shows 0. (The pictures' sample: 72, 76, 66.) */
static void level_step(uint32_t ms)
{
    uint32_t dt = S.level_ms ? ms - S.level_ms : 40;
    S.level_ms = ms;
    if (!S.level_on) return;
    if (dt > 500) dt = 500;
    uint8_t raw[3] = {0, 0, 0};
    int ok = g_meter_fixed ? S.now.playing && (raw[0] = 72, raw[1] = 76, raw[2] = 66, 1)
                           : S.player && player_level(S.player, raw);
    int shown[3], moved = 0, busy = 0;
    for (int k = 0; k < 3; k++) {
        int to = ok ? raw[k] << 8 : 0, q = S.level_q[k];
        q += (int)((int64_t)(to - q) * (int)dt / ((int)dt + 65));
        if (abs(to - q) < 128) q = to;             /* (within half a step: there) */
        moved |= (q >> 8) != (S.level_q[k] >> 8);
        S.level_q[k] = q;
        shown[k] = q >> 8;
        busy |= q > 0;
    }
    /* (and while a bar's peak is still falling to its level: peak = yes) */
    int peak = 0;
    if ((moved || S.level_peak) && S.now_playing_view && !ui_covered()) peak = lay_levels(&S.np_view, shown, ms);
    S.level_peak = peak;
    S.level_busy = busy || peak;
}

int ui_test_music_level(int k) { return k >= 0 && k < 3 ? S.level_q[k] >> 8 : -1; }
int ui_test_level_on(void) { return S.level_on; }
const char *ui_test_lyric_line(int next) { return S.ll_timer ? lyric_line(next) : NULL; }
/* (tests) Now Playing's cover as drawn: how many colours it has (3: more than two), and the first two found */
int ui_test_np_cover_colours(unsigned *a, unsigned *b)
{
    const uint16_t *p = (const uint16_t *)(const void *)S.art_dsc.data;
    int n = (int)S.art_dsc.header.w * (int)S.art_dsc.header.h, seen = 0;
    uint16_t c[2] = {0, 0};
    for (int i = 0; p && i < n && seen < 3; i++) {
        if (seen && p[i] == c[0]) continue;
        if (seen > 1 && p[i] == c[1]) continue;
        if (seen < 2) c[seen] = p[i];
        seen++;
    }
    if (a) *a = c[0];
    if (b) *b = c[1];
    return seen;
}

int ui_test_backdrop(void)
{
    if (!S.np_view.bd) return -1;
    return !S.np_view.bd_px ? 0 : lv_obj_has_flag(S.np_view.bd_img, LV_OBJ_FLAG_HIDDEN) ? 1 : 2;
}

/* A spinning cover ([cover] spin = turns a minute): it turns while it plays, as
 * time goes, and is drawn again in steps, at most 8 a second (each a whole
 * frame sent to the panel, and the turned picture drawn: about 8 % of the H2's
 * processor at 12 a second, smoothed): 2 degrees at least, more for a fast spin */
static void spin_step(uint32_t ms)
{
    const lay_cover_t *c = lay_cover(&S.np_view);
    uint32_t dt = S.spin_ms ? ms - S.spin_ms : 0;
    S.spin_ms = ms;
    if (!S.now_playing_view || !c->spin || !c->img || !S.now.playing || dt > 500) return;   /* (paused: still; a gap: no jump) */
    S.spin_acc = (S.spin_acc + (int64_t)c->spin * 3600 * dt) % ((int64_t)3600 * 60000);
    int tenths = (int)(S.spin_acc / 60000), step = c->spin * 15 / 2 < 20 ? 20 : c->spin * 15 / 2;   /* (6 x rpm degrees a second / 8) */
    int at = tenths - tenths % step;
    if (at != S.spin_at) {
        S.spin_at = at;
        lv_image_set_rotation(c->img, at);
    }
}

/* A screen over everything (Lyrics, About > Clock, What's new, the update's, the scan's,
 * the uninstall's): the header and Now Playing under it are unseen, and nothing of
 * theirs moves (Now Playing's strips, meter and cover went on under the lyrics, 25
 * frames a second drawn for nothing; the player measured the music for the meter) */
int ui_covered(void) { return S.lyr_ov || S.clk_ov || S.upd_ov || S.scan_ov || S.wn_ov || S.uni_ov; }

/* ...one opened or put away: what is under it stops, or moves again */
void ui_cover_changed(void)
{
    anim_arm();
    if (!S.asleep) marquee_arm();
}

/* What the timer is for now: strips of frames showing (those their states show: a strip
 * with when = playing, paused, had it wake 25 times a second); a meter while it plays or
 * still falls after; a cover turning while it plays. Paused, with the meter down, it
 * sleeps: 25 wakes a second for nothing to move. Nothing under a screen over everything. */
static int anim_wanted(void)
{
    if (S.asleep) return 0;
    if (S.meter_on && (S.now.playing || S.meter_busy)) return 1;
    if (S.level_on && (S.now.playing || S.level_busy)) return 1;
    if (ui_covered()) return 0;
    return (S.hdr_view.n_anim_on && !S.hdr_off) || (S.np_view.n_anim_on && S.now_playing_view) ||
           (lay_cover(&S.np_view)->spin && S.now_playing_view && S.now.playing);
}

static void anim_tick(lv_timer_t *t)
{
    uint32_t ms = lv_tick_get();
    int seen = !ui_covered();
    if (!S.hdr_off && seen) lay_animate(&S.hdr_view, ms);
    if (S.now_playing_view && seen) lay_animate(&S.np_view, ms);
    meter_step(ms);
    level_step(ms);
    spin_step(ms);
    if (!anim_wanted()) lv_timer_pause(t);       /* (a play, a screen: anim_arm wakes it) */
}

void anim_arm(void)
{
    int seen = !S.asleep && S.now_playing_view && !ui_covered();
    int meter = seen && S.np_view.n_meter, level = seen && S.np_view.n_level;
    /* (measured only while one shows: the bands, the level, or both; the level alone costs no FFT) */
    if (S.player && (meter != S.meter_on || level != S.level_on))
        player_meter_on(S.player, (meter ? METER_WANT_BANDS : 0) | (level ? METER_WANT_LEVEL : 0));
    S.meter_on = meter;
    if (!level && S.level_on) memset(S.level_q, 0, sizeof S.level_q);   /* (shown again: from 0, rising) */
    S.level_on = level;
    int want = anim_wanted();
    if (want && !S.anim_timer) S.anim_timer = lv_timer_create(anim_tick, 40, NULL);
    if (S.anim_timer) {
        if (want) lv_timer_resume(S.anim_timer);
        else lv_timer_pause(S.anim_timer);
    }
}

/* The cover's pixels as Now Playing draws them: art_px as it is at the size the
 * library keeps covers in, or made the size of the layout's cover. After
 * anything new is put in art_px. */
void np_art_fresh(void)
{
    const lay_cover_t *cv = lay_cover(&S.np_view);
    int size = cv->size, round = cv->round;
    S.art_rgb = layout_art_colour(S.art_px, LIB_ART_LARGE, 4);   /* (the cover's colours, for a layout's art, art_dim, art_text) */
    if (size == LIB_ART_LARGE && !round && !cover_inked()) {
        free(S.art_fit);
        S.art_fit = NULL;
    } else if (!S.art_fit || S.art_fit_size != size || S.art_fit_round != round) {
        free(S.art_fit);
        S.art_fit = malloc((size_t)size * size * (round ? 3 : 2));
        S.art_fit_size = size;
        S.art_fit_round = round;
        if (S.art_fit && round) {
            /* a round cover, turning: after its pixels, how much of each shows (RGB565A8),
             * a circle with soft edges; made once for the size, whatever album it holds
             * (clipping the corners as it was drawn took a layer at every turn) */
            uint8_t *a = (uint8_t *)S.art_fit + (size_t)size * size * 2;
            for (int y = 0; y < size; y++)
                for (int x = 0; x < size; x++) {
                    int in = 0;                    /* of 16 points in the pixel, those inside the circle */
                    for (int sy = 0; sy < 4; sy++)
                        for (int sx = 0; sx < 4; sx++) {
                            int dx = 8 * x + 2 * sx + 1 - 4 * size, dy = 8 * y + 2 * sy + 1 - 4 * size;   /* (eighths of a pixel) */
                            in += dx * dx + dy * dy <= 16 * size * size;
                        }
                    a[y * size + x] = (uint8_t)(in * 255 / 16);
                }
        }
    }
    if (S.art_fit) {
        if (size == LIB_ART_LARGE) memcpy(S.art_fit, S.art_px, (size_t)size * size * 2);
        else lay_scale_565(S.art_px, LIB_ART_LARGE, S.art_fit, size);
        cover_ink(S.art_fit, size, size, 1);    /* (a theme's [covers] style = dither: its own pixels, art_px as read) */
        image_dsc(&S.art_dsc, round ? LV_COLOR_FORMAT_RGB565A8 : LV_COLOR_FORMAT_RGB565, size, size, S.art_fit,
                  (size_t)size * size * (round ? 3 : 2));
    } else {                                    /* (or no memory for it: its top left corner, at its own size) */
        image_dsc(&S.art_dsc, LV_COLOR_FORMAT_RGB565, LIB_ART_LARGE, LIB_ART_LARGE, S.art_px, sizeof S.art_px);
    }
    lv_image_cache_drop(&S.art_dsc);            /* same descriptor, new pixels */
    lv_obj_invalidate(S.np_img);
    lay_backdrop(&S.np_view, S.art_px, LIB_ART_LARGE);   /* (a layout's backdrop: the cover blurred, once per cover) */
}

void np_build(void)
{
    /* the theme's own, if its folder has one that can be used; else Fathom's */
    screen_layout(LAYOUT_NOWPLAYING, &g_np_layout, "Now Playing's");
    S.wave_use_stale = 1;
    /* beside the header (under it, or above it at the screen's foot), or the whole screen */
    lv_obj_set_pos(S.np, 0, np_top());
    lv_obj_set_size(S.np, UI_W, np_h());
    for (int i = 0; i < HDR_SLOTS; i++)
        if (S.h_pulse && (S.h_pulse == S.np_slot_img[i] || S.h_pulse == S.np_slot_sym[i])) {
            S.h_pulse = NULL;                 /* (as the header's: the pulse goes on, on the new icon) */
            S.h_pulse_moved = 1;
        }
    memset(S.np_slot_img, 0, sizeof S.np_slot_img);
    memset(S.np_slot_sym, 0, sizeof S.np_slot_sym);
    lay_build(&S.np_view, S.np, &g_np_layout);
    if (S.np_view.icons) status_slots(S.np_view.icons, S.np_slot_img, S.np_slot_sym);   /* (on the whole screen: the status icons) */
    const lay_cover_t *c = lay_cover(&S.np_view);
    S.np_img = c->img;
    S.np_radio = c->icon;
    S.np_radio_px = c->icon_px;
    S.np_pause = c->pause;
    S.np_seq = (uint32_t)-1;                /* (the cover's picture: read into the new parts) */
    np_art_fresh();
}

static void fmt_rate(char *b, size_t n, uint32_t rate)
{
    if (rate % 1000 == 0) snprintf(b, n, "%u", rate / 1000);
    else snprintf(b, n, "%u.%u", rate / 1000, (rate % 1000) / 100);
}

/* The station's logo is no longer what art_px holds: read again when it's wanted */
void logo_forget(void)
{
    S.radio_logo = 0;
    snprintf(S.logo_url, sizeof S.logo_url, "?");
}

/* On the radio with no cover for the song: the station's own logo, if it's on
 * the card at Now Playing's size (a station of yours whose icon was fetched).
 * Read once for a station, and again when the icons on the card change. 1 if
 * art_px holds it. */
static int radio_logo(void)
{
    const radio_station_t *st = S.player ? player_radio_station(S.player) : NULL;
    unsigned seq = ricon_seq();
    const char *url = st ? st->url : "";
    if (strcmp(url, S.logo_url) || seq != S.logo_seq) {
        snprintf(S.logo_url, sizeof S.logo_url, "%s", url);
        S.logo_seq = seq;
        S.radio_logo = radio_logo_read(st, S.art_px);
        if (S.radio_logo) np_art_fresh();
    }
    return S.radio_logo;
}

/* Cover art for the current track, from the library's RGB565 cache. */
void load_art(void)
{
    S.np_seq = S.player ? player_seq(S.player) : 0;
    if (S.now.radio) return;           /* the radio's cover comes by ui_set_radio_art */
    S.radio_art = 0;
    logo_forget();                     /* (art_px is about to hold something else) */
    if (S.now.podcast) {               /* the show's, kept small on the card */
        S.pod_cover = pod_cover_read(S.art_px, sizeof S.art_px);
        if (S.pod_cover) {
            np_art_fresh();
            lv_image_set_src(S.np_img, &S.art_dsc);
        }
        return;
    }
    int ok = S.lib && S.now.active &&
             library_art(S.lib, S.now.track.album_id, LIB_ART_LARGE, S.art_px) == 0;
    if (ok) {
        np_art_fresh();
        lv_image_set_src(S.np_img, &S.art_dsc);
    }
    show(S.np_img, ok);
}

/* A Home item's icon, big, in the cover's place (the radio's, a podcast's) */
static void np_icon(int h)
{
    int pix = T()->icons_pixel;
    show(S.np_img, 0);
    show(S.np_radio_px, pix);
    show(S.np_radio, !pix && S.f->icon);
    if (pix && lv_image_get_src(S.np_radio_px) != pixel_icon_big(h)) {
        lv_image_set_src(S.np_radio_px, pixel_icon_big(h));
        lv_obj_center(S.np_radio_px);
    }
    if (!pix && S.f->icon) {
        char g[5];
        utf8_of(HOME_ICON[h], g);
        set_text(S.np_radio, g);
        if (lv_obj_get_style_align(S.np_radio, 0) != LV_ALIGN_CENTER) lv_obj_center(S.np_radio);   /* (once: it redraws) */
    }
}

/* What Now Playing's layout is told: the texts are kept here until it has drawn them */
static struct {
    char position[32], remaining[32], length[32], format[48], bits[8], rate[16], output[112], next[300], queue[32],
         index[12], count[12], track[12], disc[12], year[12], clock[24], battery[8], sleep[40], volume[8], volume_db[12],
         clock24[8], clock12[24], date[40], weekday[48], percent[8], bitrate[12];
} NPV;
#define NP_ON(v, name, on) do { if (on) (v)->flags |= LAYOUT_BIT(LF_##name); } while (0)

/* The states every screen has, as a layout's flags: how it plays, the battery,
 * the links, the keys lit, the sleep timer (sleep: its minutes, player_sleep_minutes) */
static layout_flags_t common_flags(int sleep)
{
    layout_flags_t f = 0;
#define ON(name, on) do { if (on) f |= LAYOUT_BIT(LF_##name); } while (0)
    ON(playing, S.now.playing);
    ON(paused, S.now.active && !S.now.playing && !S.now.stopped);
    ON(stopped, !S.now.active || S.now.stopped);
    ON(shuffle, S.now.shuffle);
    ON(repeat, S.now.repeat == REPEAT_ALL);
    ON(repeat_one, S.now.repeat == REPEAT_ONE);
    ON(eq, S.eq_name[0] && !S.pure);
    ON(charging, S.charging);
    ON(bluetooth, S.bt_link == UI_BT_LINK_CONNECTED);
    ON(wifi, S.wifi_link == 2);
    ON(low_battery, S.battery_pct >= 0 && S.battery_pct <= 15 && !S.charging);
    ON(headphones, !strcmp(S.output, "Headphones"));
    ON(line_out, !strcmp(S.output, "Line out"));
    ON(prev_key, S.key_lit[0] != 0);
    ON(next_key, S.key_lit[1] != 0);
    ON(sleep, sleep != 0);
#undef ON
    return f;
}

/* ...as they are now: what the rows, the tiles and the header's icons are coloured
 * in. Asked at every frame of the selection's slide, which had the texts made too
 * (the time of day in the time zone's rules, the sleep timer's minutes) for nothing. */
layout_flags_t states_now(void)
{
    return common_flags(S.player ? player_sleep_minutes(S.player) : 0);
}

/* The calls and states every screen has: the time of day, the battery, how it plays */
void lay_common(lay_values_t *v)
{
    /* the time of day, and the day: worked out again only in another minute or time zone (the
     * zones' offsets and changes are whole minutes: within a minute it reads the same); said
     * each time, in the language and kind of clock chosen now */
    static int64_t clock_min = -1, clock_local;
    static int clock_zone = -1;
    static dt_t at;
    int64_t now = (int64_t)time(NULL);
    NPV.battery[0] = '\0';
    if (netclock_unset_at(now)) {
        NPV.clock[0] = NPV.clock24[0] = NPV.clock12[0] = NPV.date[0] = NPV.weekday[0] = '\0';
        clock_min = -1;
    } else {
        int z = ui_zone();
        if (now / 60 != clock_min || z != clock_zone) {
            clock_local = tz_to_local(z, now);
            dt_split(clock_local, &at);
            clock_min = now / 60;
            clock_zone = z;
        }
        ui_time_text(at.hour, at.min, 0, NPV.clock24, sizeof NPV.clock24);
        ui_time_text(at.hour, at.min, 1, NPV.clock12, sizeof NPV.clock12);
        snprintf(NPV.clock, sizeof NPV.clock, "%s", ui_clock_12h() ? NPV.clock12 : NPV.clock24);
        char d[8];
        snprintf(d, sizeof d, "%d", at.day % 100);
        snprintf(NPV.date, sizeof NPV.date, "%s %s", d, ui_month(at.mon));   /* (as About's and the battery's days) */
        snprintf(NPV.weekday, sizeof NPV.weekday, "%s", ui_weekday(clock_local));
    }
    if (S.battery_pct >= 0) snprintf(NPV.battery, sizeof NPV.battery, "%d%%", S.battery_pct > 100 ? 100 : S.battery_pct);
    v->text[LC_clock] = NPV.clock;
    v->text[LC_clock24] = NPV.clock24;
    v->text[LC_clock12] = NPV.clock12;
    v->text[LC_date] = NPV.date;
    v->text[LC_weekday] = NPV.weekday;
    v->text[LC_battery] = NPV.battery;
    v->num[LSRC_BATTERY] = S.battery_pct >= 0 ? S.battery_pct : 0;
    v->max[LSRC_BATTERY] = 100;
    /* the volume: 0 to 100 as a text, its own steps for a picture or bar (a knob turned) */
    int vol_known = S.vol_value >= 0 && S.vol_max > 0;
    NPV.volume[0] = '\0';
    if (vol_known) snprintf(NPV.volume, sizeof NPV.volume, "%d", (S.vol_value * 100 + S.vol_max / 2) / S.vol_max);
    v->text[LC_volume] = NPV.volume;
    NPV.volume_db[0] = '\0';                        /* (in dB: -6, -6.5, 0; whole dBs as they step by one) */
    if (vol_known && S.vol_cdb != UI_VOLUME_NO_DB) {
        int a = S.vol_cdb < 0 ? -S.vol_cdb : S.vol_cdb, tenths = (a + 5) / 10;
        if (tenths % 10) snprintf(NPV.volume_db, sizeof NPV.volume_db, "%s%d.%d", S.vol_cdb < 0 ? "-" : "", tenths / 10, tenths % 10);
        else snprintf(NPV.volume_db, sizeof NPV.volume_db, "%s%d", S.vol_cdb < 0 && tenths ? "-" : "", tenths / 10);
    }
    v->text[LC_volume_db] = NPV.volume_db;
    v->num[LSRC_VOLUME] = vol_known ? S.vol_value : 0;
    v->max[LSRC_VOLUME] = vol_known ? S.vol_max : 0;
    /* the sleep timer: minutes left (rounded up: "1 min" until it stops), or the end of the album */
    int sleep = S.player ? player_sleep_minutes(S.player) : 0;
    NPV.sleep[0] = '\0';
    if (sleep == PLAYER_SLEEP_END_ALBUM) snprintf(NPV.sleep, sizeof NPV.sleep, "%s", tr("End of album"));
    else if (sleep > 0) tr_num(NPV.sleep, sizeof NPV.sleep, "%s min", (long)((player_sleep_left_ms(S.player) + 59999) / 60000));
    v->text[LC_sleep] = NPV.sleep;
    v->flags |= common_flags(sleep);
}

/* What kind of file: lossless (by its codec), and more than CD quality */
static int np_lossless(const lib_track_t *t)
{
    static const char *const LOSSLESS[] = {"FLAC", "ALAC", "WAV", "AIFF", "APE", "WavPack"};
    if (!strncmp(t->codec, "DSD", 3)) return 1;
    for (int i = 0; i < COUNT_OF(LOSSLESS); i++)
        if (!strcmp(t->codec, LOSSLESS[i])) return 1;
    return 0;
}

/* Whether the song playing is a favourite: asked of the library once per song
 * (and again after Menu's Add to / Remove from favourites), not every second */
static int np_favourite(int64_t id)
{
    if (!S.lib || id <= 0) return 0;
    if (id != S.np_fav_id || S.np_fav_gen != S.fav_gen) {
        S.np_fav_id = id;
        S.np_fav_gen = S.fav_gen;
        S.np_fav = library_favourite(S.lib, id) > 0;
    }
    return S.np_fav;
}

/* The format as Fathom writes it ("FLAC 16/44.1 · EQ"), and its parts */
static void np_format(lay_values_t *v, const lib_track_t *t)
{
    char *b = NPV.format;
    size_t n = sizeof NPV.format;
    fmt_rate(NPV.rate, sizeof NPV.rate, t->sample_rate);
    if (t->bits == 1) snprintf(b, n, "%s", t->codec);          /* DSD: "DSD64" says it all */
    else if (t->bits) snprintf(b, n, "%s %u/%s", t->codec, t->bits, NPV.rate);
    else snprintf(b, n, "%s %s", t->codec, NPV.rate);
    if (S.eq_name[0] && !S.pure) snprintf(b + strlen(b), n - strlen(b), " \xC2\xB7 EQ");   /* not bit-perfect */
    NPV.bits[0] = '\0';
    if (t->bits > 1) snprintf(NPV.bits, sizeof NPV.bits, "%u", t->bits);
    v->text[LC_format] = b;
    v->text[LC_codec] = t->codec;
    v->text[LC_bits] = NPV.bits;
    v->text[LC_rate] = t->sample_rate ? NPV.rate : "";
}

/* What Now Playing says of a song beyond what the player keeps of it: its album's artist,
 * genre and composer (the library's), its file's name and folder, its average bitrate.
 * Read once per song (again after a rescan, and when its length becomes known), not every
 * second: a query and, for a podcast's file, a stat. */
static struct {
    int64_t id;
    uint32_t seq, len_s;
    unsigned gen;
    int set;
    lib_track_more_t more;
    char file[256], folder[256], bitrate[12];
} NPX;

static void np_more(lay_values_t *v, const lib_track_t *t)
{
    uint32_t seq = S.player ? player_seq(S.player) : 0, len_s = S.now.len_ms / 1000;
    if (!NPX.set || NPX.id != t->id || NPX.seq != seq || NPX.gen != S.lib_gen || NPX.len_s != len_s) {
        NPX.set = 1;
        NPX.id = t->id;
        NPX.seq = seq;
        NPX.gen = S.lib_gen;
        NPX.len_s = len_s;
        memset(&NPX.more, 0, sizeof NPX.more);
        NPX.file[0] = NPX.folder[0] = NPX.bitrate[0] = '\0';
        int64_t size = 0;
        int cue = cue_part_suffix(t->path) != NULL;   /* (a CUE sheet's track: a part of its file) */
        if (!S.now.podcast && S.lib && t->id > 0 && library_track_more(S.lib, t->id, &NPX.more) == 0) size = NPX.more.size;
        else if (S.now.podcast && strncmp(t->path, "http", 4)) {   /* (a downloaded episode: its file, on the card) */
            struct stat st;
            if (!stat(t->path, &st)) size = (int64_t)st.st_size;
        }
        if (!S.now.podcast) {          /* the file's name and its folder's (an episode's are the player's own) */
            char buf[sizeof t->path];
            const char *f = cue ? cue_part_file(t->path, buf, sizeof buf) : t->path;
            const char *slash = f ? strrchr(f, '/') : NULL;
            if (slash) {
                snprintf(NPX.file, sizeof NPX.file, "%s", slash + 1);
                const char *up = slash;
                while (up > f && up[-1] != '/') up--;
                snprintf(NPX.folder, sizeof NPX.folder, "%.*s", (int)(slash - up), up);
            }
        }
        /* its average: the file's bits over its length (a CUE track's file holds others too: none) */
        if (size > 0 && S.now.len_ms >= 1000 && !cue)
            snprintf(NPX.bitrate, sizeof NPX.bitrate, "%lld", (long long)((size * 8 + S.now.len_ms / 2) / S.now.len_ms));
    }
    v->text[LC_album_artist] = NPX.more.album_artist;
    v->text[LC_genre] = NPX.more.genre;
    v->text[LC_composer] = NPX.more.composer;
    v->text[LC_file] = NPX.file;
    v->text[LC_folder] = NPX.folder;
    /* a stream (an episode played from the internet): the bitrate it says it has */
    NPV.bitrate[0] = '\0';
    if (S.now.fmt.kbps && !strncmp(t->path, "http", 4)) snprintf(NPV.bitrate, sizeof NPV.bitrate, "%u", (unsigned)S.now.fmt.kbps);
    v->text[LC_bitrate] = NPV.bitrate[0] ? NPV.bitrate : NPX.bitrate;
}

/* The states that say a call has something to show: an empty tag's line hidden ("Disc
 * {disc}" with when = disc), for what is loaded */
static void np_tags(lay_values_t *v)
{
    static const struct { uint8_t call, flag; } TAGS[] = {
        {LC_artist, LF_artist}, {LC_album, LF_album}, {LC_track, LF_track}, {LC_disc, LF_disc}, {LC_year, LF_year},
        {LC_album_artist, LF_album_artist}, {LC_genre, LF_genre}, {LC_composer, LF_composer}, {LC_bitrate, LF_bitrate},
        {LC_bits, LF_bits}};
    for (int i = 0; i < COUNT_OF(TAGS); i++)
        if (v->text[TAGS[i].call] && v->text[TAGS[i].call][0]) v->flags |= LAYOUT_BIT(TAGS[i].flag);
}

/* Now Playing for a radio station: what it says is playing, the station, the
 * stream's format; time listened and "Live" under the bar, which stays empty. */
static void render_np_radio(lay_values_t *v, int quiet)
{
    const lib_track_t *t = &S.now.track;
    int art = !quiet && (S.radio_art || radio_logo());   /* the song's cover, else the station's logo, else the radio's icon */
    if (quiet) ;
    else if (art) {
        if (lv_image_get_src(S.np_img) != &S.art_dsc) lv_image_set_src(S.np_img, &S.art_dsc);
        show(S.np_img, 1);
        show(S.np_radio_px, 0);
        show(S.np_radio, 0);
    } else {
        np_icon(H_RADIO);
    }
    if (!quiet) hdr_title(tr("Radio"));
    /* The station in the big title (what's on is the question when listening to
     * radio), then the song and its artist, when the station says. (The player
     * gives the station as the album, and as the title when there's no song.) */
    int song = t->title[0] && strcmp(t->title, t->album), live = S.now.playing && !S.now.connecting;
    v->text[LC_title] = t->album;
    v->text[LC_artist] = song ? t->title : "";
    v->text[LC_album] = song ? t->artist : "";
    np_format(v, t);
    if (!(t->sample_rate && t->codec[0] && live)) v->text[LC_format] = "";
    NPV.bitrate[0] = '\0';                 /* (the stream's, as it says, while it plays) */
    if (live && S.now.fmt.kbps) snprintf(NPV.bitrate, sizeof NPV.bitrate, "%u", (unsigned)S.now.fmt.kbps);
    v->text[LC_bitrate] = NPV.bitrate;
    v->text[LC_state] = tr(S.now.radio_failed ? "Can't reach the station"
                           : !S.now.playing ? "Stopped"
                           : S.now.connecting ? "Connecting\xE2\x80\xA6" : "Live");
    NPV.position[0] = '\0';
    if (live) fmt_time(NPV.position, sizeof NPV.position, (int)(S.now.pos_ms / 1000), 0);
    v->text[LC_position] = NPV.position;
    if (!quiet) show(S.np_pause, 0);
    /* (the output's name is in the middle of that line: it gives way to a long
     * state at the right, "Can't reach the station": the layout's gives_way_to) */
    v->text[LC_output] = tr(S.output);
    NPV.next[0] = '\0';
    const radio_station_t *after = S.now.count > 1 && S.player ? player_radio_at(S.player, (S.now.index + 1) % S.now.count) : NULL;
    if (after) snprintf(NPV.next, sizeof NPV.next, "%s %s", tr("Next:"), after->name);
    v->text[LC_next] = NPV.next;
    v->text[LC_next_title] = after ? after->name : "";
    NP_ON(v, next, after != NULL);
    NP_ON(v, live, live);
    NP_ON(v, connecting, S.now.connecting);
    np_tags(v);
}

/* The cover's colours as the cover showing now gives them (none: the
 * theme's); the header drawn again when they change, it may use them too */
static void np_art_colours(void)
{
    if (layout_set_art(S.now.active && !lv_obj_has_flag(S.np_img, LV_OBJ_FLAG_HIDDEN), S.art_rgb)) hdr_update();
}

/* Whether what plays has a picture, asked while Now Playing isn't the screen (a header or a footer over a
 * list): as Now Playing would show it, the cover read at a new song for it. */
static int np_cover_off_screen(void)
{
    if (!S.now.active || !S.np_img) return 0;
    if (S.now.radio) return S.radio_art || radio_logo();     /* (the song's cover, else the station's logo) */
    if (S.player && player_seq(S.player) != S.np_seq) load_art();
    return S.now.podcast ? S.pod_cover : !lv_obj_has_flag(S.np_img, LV_OBJ_FLAG_HIDDEN);
}

/* The `cover` state. Over a list, for a header or a footer that names it: the answer the header's art
 * colours come from. (It was the picture as Now Playing last drew it: a station with a logo started from
 * the Radio list left a header's `bg.cover = art` plain until Now Playing was opened, and a station
 * without one kept the last album's `cover`. Not asked for a layout that doesn't name the state: the
 * cover isn't read from the card for nothing.) */
static int np_cover_state(int quiet)
{
    if (quiet && !S.now_playing_view &&
        (layout_names_flag(&g_hdr_layout, LF_cover) || (S.foot_on && layout_names_flag(&g_foot_layout, LF_cover))))
        return np_cover_off_screen();
    return !lv_obj_has_flag(S.np_img, LV_OBJ_FLAG_HIDDEN);
}

/* A header that takes the cover's colours, over a list: the cover read at a new song there too. (It was read
 * on Now Playing only: such a header kept the theme's own colour after a start, and the last album's colour
 * after a song, until Now Playing was opened.) */
void hdr_art_refresh(void)
{
    if (!g_hdr_layout.names_art || S.now_playing_view || !S.np_img) return;
    if (layout_set_art(np_cover_off_screen(), S.art_rgb)) hdr_update();
}

/* What Now Playing says now, as calls and states: for Now Playing itself, or
 * (quiet) for a footer under the lists, which leaves Now Playing's own parts
 * (its cover, the header's title) as they are */
void np_fill(lay_values_t *v, int quiet)
{
    memset(v, 0, sizeof *v);
    v->marker = -1;
    lay_common(v);
    v->icons_w = S.hdr_icons_w;             /* (its own row of status icons, on the whole screen) */
    /* (the header's title is set once per render: setting it to one text and
     * then another redraws it, every second) */
    if (!S.now.active || S.now.radio || !(S.now.count > 1 && S.now.index >= 0 && S.now.index < S.now.count))
        if (!quiet) hdr_title(tr(S.now.active && S.now.radio ? "Radio" : S.now.active && S.now.podcast ? "Podcast" : S.now.active && !S.now.playing ? "Paused" : "Playing"));
    if (!S.now.active) {
        v->text[LC_title] = tr("Nothing playing");
        v->text[LC_artist] = tr("Choose an album, or Shuffle all songs");
        v->text[LC_state] = tr("Stopped");
        show(S.np_img, 0);
        show(S.np_radio, 0);
        show(S.np_radio_px, 0);
        show(S.np_pause, 0);
        if (!quiet) np_art_colours();
        return;
    }
    if (!quiet && S.player && player_seq(S.player) != S.np_seq) load_art();
    NP_ON(v, active, 1);
    NP_ON(v, radio, S.now.radio);
    NP_ON(v, podcast, S.now.podcast);
    NP_ON(v, stop_after, S.now.stop_after);
    int queued = S.now.count > 1 && S.now.index >= 0 && S.now.index < S.now.count;   /* where in the queue */
    NPV.queue[0] = NPV.index[0] = NPV.count[0] = '\0';
    if (queued) snprintf(NPV.queue, sizeof NPV.queue, "%d/%d", S.now.index + 1, S.now.count);
    if (S.now.index >= 0) snprintf(NPV.index, sizeof NPV.index, "%d", S.now.index + 1);
    if (S.now.count > 0) snprintf(NPV.count, sizeof NPV.count, "%d", S.now.count);
    v->text[LC_queue] = NPV.queue;
    v->text[LC_index] = NPV.index;
    v->text[LC_count] = NPV.count;
    NP_ON(v, queue, queued);
    if (S.now.radio) {
        render_np_radio(v, quiet);
        NP_ON(v, cover, np_cover_state(quiet));
        if (!quiet) np_art_colours();
        return;
    }
    if (queued && !quiet) {
        char h[48];
        /* "Playing" or "Paused" (it said "Now playing": the status icons need the room) */
        snprintf(h, sizeof h, "%s \xC2\xB7 %d/%d", tr(S.now.playing ? "Playing" : "Paused"), S.now.index + 1, S.now.count);
        /* too wide beside the status icons (a big queue, a wide font, five icons): the numbers alone */
        int room = S.h_left ? lv_obj_get_style_width(S.h_left, 0) : 0;   /* (as the header's status last left it) */
        if (room <= 0 || room > UI_W / 2 + 30) room = UI_W / 2 + 30;
        if (text_w_kept(h, S.f->head) > room) snprintf(h, sizeof h, "%d/%d", S.now.index + 1, S.now.count);
        hdr_title(h);
    }
    const lib_track_t *t = &S.now.track;
    v->text[LC_title] = t->title;
    v->text[LC_artist] = t->artist;
    if (S.now.podcast) {               /* an episode: the show's cover (or the podcast icon), the show under the title */
        if (quiet) ;
        else if (S.pod_cover) {
            if (lv_image_get_src(S.np_img) != &S.art_dsc) lv_image_set_src(S.np_img, &S.art_dsc);
            show(S.np_img, 1);
            show(S.np_radio, 0);
            show(S.np_radio_px, 0);
        } else {
            np_icon(H_PODCASTS);
        }
        int c = S.player && player_episode(S.player, NULL, NULL) &&
                !strcmp(player_episode(S.player, NULL, NULL)->key, S.pod_ch_key) ? pod_chapter_at(S.now.pos_ms) : -1;
        v->text[LC_album] = S.now.podcast_waiting ? tr("Connecting\xE2\x80\xA6")   /* (over the chapter's name too) */
                            : c >= 0 ? S.pod_ch[c].title : S.now.podcast_stream ? tr("Streaming") : "";
    } else {
        if (!quiet) {
            show(S.np_radio, 0);
            show(S.np_radio_px, 0);
        }
        v->text[LC_album] = t->album;
    }
    NPV.track[0] = NPV.disc[0] = NPV.year[0] = '\0';
    if (t->track > 0) snprintf(NPV.track, sizeof NPV.track, "%d", t->track);
    if (t->disc > 0) snprintf(NPV.disc, sizeof NPV.disc, "%d", t->disc);
    if (t->year > 0) snprintf(NPV.year, sizeof NPV.year, "%d", t->year);
    v->text[LC_track] = NPV.track;
    v->text[LC_disc] = NPV.disc;
    v->text[LC_year] = NPV.year;

    np_format(v, t);
    if (S.now.podcast && !t->sample_rate) v->text[LC_format] = "";   /* (an episode not started yet: no format) */
    np_more(v, t);

    int pos = (int)(S.now.pos_ms / 1000), len = (int)(S.now.len_ms / 1000);
    if (len > 0 && pos > len) pos = len;           /* (no length known: the time as it goes) */
    int shown = S.scrubbing ? S.scrub_s : pos;     /* scrubbing: the times are the marker's */
    fmt_time(NPV.position, sizeof NPV.position, shown, 0);
    fmt_time(NPV.remaining, sizeof NPV.remaining, len > shown ? len - shown : 0, 1);
    fmt_time(NPV.length, sizeof NPV.length, len, 0);
    v->text[LC_position] = NPV.position;
    v->text[LC_remaining] = NPV.remaining;
    v->text[LC_length] = NPV.length;
    NPV.percent[0] = '\0';                 /* (of the marker's place while seeking, as the times) */
    if (len > 0) {
        int pc = (int)((int64_t)(shown < 0 ? 0 : shown) * 100 / len);
        snprintf(NPV.percent, sizeof NPV.percent, "%d", pc > 100 ? 100 : pc);
    }
    v->text[LC_percent] = NPV.percent;
    v->text[LC_state] = tr(S.now.playing ? "Playing" : S.now.stopped ? "Stopped" : "Paused");
    NP_ON(v, scrubbing, S.scrubbing);
    if (S.scrubbing && len > 0) v->marker = S.scrub_s;
    v->num[LSRC_POSITION] = pos;
    v->max[LSRC_POSITION] = len;
    for (int k = 0; k < 3; k++) {          /* the music's level, as the timer last moved it (level_step) */
        v->num[LSRC_LEVEL + k] = S.level_q[k] >> 8;
        v->max[LSRC_LEVEL + k] = 100;
    }

    if (!quiet) show(S.np_pause, lay_cover(&S.np_view)->pause_on && !S.now.playing && !S.now.stopped);
    /* Nothing changes the samples (Pure mode, or everything off by hand): "Bit-perfect" after the output, in the accent colour */
    if (S.bitperfect) snprintf(NPV.output, sizeof NPV.output, "%s%s%s", tr(S.output), S.output[0] ? " \xC2\xB7 " : "", tr("Bit-perfect"));
    else snprintf(NPV.output, sizeof NPV.output, "%s", tr(S.output));
    v->text[LC_output] = NPV.output;
    NP_ON(v, bitperfect, S.bitperfect);
    int wave = S.has_wave && !S.now.radio && !S.now.podcast_stream;
    v->wave = wave ? S.wave : NULL;
    v->wave_seq = S.wave_seq;
    NP_ON(v, wave, wave);
    NP_ON(v, lossless, !S.now.podcast && np_lossless(t));
    NP_ON(v, hires, !strncmp(t->codec, "DSD", 3) || t->bits > 16 || t->sample_rate > 48000);
    NP_ON(v, favourite, !S.now.podcast && np_favourite(t->id));
    NPV.next[0] = '\0';
    const char *after = "";
    if (S.now.podcast) ;               /* (no queue: Next and Previous skip) */
    else if (S.player && player_queue_len(S.player) > 0 && S.lib) {
        char meta[32];
        int64_t id = player_queue_at(S.player, 0);   /* read once per track, not every second */
        if (id != S.next_id || S.next_gen != S.lib_gen) {
            S.next_id = id;
            S.next_gen = S.lib_gen;
            if (library_row(S.lib, LIB_PLAYLIST_TRACKS, id, S.next_text, sizeof S.next_text, meta, sizeof meta))
                S.next_text[0] = '\0';
            static lib_track_t nt;             /* (its artist and album: ~2 KB, not on the stack) */
            S.next_artist[0] = S.next_album[0] = '\0';
            if (S.next_text[0] && library_track(S.lib, id, &nt) == 0) {
                snprintf(S.next_artist, sizeof S.next_artist, "%s", nt.artist);
                snprintf(S.next_album, sizeof S.next_album, "%s", nt.album);
            }
        }
        after = S.next_text;
    }
    int shuffling = !S.now.podcast && !S.now.radio && S.player && !after[0] && player_queue_pending(S.player);   /* (a big Shuffle all's order: a few seconds) */
    if (shuffling) after = tr("Shuffling\xE2\x80\xA6");
    if (S.now.podcast) ;
    else if (S.now.stop_after) snprintf(NPV.next, sizeof NPV.next, "%s", tr("Stops after this track"));
    else if (shuffling) snprintf(NPV.next, sizeof NPV.next, "%s", after);
    else if (after[0]) snprintf(NPV.next, sizeof NPV.next, "%s %s", tr("Next:"), after);
    v->text[LC_next] = NPV.next;
    v->text[LC_next_title] = after;
    v->text[LC_next_artist] = after == S.next_text ? S.next_artist : "";   /* (not "Shuffling…") */
    v->text[LC_next_album] = after == S.next_text ? S.next_album : "";
    NP_ON(v, next, after[0]);
    NP_ON(v, cover, np_cover_state(quiet));
    np_tags(v);
    v->text[LC_lyric] = lyric_line(0);             /* (a line of the lyrics: "" unless a layout names them) */
    v->text[LC_lyric_next] = lyric_line(1);
    NP_ON(v, lyric, v->text[LC_lyric][0]);
    if (!quiet) np_art_colours();
}

/* The line of the lyrics sung changed: what shows it, said again */
void np_lyric_moved(void)
{
    if (S.now_playing_view) render_np();
    hdr_update();
    foot_refresh();
}

void render_np(void)
{
    lay_values_t v;
    np_fill(&v, 0);
    int had = S.np_view.n_anim_on;
    lay_update(&S.np_view, &v);
    if (!had != !S.np_view.n_anim_on) anim_arm();   /* (a strip shown or hidden by its state: the timer for it, or none) */
    meter_step(lv_tick_get());                 /* (its meters at once: not a tick of the timer later) */
}

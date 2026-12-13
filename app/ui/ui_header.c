/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The header and the footer: their parts made from their layouts, what they are told, and the status icons. */
#include "ui/ui_internal.h"

/* The status icons' places in a row of them: each shows the theme's icon or the built-in symbol */
void status_slots(lv_obj_t *row, lv_obj_t **img, lv_obj_t **sym)
{
    style_label(row, &lv_font_montserrat_14, T()->mode);
    for (int i = 0; i < HDR_SLOTS; i++) {
        img[i] = lv_image_create(row);
        sym[i] = label(row);
        lv_obj_set_width(sym[i], LV_SIZE_CONTENT);
        style_label(sym[i], &lv_font_montserrat_14, T()->mode);
        show(img[i], 0);
        show(sym[i], 0);
    }
}

/* The header's parts, made from its layout: the theme's own, if its folder
 * has one that can be used; else Fathom's. The status icons' places are made
 * here, in the layout's row for them (unseen, if it has none). */
layout_t g_hdr_layout;
/* The header's layout names Now Playing's calls or states ({title}, when = active): it is told
 * what plays, as the footer is; one that doesn't is told only every screen's (cheaper) */
static int g_hdr_np;

void hdr_update(void)
{
    if (S.hdr_off) return;                 /* (hidden: brought up to date when it shows again, hdr_place) */
    lay_values_t v;
    if (g_hdr_np) {
        np_fill(&v, 1);                    /* (every render: the song, playing or paused, its time each second) */
    } else {
        memset(&v, 0, sizeof v);
        v.marker = -1;
        lay_common(&v);
    }
    v.text[LC_screen] = S.hdr_title;
    /* ...and alone, without the back mark ("‹ ") */
    v.text[LC_place] = !strncmp(S.hdr_title, "\xe2\x80\xb9 ", 4) ? S.hdr_title + 4 : S.hdr_title;
    v.icons_w = S.hdr_icons_w;
    int had = S.hdr_view.n_anim_on;
    lay_update(&S.hdr_view, &v);
    if (!had != !S.hdr_view.n_anim_on) anim_arm();   /* (a strip shown or hidden by its state: the timer for it, or none) */
}

/* The header's title */
void hdr_title(const char *s)
{
    if (!strcmp(S.hdr_title, s)) return;
    snprintf(S.hdr_title, sizeof S.hdr_title, "%s", s);
    hdr_update();
}

/* A level's title as the header says it: "‹ Title" below Home */
void level_head(const level_t *l, char *head, size_t n)
{
    const char *title = l->title_ui ? tr(l->title) : l->title;
    if (S.depth > 1) snprintf(head, n, "\xe2\x80\xb9 %s", title);
    else snprintf(head, n, "%s", title);
}

void hdr_build(void)
{
    screen_layout(LAYOUT_HEADER, &g_hdr_layout, "the header's");
    S.wave_use_stale = 1;
    g_hdr_np = layout_names_np(&g_hdr_layout);
    if (S.h_pulse) {                        /* (the icon that pulses is about to go: its pulse goes on, on the new one) */
        S.h_pulse = NULL;
        S.h_pulse_moved = 1;
    }
    lay_build(&S.hdr_view, S.header, &g_hdr_layout);
    S.h_left = lay_text(&S.hdr_view, "{screen}");
    S.h_mode = S.hdr_view.icons;
    if (!S.h_mode) {
        S.h_mode = box(S.header, 0, 0, LAYOUT_ICONS_W, 20);
        show(S.h_mode, 0);
    }
    status_slots(S.h_mode, S.h_slot_img, S.h_slot_sym);
    hdr_update();
}

/* Now Playing on the whole screen (its layout's header = hide): the header is
 * hidden and none of it is kept up to date meanwhile (its status icons go in
 * Now Playing's own row, if it has one). On another screen it is there again,
 * as it is now. While Now Playing slides up over a list, that list's header
 * stays under it. A theme with no header (header.layout's show = no) has it
 * hidden on every screen: each has the whole screen. */
int np_whole(void) { return g_np_layout.no_header || S.hdr_none; }
int np_top(void) { return np_whole() ? 0 : AREA_Y; }
int np_h(void) { return np_whole() ? UI_H : AREA_H; }
void hdr_place(void)
{
    int off = S.hdr_none || (S.now_playing_view && g_np_layout.no_header);
    show(S.header, !S.hdr_none && (!off || S.tr == TR_NP_IN));
    if (off == S.hdr_off) return;
    S.hdr_off = off;
    if (off) lay_marquee(&S.hdr_view, 0);
    render_header_status();                /* (the icons in the row that shows now; the header's texts as they are now) */
    anim_arm();
}

/* The footer: a theme's footer.layout at the foot of every list (Home's too),
 * what plays as Now Playing's calls say it, in the room the lists' rows leave
 * there ([list] bottom: above the header, when that is at the screen's foot).
 * Not on Now Playing, the cover flow or Find cover. */
layout_t g_foot_layout;
void foot_build(void)
{
    S.foot_on = screen_layout(LAYOUT_FOOTER, &g_foot_layout, "the footer's");   /* (Fathom's: an empty one, none) */
    S.wave_use_stale = 1;
    int h = g_foot_layout.footer_h;
    lv_obj_set_pos(S.foot, 0, AREA_Y + AREA_H - h);
    lv_obj_set_size(S.foot, UI_W, h);
    lay_build(&S.foot_view, S.foot, &g_foot_layout);
    show(S.foot, 0);                       /* (shown by render, under a list) */
}

void foot_update(void)
{
    lay_values_t v;
    np_fill(&v, 1);
    /* the screen's name, as the header says it (a theme with no header may show it here) */
    v.text[LC_screen] = S.hdr_title;
    v.text[LC_place] = !strncmp(S.hdr_title, "\xe2\x80\xb9 ", 4) ? S.hdr_title + 4 : S.hdr_title;
    lay_update(&S.foot_view, &v);
}

/* The footer said again, if it shows (a {volume} in it: the volume turned) */
void foot_refresh(void)
{
    if (S.foot_on && S.foot && !S.now_playing_view && !lv_obj_has_flag(S.foot, LV_OBJ_FLAG_HIDDEN)) foot_update();
}

#include "bt_rune.h"
#include "wifi_icon.h"
/* The header's Bluetooth icon: the plain rune (tools/icons/bt_rune.py), tinted
 * like the symbols; Montserrat's own is the rune cut out of a filled box. */
static const lv_image_dsc_t BT_RUNE_DSC = {
    .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = BT_RUNE_W, .h = BT_RUNE_H,
               .stride = BT_RUNE_W},
    .data_size = sizeof BT_RUNE,
    .data = BT_RUNE,
};
/* ...and Wi-Fi's: a dot and three arcs (tools/icons/wifi_icon.py) */
static const lv_image_dsc_t WIFI_ICON_DSC = {
    .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = WIFI_ICON_W, .h = WIFI_ICON_H,
               .stride = WIFI_ICON_W},
    .data_size = sizeof WIFI_ICON,
    .data = WIFI_ICON,
};

/* While charging (below 100 %, with the screen lit), the charging icon pulses. */
static void anim_opa(void *o, int32_t v) { lv_obj_set_style_opa(o, (lv_opa_t)v, 0); }

/* (the pulse is the animation of a brightness, put on whichever icon is the
 * charging one now: the icons are made again when a theme is applied, and the
 * pulse goes on where it was) */
static char g_pulse;
static void anim_pulse(void *var, int32_t v)
{
    (void)var;
    /* in steps of 16 (about 11 a second): each step is a whole frame sent to the panel, and
     * LVGL's animation runs at its refresh, near 60 a second, for as long as it charges */
    v = LV_OPA_30 + (v - LV_OPA_30) / 16 * 16;
    if (v == S.h_pulse_opa && S.h_pulse && lv_obj_get_style_opa(S.h_pulse, 0) == (lv_opa_t)v) return;
    S.h_pulse_opa = v;
    if (S.h_pulse) anim_opa(S.h_pulse, v);
}

static void charge_pulse(lv_obj_t *o)
{
    int moved = S.h_pulse_moved;
    S.h_pulse_moved = 0;
    if (o == S.h_pulse && !moved) return;
    if (S.h_pulse) lv_obj_set_style_opa(S.h_pulse, LV_OPA_COVER, 0);
    S.h_pulse = o;
    if (!o) { lv_anim_delete(&g_pulse, anim_pulse); return; }
    if (moved && lv_anim_get(&g_pulse, anim_pulse)) { anim_pulse(NULL, S.h_pulse_opa); return; }
    lv_anim_delete(&g_pulse, anim_pulse);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &g_pulse);
    lv_anim_set_exec_cb(&a, anim_pulse);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_30);
    lv_anim_set_duration(&a, 1100);
    lv_anim_set_playback_duration(&a, 1100);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

/* Right side of the header: [play/pause/stop] [shuffle] [repeat] [Bluetooth] [charging]
 * battery %. The Bluetooth icon is dimmed while Bluetooth is on with no
 * headphones connected. */
#define HDR_DIM_OPA LV_OPA_60   /* a dimmed icon: this much of the muted colour */
typedef struct { int icon; const char *sym; const lv_image_dsc_t *own; int dim; } hdr_want_t;
typedef struct {
    hdr_want_t want[HDR_SLOTS];
    int n, pct, charging, asleep, theme_gen, off;
    uint32_t ink_play, ink_other;
} hdr_state_t;

void render_header_status(void)
{
    hdr_want_t want[HDR_SLOTS];
    memset(want, 0, sizeof want);
    int n = 0;
    /* always one of: playing, paused, stopped (nothing loaded or the queue ended); then
     * those that are on. Each unless the row's layout leaves it out ("hide = play, wifi") */
    const layout_t *rl = S.hdr_off ? &g_np_layout : &g_hdr_layout;
    const layout_elem_t *ie = NULL;
    for (int i = 0; i < rl->n; i++)
        if (rl->el[i].kind == LK_ICONS) ie = &rl->el[i];
    unsigned hide = ie ? ie->hide : 0;
    /* their colours: the row's own (color, play_color, and a state of color), else the
     * theme's text and mode */
    uint32_t ink_play = T()->mode, ink_other = T()->text;
    if (ie) {
        layout_color_t c = ie->color;
        if (ie->n_state) c = layout_color_in(ie, LP_COLOR, states_now(), c);
        if (c.set) ink_other = layout_rgb(c, T());
        if (ie->marker_color.set) ink_play = layout_rgb(ie->marker_color, T());
    }
#define SHOWS(icon) (!(hide & (1u << LAYOUT_ICON_##icon)))
    int no_play = !SHOWS(PLAY);
    if (no_play) {}
    else if (S.now.playing) { want[n].icon = THEME_ICON_PLAY; want[n++].sym = LV_SYMBOL_PLAY; }
    else if (S.now.active && !S.now.stopped) { want[n].icon = THEME_ICON_PAUSE; want[n++].sym = LV_SYMBOL_PAUSE; }
    else { want[n].icon = THEME_ICON_STOP; want[n++].sym = LV_SYMBOL_STOP; }
    if (S.now.shuffle && SHOWS(SHUFFLE)) { want[n].icon = THEME_ICON_SHUFFLE; want[n++].sym = LV_SYMBOL_SHUFFLE; }
    if (!SHOWS(REPEAT)) {}
    else if (S.now.repeat == REPEAT_ALL) { want[n].icon = THEME_ICON_REPEAT; want[n++].sym = LV_SYMBOL_LOOP; }
    else if (S.now.repeat == REPEAT_ONE) { want[n].icon = THEME_ICON_REPEAT_ONE; want[n++].sym = LV_SYMBOL_LOOP "1"; }
    if (S.bt_link && SHOWS(BLUETOOTH)) {
        want[n].icon = THEME_ICON_BLUETOOTH;
        want[n].dim = S.bt_link == UI_BT_LINK_CONNECTING;
        want[n].own = &BT_RUNE_DSC;
        want[n++].sym = LV_SYMBOL_BLUETOOTH;
    }
    if (S.wifi_link && SHOWS(WIFI)) {
        want[n].icon = THEME_ICON_WIFI;
        want[n].dim = S.wifi_link == 1;
        want[n].own = &WIFI_ICON_DSC;
        want[n++].sym = LV_SYMBOL_WIFI;
    }
    if (S.charging && SHOWS(CHARGING)) { want[n].icon = THEME_ICON_CHARGE; want[n++].sym = LV_SYMBOL_CHARGE; }
#undef SHOWS

    /* As it was: nothing to do (every render comes here, once a second at
     * least; laying the header out again redraws it). A theme counts as a change. */
    static hdr_state_t last;
    static int drawn;
    hdr_state_t now;
    memset(&now, 0, sizeof now);
    memcpy(now.want, want, sizeof want);
    now.n = n;
    now.pct = S.battery_pct;
    now.charging = S.charging;
    now.asleep = S.asleep;
    now.theme_gen = S.theme_gen;
    now.off = S.hdr_off;
    now.ink_play = ink_play;
    now.ink_other = ink_other;
    if (drawn && !memcmp(&now, &last, sizeof now)) {
        hdr_update();                          /* (its texts all the same: the time of day, if it shows it) */
        return;
    }
    last = now;
    drawn = 1;

    /* the header's row, or Now Playing's own while it has the whole screen (none: nothing to draw) */
    lv_obj_t *row = S.hdr_off ? S.np_view.icons : S.h_mode;
    lv_obj_t **slot_img = S.hdr_off ? S.np_slot_img : S.h_slot_img, **slot_sym = S.hdr_off ? S.np_slot_sym : S.h_slot_sym;
    if (!row) {
        charge_pulse(NULL);
        S.hdr_icons_w = 0;
        return;
    }
    for (int i = 0; i < HDR_SLOTS; i++) {
        const lv_image_dsc_t *img = i < n && S.hooks.icon ? S.hooks.icon(T(), want[i].icon) : NULL;
        int tint = 0;                          /* our own A8 icon, in the symbols' colour */
        if (!img && i < n && want[i].own) { img = want[i].own; tint = 1; }
        if (img) lv_image_set_src(slot_img[i], img);
        show(slot_img[i], i < n && img);
        int dim = i < n && want[i].dim;
        lv_obj_set_style_image_recolor_opa(slot_img[i], tint ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        /* the accent for the first, what's playing; the others (shuffle,
         * repeat, Bluetooth, Wi-Fi, charging) in the text's colour: all in
         * the accent, none stood out */
        uint32_t ink = dim ? T()->text_muted : i == 0 && !no_play ? ink_play : ink_other;   /* (hide = play: no first) */
        lv_obj_set_style_image_recolor(slot_img[i], C(ink), 0);
        /* dimmed (Bluetooth or Wi-Fi on, with nothing connected): the muted
         * colour, and fainter still, so it's plainly not the connected one */
        lv_obj_set_style_image_opa(slot_img[i], !dim ? LV_OPA_COVER : tint ? HDR_DIM_OPA : LV_OPA_30, 0);
        lv_obj_set_style_text_color(slot_sym[i], C(ink), 0);
        lv_obj_set_style_text_opa(slot_sym[i], dim ? HDR_DIM_OPA : LV_OPA_COVER, 0);
        if (i < n && !img) lv_label_set_text(slot_sym[i], want[i].sym);
        show(slot_sym[i], i < n && !img);
    }
    lv_obj_t *pulse = NULL;                /* the charging icon is the last one */
    if (S.charging && S.battery_pct >= 0 && S.battery_pct < 100 && !S.asleep && n > 0)
        pulse = lv_obj_has_flag(slot_img[n - 1], LV_OBJ_FLAG_HIDDEN) ? slot_sym[n - 1] : slot_img[n - 1];
    charge_pulse(pulse);
    /* How wide the icons that are on are together: the layout places its texts by
     * it (the battery beside them, the title ending before them: a long one
     * scrolls until its end is clear of them) */
    int iw = n > 1 ? (n - 1) * lv_obj_get_style_pad_column(row, 0) : 0;
    for (int i = 0; i < n; i++) {
        const lv_image_dsc_t *img = S.hooks.icon ? S.hooks.icon(T(), want[i].icon) : NULL;
        if (!img) img = want[i].own;
        iw += img ? (int)img->header.w : text_w(want[i].sym, &lv_font_montserrat_14);
    }
    int moved = iw != S.hdr_icons_w;
    S.hdr_icons_w = iw;
    hdr_update();
    if (S.hdr_off && moved && S.now_playing_view && !S.asleep) render_np();   /* (its texts placed by the icons: by these now) */
}

void ui_set_bt_link(int state)
{
    if (state == S.bt_link) return;
    S.bt_link = state;
    if (S.header) render_header_status();
}

void ui_set_battery(int percent, int charging)
{
    if (percent == S.battery_pct && !!charging == S.charging) return;
    S.battery_pct = percent > 100 ? 100 : percent;
    S.charging = !!charging;
    if (S.header) render_header_status();
}

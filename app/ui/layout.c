/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "ui/layout.h"
#include "ui/layout_internal.h"
#include "core/utf8.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui/layout_builtin.inc"

const char *const LAYOUT_FILES[LAYOUT_N] = {"nowplaying.layout", "header.layout", "footer.layout", "list.layout", "home.layout",
                                            "albums.layout", "songs.layout", "settings.layout", "artists.layout", "stations.layout"};

const char *const LAYOUT_CALLS[LC_N] = {
#define LAYOUT_CALL(name, where, what) #name,
#include "ui/layout_names.def"
#undef LAYOUT_CALL
};
/* (their lengths: layout_expand looks each text's calls up at every redraw) */
static const uint8_t CALL_LEN[LC_N] = {
#define LAYOUT_CALL(name, where, what) sizeof #name - 1,
#include "ui/layout_names.def"
#undef LAYOUT_CALL
};
const char *const LAYOUT_FLAGS[LF_N] = {
#define LAYOUT_FLAG(name, where, what) #name,
#include "ui/layout_names.def"
#undef LAYOUT_FLAG
};
const char *const LAYOUT_ICON_IMAGES[LII_N] = {
#define LAYOUT_ICON_IMAGE(name, what) #name,
#include "ui/layout_names.def"
#undef LAYOUT_ICON_IMAGE
};
/* Which screens each is for (WHERE_*: layout_internal.h) */
const uint16_t LAYOUT_CALL_WHERE[LC_N] = {
#define LAYOUT_CALL(name, where, what) WHERE_##where,
#include "ui/layout_names.def"
#undef LAYOUT_CALL
};
const uint16_t LAYOUT_FLAG_WHERE[LF_N] = {
#define LAYOUT_FLAG(name, where, what) WHERE_##where,
#include "ui/layout_names.def"
#undef LAYOUT_FLAG
};

int layout_call_at(const char *s, const char **end)
{
    *end = strchr(s, '}');
    if (!*end) return -1;
    size_t len = (size_t)(*end - s - 1);
    for (int c = 0; c < LC_N; c++)
        if (len == CALL_LEN[c] && !memcmp(s + 1, LAYOUT_CALLS[c], len)) return c;
    return -1;
}

const char *const LAYOUT_KINDS[LK_N] = {"box", "text", "image", "cover", "progress", "icons", "meter", "dial", "backdrop"};
/* ...and the screens each kind is for: the cover is Now Playing's, the status icons the header's (and a
 * Now Playing's that hides the header: finish) */
const uint16_t LAYOUT_KIND_WHERE[LK_N] = {WHERE_ANY, WHERE_NP | WHERE_HDR, WHERE_ANY, WHERE_NPONLY, WHERE_NP | WHERE_HDR,
                                          WHERE_NPONLY | WHERE_HDR, WHERE_NPONLY, WHERE_NP | WHERE_HDR, WHERE_NPONLY};
const char *const LAYOUT_COLORS[LCOL_N] = {"bg", "surface", "text", "text_muted", "select_bg", "select_fg", "signal", "info",
                                           "mode", "battery", "warning", "danger", "artist", "album", "chip_bg", "chip_fg",
                                           "art", "art_dim", "art_text"};
const char *const LAYOUT_FONTS[LFONT_N] = {"meta", "body", "sub", "title", "head", "value"};
const char *const LAYOUT_SOURCES[LSRC_N] = {"position", "battery", "volume", "level", "level_left", "level_right"};
const char *const LAYOUT_ICONS[LAYOUT_ICON_N] = {"play", "shuffle", "repeat", "bluetooth", "wifi", "charging"};

/* (the header the screens are laid out for: the theme's in use, or the one being checked) */
static layout_header_t g_header = {LAYOUT_HEADER_H, 0, 0};

void layout_use_header(layout_header_t h) { g_header = h; }
layout_header_t layout_header(void) { return g_header; }
int layout_area_y(void) { return g_header.off || g_header.bottom ? 0 : g_header.h; }
int layout_area_h(void) { return LAYOUT_SCREEN_H - (g_header.off ? 0 : g_header.h); }

static void layout_area(layout_screen_t screen, int *w, int *h)
{
    *w = LAYOUT_SCREEN_W;
    *h = screen == LAYOUT_HEADER ? g_header.h : screen == LAYOUT_FOOTER ? LAYOUT_FOOTER_H : layout_area_h();
}

void layout_cell(const layout_t *l, int *w, int *h)
{
    layout_area(l->screen, w, h);
    if (l->screen == LAYOUT_NOWPLAYING && l->no_header) *h = LAYOUT_SCREEN_H;
    if (l->screen == LAYOUT_HEADER) *h = l->header.h;   /* (its own: it is read before the header is said) */
    if (l->screen == LAYOUT_FOOTER) *h = l->footer_h;
    if (l->list.tiles) layout_tile(l, w, h);    /* (Home's tiles, the albums' grid) */
    else if (layout_is_list(l->screen) && l->list.rows) *h = (*h - l->list.top - l->list.bottom) / l->list.rows;
}

void layout_tile(const layout_t *l, int *w, int *h)
{
    int cols = l->list.tiles ? l->list.tiles : 1, rows = l->list.rows ? l->list.rows : 1;
    *w = (LAYOUT_SCREEN_W - l->list.margin_l - l->list.margin_r - (cols - 1) * l->list.gap) / cols;
    *h = (layout_area_h() - l->list.top - l->list.bottom) / rows - l->list.gap;
}

int layout_tile_icon_room(const layout_t *l)
{
    int w, h;
    layout_tile(l, &w, &h);
    int s = LAYOUT_TILE_ICON_MAX;
    if (l->list.tile_icon && l->list.tile_icon < s) s = l->list.tile_icon;
    if (w - 2 * LAYOUT_TILE_PAD < s) s = w - 2 * LAYOUT_TILE_PAD;
    if (h - l->list.tile_top - 2 * LAYOUT_TILE_PAD - LAYOUT_TILE_SPACE < s) s = h - l->list.tile_top - 2 * LAYOUT_TILE_PAD - LAYOUT_TILE_SPACE;
    return s;
}

int layout_grid_cover(const layout_t *l, int name_h)
{
    int w, h;
    layout_tile(l, &w, &h);
    int s = w - 2 * LAYOUT_TILE_PAD, room = h - l->list.tile_top - 2 * LAYOUT_TILE_PAD - (name_h ? LAYOUT_TILE_SPACE + name_h : 0);
    if (room < s) s = room;
    if (s > LAYOUT_GRID_COVER_MAX) s = LAYOUT_GRID_COVER_MAX;
    return s < LAYOUT_TILE_ICON_MIN ? 0 : s;
}

int layout_cover_px(int cover, int row_h)
{
    int n = cover ? cover : LAYOUT_COVER;
    if (row_h >= n) return n;
    return row_h - 2 >= LAYOUT_COVER_MIN ? row_h - 2 : 0;   /* (a pixel above and below) */
}

const char *layout_builtin(layout_screen_t screen)
{
    /* (Now Playing under a header taller than Fathom's: drawn closer, to fit in down to 200 px) */
    if (screen == LAYOUT_NOWPLAYING && layout_area_h() < LAYOUT_SCREEN_H - LAYOUT_HEADER_H) return LAYOUT_BUILTIN_NOWPLAYING_SHORT;
    return screen == LAYOUT_NOWPLAYING ? LAYOUT_BUILTIN_NOWPLAYING : screen == LAYOUT_HEADER ? LAYOUT_BUILTIN_HEADER
         : screen == LAYOUT_FOOTER ? "[layout]\nformat = 1\n"   /* (Fathom has none: an empty one) */
         : LAYOUT_BUILTIN_LIST;                    /* (Home's own is the lists') */
}

static struct { int have; uint32_t art, dim, text; } g_art;

/* art_dim and art_text from art: the same at 30 % (a ground for light text), and white or near-black */
static uint32_t art_dim(uint32_t rgb)
{
    unsigned r = rgb >> 16 & 255, g = rgb >> 8 & 255, b = rgb & 255;
    return (r * 30 / 100) << 16 | (g * 30 / 100) << 8 | (b * 30 / 100);
}

static uint32_t art_text(uint32_t rgb)
{
    return theme_contrast(0xFFFFFF, rgb) >= theme_contrast(0x111111, rgb) ? 0xFFFFFF : 0x111111;
}

/* A cover's colour as art shows it. One that neither white nor near-black reads on at 7:1 (reds,
 * greens, blues and violets of middle lightness: 4.3:1 at worst) is moved until one does, so that
 * art_text on art is always a text that can be read: darkened for white, or, when that is much the
 * shorter way (half the steps or fewer), lightened for near-black. */
static int art_reads(uint32_t rgb)
{
    return theme_contrast(0xFFFFFF, rgb) >= 7.0 || theme_contrast(0x111111, rgb) >= 7.0;
}

static uint32_t art_ground(uint32_t rgb)
{
    uint32_t dark = rgb, light = rgb;
    int nd = 0, nl = 0;
    for (; nd < 48 && !art_reads(dark); nd++) {
        unsigned r = dark >> 16 & 255, g = dark >> 8 & 255, b = dark & 255;
        dark = (r * 31 / 32) << 16 | (g * 31 / 32) << 8 | (b * 31 / 32);
    }
    for (; nl < 48 && !art_reads(light); nl++) {
        unsigned r = light >> 16 & 255, g = light >> 8 & 255, b = light & 255;
        light = (r + (255 - r + 31) / 32) << 16 | (g + (255 - g + 31) / 32) << 8 | (b + (255 - b + 31) / 32);
    }
    return nl * 2 <= nd ? light : dark;
}

int layout_set_art(int have, uint32_t rgb)
{
    uint32_t art = 0, dim = 0, text = 0;
    if (have) {
        art = art_ground(rgb);
        dim = art_dim(rgb);                          /* (of the cover's colour itself, as it has been) */
        text = art_text(art);
    }
    if (have == g_art.have && (!have || (art == g_art.art && dim == g_art.dim))) return 0;
    g_art.have = have;
    g_art.art = art;
    g_art.dim = dim;
    g_art.text = text;
    return 1;
}

uint32_t layout_art_colour(const uint16_t *px, int n, int step)
{
    /* each pixel weighted by its chroma squared: a cover's vivid parts, not
     * the mud its average is; a grey cover, its plain average */
    unsigned long long wr = 0, wg = 0, wb = 0, wt = 0, ar = 0, ag = 0, ab = 0, k = 0;
    if (step < 1) step = 1;
    for (int y = 0; y < n; y += step)
        for (int x = 0; x < n; x += step) {
            uint16_t p = px[y * n + x];
            unsigned r = (p >> 11) * 255 / 31, g = ((p >> 5) & 63) * 255 / 63, b = (p & 31) * 255 / 31;
            unsigned mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
            unsigned long long w = (unsigned long long)(mx - mn) * (mx - mn) * (mx > 40);
            wr += w * r; wg += w * g; wb += w * b; wt += w;
            ar += r; ag += g; ab += b; k++;
        }
    if (!k) return 0x808080;
    unsigned r, g, b;
    if (wt > k * 400) { r = (unsigned)(wr / wt); g = (unsigned)(wg / wt); b = (unsigned)(wb / wt); }
    else { r = (unsigned)(ar / k); g = (unsigned)(ag / k); b = (unsigned)(ab / k); }
    unsigned mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    if (mx < 170) {                                   /* lit: its brightest part at 170 at least */
        unsigned f = mx ? 170 * 256 / mx : 0;
        r = mx ? r * f / 256 : 170; g = mx ? g * f / 256 : 170; b = mx ? b * f / 256 : 170;
    }
    return (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
}

uint32_t layout_rgb(layout_color_t c, const theme_t *t)
{
    switch (c.role) {
    /* (no cover: as if the theme's accent were the cover's colour) */
    case LCOL_ART: return g_art.have ? g_art.art : t->signal;
    case LCOL_ART_DIM: return g_art.have ? g_art.dim : art_dim(t->signal);
    case LCOL_ART_TEXT: return g_art.have ? g_art.text : art_text(t->signal);
    case LCOL_BG: return t->bg;
    case LCOL_SURFACE: return t->surface;
    case LCOL_TEXT: return t->text;
    case LCOL_TEXT_MUTED: return t->text_muted;
    case LCOL_SELECT_BG: return t->select_bg;
    case LCOL_SELECT_FG: return t->select_fg;
    case LCOL_SIGNAL: return t->signal;
    case LCOL_INFO: return t->info;
    case LCOL_MODE: return t->mode;
    case LCOL_BATTERY: return t->battery;
    case LCOL_WARNING: return t->warning;
    case LCOL_DANGER: return t->danger;
    case LCOL_ARTIST: return t->artist;
    case LCOL_ALBUM: return t->album;
    case LCOL_CHIP_BG: return t->chip_bg;
    case LCOL_CHIP_FG: return t->chip_fg;
    default: return c.rgb & 0xFFFFFF;
    }
}

const char *layout_words(const char *const *opts, int n)
{
    static char b[800];
    b[0] = '\0';
    for (int i = 0; i < n; i++) snprintf(b + strlen(b), sizeof b - strlen(b), "%s%s", i ? ", " : "", opts[i]);
    return b;
}

int layout_wave_bars(int bars, int gap, int w)
{
    if (bars) return bars;
    int n = (w + gap) / (2 + gap);
    return n > LAYOUT_WAVE_BARS_MAX ? LAYOUT_WAVE_BARS_MAX : n < 1 ? 1 : n;
}

int layout_pane_size(const layout_t *l, int name_h)
{
    int in = LAYOUT_PANE_INSET + l->pane.border;
    int w = l->pane.w - 2 * in, h = l->pane.h - 2 * in - name_h, s = w < h ? w : h;
    if (s > LAYOUT_PANE_SIZE_MAX) s = LAYOUT_PANE_SIZE_MAX;
    return l->pane.size && l->pane.size < s ? l->pane.size : s;
}

void layout_release(layout_t *l)
{
    free(l->el);
    l->el = NULL;
    l->n = 0;
}

/* ---------- what a layout asks for ---------- */

int layout_pictures(const layout_t *l, const char **out, int max)
{
    int n = 0;
#define ADD(at) do { if (at) { if (n < max) out[n] = l->pool + (at); n++; } } while (0)
    ADD(l->image);
    ADD(l->list.sel_image);
    ADD(l->list.mark_image);
    ADD(l->list.mark_paused);
    for (int i = 0; i < LII_N; i++) ADD(l->icon_image[i]);
    for (int i = 0; i < l->n; i++) {
        ADD(l->el[i].file);
        ADD(l->el[i].bar_image);
        ADD(l->el[i].bar_bg);
        for (int s = 0; s < l->el[i].n_state; s++)
            if (l->el[i].state[s].prop == LP_FILE) ADD(l->el[i].state[s].v);
    }
#undef ADD
    return n;
}

/* A layout's texts that may have a size of their own (font = a number), one at a time: i from -4, which
 * is [pane]'s name (when it has one), then the selected row's name (sel_px: its size, as the caller
 * counts it), a list's name, its value, and from 0 its elements. The size in px (0: none of its own),
 * and in *face the face it is in ([pane]'s name: the list's face). */
static int own_px(const layout_t *l, int i, int sel_px, int *face)
{
    *face = i == -3 ? (l->list.sel_bold ? LFACE_BOLD : l->list.face) : i < 0 ? l->list.face : l->el[i].face;
    return i == -4 ? (l->pane.on && l->pane.name && l->pane.font == LFONT_PX ? l->pane.font_px : 0)
         : i == -3 ? sel_px
         : i == -2 ? (l->list.font == LFONT_PX ? l->list.font_px : 0)
         : i == -1 ? (l->list.value_font == LFONT_PX ? l->list.value_font_px : 0)
         : LAYOUT_HAS_FONT(&l->el[i]) && l->el[i].font == LFONT_PX ? l->el[i].font_px : 0;
}

/* v among out's n, once: how many there are with it (counted on past max, which is all that is written) */
static int add_once(int *out, int n, int max, int v)
{
    for (int k = 0; k < n && k < max; k++) if (out[k] == v) return n;
    if (n < max) out[n] = v;
    return n + 1;
}

int layout_font_sizes(const layout_t *l, int *out, int max)
{
    int n = 0, face;
    /* (its elements' texts, and a list's name, value and selected name: [selection] size takes a font of
     * its own too) */
    /* (and [pane]'s name, when it has one) */
    for (int i = -4; i < l->n; i++) {
        int px = own_px(l, i, l->list.sel_size, &face);
        if (px) n = add_once(out, n, max, px);
    }
    return n;
}

/* A face as the player makes its fonts (assets.c, px_font_file): extra in the theme's [font] extra, bold in
 * its heavier cut; either in its main font when it has none (the same font, made once) */
static int face_made(const theme_t *t, int face)
{
    if (!t) return face;
    if (face == LFACE_EXTRA && !t->font_file_extra[0]) return LFACE_MAIN;
    if (face == LFACE_BOLD && !theme_has_bold(t)) return LFACE_MAIN;
    return face;
}

int layout_font_keys(const layout_t *l, const theme_t *t, int *out, int max)
{
    int n = 0, face;
    /* (its elements' texts; a list's name, value, and selected name: [selection] size, or bold, takes a font of
     * its own; bold at a role's size is the role's, not one of these) */
    int sel_px = l->list.sel_size ? l->list.sel_size : l->list.sel_bold && l->list.font == LFONT_PX ? l->list.font_px : 0;
    for (int i = -4; i < l->n; i++) {
        int px = own_px(l, i, sel_px, &face);
        if (px) n = add_once(out, n, max, LAYOUT_FONT_KEY(face_made(t, face), px));
    }
    return n;
}

/* ---------- a layout at work ---------- */

void layout_upper(char *s)
{
    for (unsigned char *c = (unsigned char *)s; *c; c++) {
        if (*c >= 'a' && *c <= 'z') { *c -= 32; continue; }
        if ((c[0] & 0xE0) != 0xC0 || (c[1] & 0xC0) != 0x80) continue;
        unsigned u = (unsigned)(c[0] & 0x1F) << 6 | (c[1] & 0x3F), up = u;
        if ((u >= 0xE0 && u <= 0xFE && u != 0xF7) || (u >= 0x3B1 && u <= 0x3CB && u != 0x3C2) || (u >= 0x430 && u <= 0x44F)) up = u - 0x20;
        else if (u == 0x3C2) up = 0x3A3;                          /* final sigma */
        else if (u >= 0x450 && u <= 0x45F) up = u - 0x50;
        else if (((u >= 0x100 && u <= 0x137) || (u >= 0x14A && u <= 0x177)) && (u & 1)) up = u - 1;
        else if (((u >= 0x139 && u <= 0x148) || (u >= 0x179 && u <= 0x17E)) && !(u & 1)) up = u - 1;
        if (up != u && up >= 0x80 && up < 0x800) {               /* (two bytes still: in place) */
            c[0] = (unsigned char)(0xC0 | up >> 6);
            c[1] = (unsigned char)(0x80 | (up & 0x3F));
        }
        c++;
    }
}

int layout_follow_frame(int frames, int at, int max)
{
    if (frames < 1 || max <= 0 || at <= 0) return 0;
    if (at >= max) return frames - 1;
    return (int)((long long)at * frames / max);
}

size_t layout_expand(const char *tmpl, const char *const *values, char *out, size_t cap)
{
    size_t n = 0;
    int cut = 0;                                   /* more to say than fits */
    if (!cap) return 0;
#define PUT(ch) do { if (n + 1 < cap) out[n++] = (ch); else cut = 1; } while (0)
    for (const char *s = tmpl; *s && !cut; s++) {
        if (*s != '{') { PUT(*s); continue; }
        if (s[1] == '{') { PUT('{'); s++; continue; }
        const char *end;
        int c = layout_call_at(s, &end);
        if (!end) break;
        if (c >= 0)
            for (const char *v = values[c] ? values[c] : ""; *v && !cut; v++) PUT(*v);
        s = end;
    }
#undef PUT
    /* (cut inside a character of several bytes: that character goes; one whole at
     * the end stays: it went too, "Café" cut after its é said "Caf") */
    if (cut) n = utf8_whole(out, n);
    out[n] = '\0';
    return n;
}

/* A text that names a call `is` says yes to ("{title}"; not "{{title}}": the word itself, in braces) */
static int text_names(const char *s, int (*is)(int call))
{
    for (; *s; s++) {
        if (*s != '{') continue;
        if (s[1] == '{') { s++; continue; }
        const char *end;
        int c = layout_call_at(s, &end);
        if (!end) return 0;
        if (c >= 0 && is(c)) return 1;
        s = end;
    }
    return 0;
}

/* A layout that names such a call, in a text of its elements' or of their states', or a state
 * `is_flag` says yes to, in a when or a state's line */
static int names_any(const layout_t *l, int (*is_call)(int call), int (*is_flag)(int flag))
{
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        if (e->kind == LK_TEXT && text_names(layout_str(l, e->text), is_call)) return 1;
        for (int k = 0; k < e->n_when; k++)
            if (is_flag(e->when[k].flag)) return 1;
        for (int k = 0; k < e->n_state; k++) {
            if (is_flag(e->state[k].on.flag)) return 1;
            if (e->state[k].prop == LP_TEXT && text_names(layout_str(l, e->state[k].v), is_call)) return 1;
        }
    }
    return 0;
}

/* One of Now Playing's calls, and of its states */
static int np_call(int call) { return LAYOUT_CALL_WHERE[call] == WHERE_NP; }
static int np_flag(int flag) { return LAYOUT_FLAG_WHERE[flag] == WHERE_NP; }

int layout_names_np(const layout_t *l) { return names_any(l, np_call, np_flag); }

int layout_names_flag(const layout_t *l, int flag)
{
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        for (int k = 0; k < e->n_when; k++)
            if (e->when[k].flag == flag) return 1;
        for (int k = 0; k < e->n_state; k++)
            if (e->state[k].on.flag == flag) return 1;
    }
    return 0;
}

int layout_shows_wave(const layout_t *l)
{
    for (int i = 0; i < l->n; i++)
        if (l->el[i].kind == LK_PROGRESS && l->el[i].style == LSTYLE_WAVE) return 1;
    return layout_names_flag(l, LF_wave);
}

/* {lyric} or {lyric_next}, and the lyric state */
static int lyric_call(int call) { return call == LC_lyric || call == LC_lyric_next; }
static int lyric_flag(int flag) { return flag == LF_lyric; }

int layout_names_lyric(const layout_t *l) { return names_any(l, lyric_call, lyric_flag); }

static int holds(layout_cond_t c, layout_flags_t flags) { return ((flags >> c.flag) & 1) != c.neg; }

int layout_shown(const layout_elem_t *e, layout_flags_t flags)
{
    for (int i = 0; i < e->n_when; i++) if (!holds(e->when[i], flags)) return 0;
    return 1;
}

layout_color_t layout_list_color(const layout_t *l, int which, layout_flags_t flags)
{
    const layout_color_t *base[LLC_N] = {&l->list.color, &l->list.value_color, &l->list.icon_color, &l->list.mark_color};
    layout_color_t c = *base[which];
    for (int i = 0; i < l->list.n_state; i++)
        if (l->list.state[i].which == which && holds(l->list.state[i].on, flags)) c = l->list.state[i].color;
    return c;
}

const layout_state_t *layout_state(const layout_elem_t *e, int prop, layout_flags_t flags)
{
    const layout_state_t *st = NULL;
    for (int i = 0; i < e->n_state; i++)
        if (e->state[i].prop == prop && holds(e->state[i].on, flags)) st = &e->state[i];
    return st;
}

void layout_shift(const layout_elem_t *e, layout_flags_t flags, int *dx, int *dy)
{
    *dx = *dy = 0;
    const layout_state_t *st;
    if ((st = layout_state(e, LP_X, flags))) *dx = st->v - e->x;
    else if ((st = layout_state(e, LP_RIGHT, flags))) *dx = e->right - st->v;
    if ((st = layout_state(e, LP_Y, flags))) *dy = st->v - e->y;
    else if ((st = layout_state(e, LP_BOTTOM, flags))) *dy = e->bottom - st->v;
}

void layout_place(const layout_elem_t *e, int W, int H, int cw, int ch, int *x, int *y, int *w, int *h)
{
    *w = e->w != LAYOUT_UNSET ? e->w : e->x != LAYOUT_UNSET && e->right != LAYOUT_UNSET ? W - e->x - e->right : cw;
    *x = e->x != LAYOUT_UNSET ? e->x : e->right != LAYOUT_UNSET ? W - e->right - *w : 0;
    *h = e->h != LAYOUT_UNSET ? e->h : e->y != LAYOUT_UNSET && e->bottom != LAYOUT_UNSET ? H - e->y - e->bottom : ch;
    *y = e->y != LAYOUT_UNSET ? e->y : e->bottom != LAYOUT_UNSET ? H - e->bottom - *h : 0;
}

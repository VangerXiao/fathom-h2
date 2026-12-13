/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* A layout file read (layout.h): layout_parse, and what it refuses with the reason. */
#include "ui/layout.h"
#include "ui/layout_internal.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *const SCREEN_NAMES[LAYOUT_N] = {"Now Playing", "the header", "the footer", "a list", "Home", "a list of albums",
                                                   "a list of songs", "Settings", "a list of artists", "Radio and Podcasts"};

/* ---------- reading ---------- */

/* The keys, and the kinds of element each is for (bit LK_*; K_SCREEN: [screen]) */
enum { K_X, K_Y, K_W, K_H, K_RIGHT, K_BOTTOM, K_WHEN, K_OPACITY, K_BG, K_COLOR, K_RADIUS, K_BORDER, K_BORDER_COLOR,
       K_TEXT, K_FONT, K_ALIGN, K_VALIGN, K_WRAP, K_LINES, K_OVERFLOW, K_PAD, K_BETWEEN, K_GIVES_WAY, K_FILE, K_SIZE, K_SHADOW,
       K_PAUSE, K_SOURCE, K_STYLE, K_SEGMENTS, K_GAP, K_MARKER, K_MARKER_COLOR, K_KNOB, K_ENDS_BEFORE, K_LEFT_OF,
       K_SPACE, K_BELOW, K_RIGHT_OF, K_LEVEL_WITH, K_FACE, K_FRAMES, K_FPS, K_COLUMNS, K_CASE, K_HIDE, K_BARS, K_PEAK, K_PEAK_COLOR, K_PLAY_COLOR, K_FROM, K_TO, K_HAND, K_DOT, K_INNER, K_SPIN, K_CHARS, K_LETTER_SPACE, K_LINE_SPACE, K_SHADOW_COLOR, K_SHADOW_OFFSET, K_PAUSE_IMAGE, K_PAUSE_COLOR, K_STEPS,
       K_BG_TO, K_COLOR_TO, K_GRADIENT, K_IMAGE, K_BG_IMAGE, K_DIRECTION, K_BLUR, K_DIM, K_N };   /* (in KEYS[]'s order: "it has: ..." lists them so, as the checker does) */
#define B(k) (1u << LK_##k)
#define ALL (B(BOX) | B(TEXT) | B(IMAGE) | B(COVER) | B(PROGRESS) | B(ICONS) | B(METER) | B(DIAL) | B(BACKDROP))
static const struct { const char *name; unsigned kinds; } KEYS[K_N] = {
    [K_X] = {"x", ALL}, [K_Y] = {"y", ALL}, [K_W] = {"w", B(BOX) | B(TEXT) | B(PROGRESS) | B(METER) | B(BACKDROP)},
    [K_H] = {"h", B(BOX) | B(TEXT) | B(PROGRESS) | B(ICONS) | B(METER) | B(BACKDROP)}, [K_RIGHT] = {"right", ALL}, [K_BOTTOM] = {"bottom", ALL},
    [K_WHEN] = {"when", ALL}, [K_OPACITY] = {"opacity", ALL},
    [K_BG] = {"bg", B(BOX) | B(TEXT) | B(COVER) | B(PROGRESS) | B(METER) | B(BACKDROP)},
    [K_COLOR] = {"color", B(TEXT) | B(COVER) | B(PROGRESS) | B(ICONS) | B(METER) | B(DIAL) | B(IMAGE)},
    [K_RADIUS] = {"radius", B(BOX) | B(TEXT) | B(IMAGE) | B(COVER) | B(PROGRESS) | B(METER) | B(BACKDROP)},
    [K_BORDER] = {"border", B(BOX) | B(TEXT) | B(IMAGE) | B(COVER) | B(PROGRESS)},
    [K_BORDER_COLOR] = {"border_color", B(BOX) | B(TEXT) | B(IMAGE) | B(COVER) | B(PROGRESS)},
    [K_TEXT] = {"text", B(TEXT)}, [K_FONT] = {"font", B(TEXT) | B(PROGRESS)}, [K_ALIGN] = {"align", B(TEXT)},
    [K_VALIGN] = {"valign", B(TEXT)}, [K_WRAP] = {"wrap", B(TEXT)}, [K_LINES] = {"lines", B(TEXT)},
    [K_OVERFLOW] = {"overflow", B(TEXT)},
    [K_PAD] = {"pad", B(TEXT)}, [K_BETWEEN] = {"between", B(TEXT)}, [K_GIVES_WAY] = {"gives_way_to", B(TEXT)},
    [K_FILE] = {"file", B(IMAGE)}, [K_SIZE] = {"size", B(COVER) | B(DIAL)}, [K_SHADOW] = {"shadow", B(COVER)},
    [K_PAUSE] = {"pause", B(COVER)}, [K_SOURCE] = {"source", B(PROGRESS) | B(IMAGE) | B(DIAL)}, [K_STYLE] = {"style", B(PROGRESS)},
    [K_SEGMENTS] = {"segments", B(PROGRESS) | B(METER)}, [K_GAP] = {"gap", B(PROGRESS) | B(ICONS) | B(METER)}, [K_MARKER] = {"marker", B(PROGRESS)},
    [K_MARKER_COLOR] = {"marker_color", B(PROGRESS)}, [K_KNOB] = {"knob", B(PROGRESS)},
    [K_ENDS_BEFORE] = {"ends_before", B(TEXT)}, [K_LEFT_OF] = {"left_of", B(ICONS)}, [K_SPACE] = {"space", B(TEXT) | B(ICONS)},
    [K_BELOW] = {"below", B(TEXT) | B(BOX) | B(IMAGE)}, [K_RIGHT_OF] = {"right_of", B(IMAGE)},
    [K_LEVEL_WITH] = {"level_with", B(IMAGE)},
    [K_FACE] = {"face", B(TEXT) | B(PROGRESS)},
    [K_FRAMES] = {"frames", B(IMAGE)}, [K_FPS] = {"fps", B(IMAGE)}, [K_COLUMNS] = {"columns", B(IMAGE)},
    [K_CASE] = {"case", B(TEXT)},
    [K_HIDE] = {"hide", B(ICONS)},
    [K_BARS] = {"bars", B(METER) | B(PROGRESS)}, [K_PEAK] = {"peak", B(METER) | B(PROGRESS)}, [K_PEAK_COLOR] = {"peak_color", B(METER) | B(PROGRESS)},
    [K_PLAY_COLOR] = {"play_color", B(ICONS)},
    [K_FROM] = {"from", B(DIAL)}, [K_TO] = {"to", B(DIAL)}, [K_HAND] = {"hand", B(DIAL)}, [K_DOT] = {"dot", B(DIAL)},
    [K_INNER] = {"inner", B(DIAL)}, [K_SPIN] = {"spin", B(COVER)}, [K_CHARS] = {"chars", B(PROGRESS)},
    [K_LETTER_SPACE] = {"letter_space", B(TEXT)}, [K_LINE_SPACE] = {"line_space", B(TEXT)},
    [K_SHADOW_COLOR] = {"shadow_color", B(COVER)}, [K_SHADOW_OFFSET] = {"shadow_offset", B(COVER)},
    [K_PAUSE_IMAGE] = {"pause_image", B(COVER)}, [K_PAUSE_COLOR] = {"pause_color", B(COVER)},
    [K_STEPS] = {"steps", B(IMAGE)},
    [K_BG_TO] = {"bg_to", B(BOX) | B(TEXT) | B(PROGRESS)}, [K_COLOR_TO] = {"color_to", B(PROGRESS)},
    [K_GRADIENT] = {"gradient", B(BOX) | B(TEXT) | B(PROGRESS)},
    [K_IMAGE] = {"image", B(PROGRESS)}, [K_BG_IMAGE] = {"bg_image", B(PROGRESS)}, [K_DIRECTION] = {"direction", B(PROGRESS)},
    [K_BLUR] = {"blur", B(BACKDROP)}, [K_DIM] = {"dim", B(BACKDROP)},
};
/* ...and the ones a state may change, as the properties they are */
static const struct { int key, prop; } STATE_KEYS[] = {
    {K_COLOR, LP_COLOR}, {K_BG, LP_BG}, {K_OPACITY, LP_OPACITY}, {K_TEXT, LP_TEXT}, {K_FILE, LP_FILE},
    {K_BORDER_COLOR, LP_BORDER_COLOR}, {K_X, LP_X}, {K_Y, LP_Y}, {K_RIGHT, LP_RIGHT}, {K_BOTTOM, LP_BOTTOM},
};

typedef struct {
    layout_t *l;
    char *err;
    size_t errcap;
    int bad, line;
    unsigned where;                             /* this screen's bit in the names' "where" */
    uint16_t ref_between[LAYOUT_MAX_ELEMS][2];  /* names (pool) until every element is read */
    uint16_t ref_gives[LAYOUT_MAX_ELEMS], ref_below[LAYOUT_MAX_ELEMS];
    uint16_t ref_ends[LAYOUT_MAX_ELEMS], ref_left[LAYOUT_MAX_ELEMS], ref_right[LAYOUT_MAX_ELEMS];
    uint16_t ref_level[LAYOUT_MAX_ELEMS];
    uint8_t said[LAYOUT_MAX_ELEMS];             /* its text or picture was given, and refused: not also "missing" */
    uint8_t said_font[LAYOUT_MAX_ELEMS];        /* its font or face was given (a bar's: only in characters) */
    uint8_t said_bg[LAYOUT_MAX_ELEMS];          /* its bg was given (bg_to runs from it), and gradient */
    uint8_t said_grad[LAYOUT_MAX_ELEMS];
    int screen_bg;                              /* [screen] bg was said (bg = none: not) */
    int screen_to_line, screen_grad;            /* ...bg_to's line and gradient's (0: not said) */
    int sel_bg, sel_to_line, sel_grad;          /* ...[selection]'s */
    int rows_line;                              /* [list] rows: its line (0: not said), checked with tiles at the end */
    int face_line;                              /* [list] face = extra: its line, checked with the fonts at the end */
    int hdr_h_line, hdr_place_line;             /* the header's [screen] height and place: their lines (0: not said), */
                                                /* ...mistakes with show = no */
} parse_t;

static void fail(parse_t *p, const char *fmt, ...)
{
    p->bad++;
    if (!p->err || !p->errcap) return;
    size_t len = strlen(p->err);
    if (len + 1 >= p->errcap) return;
    int n = p->line ? snprintf(p->err + len, p->errcap - len, "line %d: ", p->line) : 0;
    if (n < 0 || len + (size_t)n + 1 >= p->errcap) return;
    len += (size_t)n;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->err + len, p->errcap - len, fmt, ap);
    va_end(ap);
    len = strlen(p->err);
    if (len + 1 < p->errcap) { p->err[len] = '\n'; p->err[len + 1] = '\0'; }
}

static uint16_t pool_add(parse_t *p, const char *s)
{
    layout_t *l = p->l;
    size_t n = strlen(s) + 1;
    if ((size_t)l->pool_len + n > sizeof l->pool) { fail(p, "the layout's texts are too long together"); return 0; }
    memcpy(l->pool + l->pool_len, s, n);
    uint16_t at = (uint16_t)l->pool_len;
    l->pool_len += (int)n;
    return at;
}

/* Digits, with a sign in front or not: nothing else (strtol let " 5" through,
 * the stand-alone checker didn't) */
static int digits(const char *v)
{
    if (*v == '+' || *v == '-') v++;
    if (!*v) return 0;
    for (; *v; v++) if (!isdigit((unsigned char)*v)) return 0;
    return 1;
}

/* v is a whole number from lo to hi (1), into *out; or not (0, and nothing said) */
static int whole(const char *v, int lo, int hi, int *out)
{
    char *end;
    long n = strtol(v, &end, 10);
    if (!digits(v) || *end || n < lo || n > hi) return 0;
    *out = (int)n;
    return 1;
}

/* A whole number from lo to hi */
static int number(parse_t *p, const char *what, const char *v, int lo, int hi, int *out)
{
    if (!whole(v, lo, hi, out)) { fail(p, "%s = %s: a whole number from %d to %d", what, v, lo, hi); return -1; }
    return 0;
}

/* ...into a byte or a 16-bit place of the layout, left as it was if v isn't one */
static void number_u8(parse_t *p, const char *what, const char *v, int lo, int hi, uint8_t *out)
{
    int n = 0;
    if (!number(p, what, v, lo, hi, &n)) *out = (uint8_t)n;
}

static void number_i16(parse_t *p, const char *what, const char *v, int lo, int hi, int16_t *out)
{
    int n = 0;
    if (!number(p, what, v, lo, hi, &n)) *out = (int16_t)n;
}

static int color(parse_t *p, const char *what, const char *v, layout_color_t *out)
{
    int role = theme_pick(v, LAYOUT_COLORS, LCOL_N);
    if (role >= 0 && LCOL_IS_ART(role) && p->l->screen != LAYOUT_NOWPLAYING && p->l->screen != LAYOUT_HEADER) {
        fail(p, "%s = %s: the cover's colours are for Now Playing and the header", what, v);
        return -1;
    }
    if (role >= 0) {
        if (LCOL_IS_ART(role)) p->l->names_art = 1;
        out->set = 1; out->role = (uint8_t)role; out->rgb = 0;
        return 0;
    }
    uint32_t own;
    if (theme_hex_color(v, &own)) {
        fail(p, "%s = %s: one of the theme's colours (%s) or #RRGGBB", what, v, layout_words(LAYOUT_COLORS, LCOL_N));
        return -1;
    }
    out->set = 1;
    out->role = LCOL_OWN;
    out->rgb = own;
    return 0;
}

/* A text size: one of the theme's, or px of its font */
static void font(parse_t *p, const char *what, const char *v, uint8_t *role, int16_t *px)
{
    int r = theme_pick(v, LAYOUT_FONTS, LFONT_N), n = 0;
    if (r >= 0) { *role = (uint8_t)r; return; }
    if (!whole(v, 8, 120, &n)) {
        fail(p, "%s = %s: one of the theme's text sizes (%s) or a size in px from 8 to 120", what, v, layout_words(LAYOUT_FONTS, LFONT_N));
        return;
    }
    *role = LFONT_PX;
    *px = (int16_t)n;
}

/* One of the words opts into *out (its place in them); if not, `what = v: said`
 * (the words as a message says them: "yes or no") */
static int word(parse_t *p, const char *what, const char *v, const char *const *opts, int n, const char *said, uint8_t *out)
{
    int r = theme_pick(v, opts, n);
    if (r < 0) { fail(p, "%s = %s: %s", what, v, said); return -1; }
    *out = (uint8_t)r;
    return 0;
}

static int yes_no(parse_t *p, const char *what, const char *v, uint8_t *out)
{
    static const char *const yn[] = {"no", "yes"};
    return word(p, what, v, yn, 2, "yes or no", out);
}

/* One of the words opts (as `what = v: a, b, c` if not) into *out */
static int choice(parse_t *p, const char *what, const char *v, const char *const *opts, int n, uint8_t *out)
{
    return word(p, what, v, opts, n, layout_words(opts, n), out);
}

/* "left", "right" or "none": a line at a row's edge (LEDGE_*) */
static void edge(parse_t *p, const char *what, const char *v, uint8_t *out)
{
    static const char *const sides[] = {"none", "left", "right"};
    word(p, what, v, sides, 3, "left, right or none", out);
}

/* The theme's font or its [font] extra (LFACE_*) */
static int face(parse_t *p, const char *what, const char *v, uint8_t *out)
{
    static const char *const faces[] = {"main", "extra"};
    return word(p, what, v, faces, 2, "main or extra", out);
}

/* A corner: the theme's, a pill's, or px from 0 to 120 (LAYOUT_RADIUS_*) */
static void radius(parse_t *p, const char *what, const char *v, int16_t *out)
{
    if (!strcmp(v, "theme")) *out = LAYOUT_RADIUS_THEME;
    else if (!strcmp(v, "pill")) *out = LAYOUT_RADIUS_PILL;
    else number_i16(p, what, v, 0, 120, out);
}

/* "vertical" (top to bottom) or "horizontal" (left to right): which way a fill runs */
static void gradient(parse_t *p, const char *what, const char *v, uint8_t *out)
{
    static const char *const o[] = {"vertical", "horizontal"};
    choice(p, what, v, o, 2, out);
}

/* "playing" or "!radio" */
static int cond(parse_t *p, char *v, layout_cond_t *out)
{
    v = theme_trim(v);
    int neg = *v == '!';
    if (neg) v = theme_trim(v + 1);
    int f = theme_pick(v, LAYOUT_FLAGS, LF_N);
    if (f < 0 || !(LAYOUT_FLAG_WHERE[f] & p->where)) {
        if (f >= 0) fail(p, "the state \"%s\" isn't known on this screen (%s)", v, SCREEN_NAMES[p->l->screen]);
        else fail(p, "\"%s\" is not a state (the states: %s)", v, layout_words(LAYOUT_FLAGS, LF_N));
        return -1;
    }
    out->flag = (uint8_t)f;
    out->neg = (uint8_t)neg;
    return 0;
}

/* A text's calls are all known: "{title}", and "{{" for a brace */
static int text_ok(parse_t *p, const char *what, const char *v)
{
    for (const char *s = v; *s; s++) {
        if (*s != '{') continue;
        if (s[1] == '{') { s++; continue; }
        const char *end;
        int c = layout_call_at(s, &end);
        char name[32];
        if (!end || end - s - 1 >= (int)sizeof name || end == s + 1) {
            fail(p, "%s = %s: a \"{\" opens a call, as {title} (write {{ for a brace itself)", what, v);
            return -1;
        }
        memcpy(name, s + 1, (size_t)(end - s - 1));
        name[end - s - 1] = '\0';
        if (c < 0) { fail(p, "{%s} is not a call (the calls: %s)", name, layout_words(LAYOUT_CALLS, LC_N)); return -1; }
        if (!(LAYOUT_CALL_WHERE[c] & p->where)) {
            fail(p, "{%s} isn't known on this screen (%s)", name, SCREEN_NAMES[p->l->screen]);
            return -1;
        }
        s = end;
    }
    return 0;
}

/* A picture of the theme's: a PNG inside its folder */
static int picture_ok(parse_t *p, const char *what, const char *v)
{
    size_t n = strlen(v);
    int where = n ? theme_path_check(v) : THEME_PATH_OUTSIDE;
    if (where == THEME_PATH_OUTSIDE) {
        fail(p, "%s = %s: a file inside the theme's folder", what, v);
        return -1;
    }
    if (where == THEME_PATH_SEPARATOR) {         /* ("img\wood.png", "C:a.png": the same nowhere else) */
        fail(p, "%s = %s: use / between folders (no \\ or :)", what, v);
        return -1;
    }
    if (n < 5 || strcasecmp(v + n - 4, ".png")) { fail(p, "%s = %s: a PNG picture (.png)", what, v); return -1; }
    if (n > LAYOUT_PICTURE_NAME_MAX) { fail(p, "%s: a picture's name of %d characters at most", what, LAYOUT_PICTURE_NAME_MAX); return -1; }
    return 0;
}

static void elem_defaults(layout_elem_t *e, int kind)
{
    memset(e, 0, sizeof *e);
    e->kind = (uint8_t)kind;
    e->x = e->y = e->w = e->h = e->right = e->bottom = LAYOUT_UNSET;
    e->opacity = 100;
    e->h_font = -1;
    e->between[0] = e->between[1] = e->gives_way = e->ends_before = e->left_of = e->below = e->right_of = e->level_with = -1;
    if (kind == LK_TEXT) {
        e->font = LFONT_BODY;
        e->color = (layout_color_t){1, LCOL_TEXT, 0};
        e->space = 8;
    } else if (kind == LK_DIAL) {              /* a dot of the text's colour, a knob's travel: 7 o'clock to 5 */
        e->color = (layout_color_t){1, LCOL_TEXT, 0};
        e->from = -135;
        e->to = 135;
        e->dot = 5;
    } else if (kind == LK_METER) {             /* ten bars of the text's colour, 2 px apart, solid */
        e->color = (layout_color_t){1, LCOL_TEXT, 0};
        e->marker_color = (layout_color_t){1, LCOL_SIGNAL, 0};
        e->bars = 10;
        e->gap = 2;
    } else if (kind == LK_ICONS) {
        e->w = LAYOUT_ICONS_W;
        e->h = 20;
        e->gap = 6;
        e->space = 6;
    } else if (kind == LK_COVER) {
        e->w = e->h = 136;
        e->bg = (layout_color_t){1, LCOL_SURFACE, 0};          /* with no picture: the theme's surface, and the icon on it */
        e->color = (layout_color_t){1, LCOL_TEXT_MUTED, 0};
        e->radius = LAYOUT_RADIUS_THEME;
        e->shadow = LSHADOW_THEME;
        e->shadow_off = 4;
        e->shadow_color = (layout_color_t){1, LCOL_OWN, 0x0B0918};
        e->pause = 1;
    } else if (kind == LK_PROGRESS) {
        e->font = LFONT_BODY;                  /* (written in characters: style = text) */
        e->color = (layout_color_t){1, LCOL_SIGNAL, 0};
        e->bg = (layout_color_t){1, LCOL_SURFACE, 0};
        e->marker_color = (layout_color_t){1, LCOL_TEXT, 0};
        e->radius = 3;
        e->segments = 24;
        e->gap = 2;
        e->marker = 1;
    } else if (kind == LK_BACKDROP) {          /* the cover, well blurred and a little darker */
        e->blur = 5;
        e->dim = 30;
    }
}

/* One "key = value" of an element; `what` is "[text title] key" for messages */
static void elem_key(parse_t *p, int idx, int key, const char *what, char *v)
{
    layout_elem_t *e = &p->l->el[idx];
    int n = 0;
    switch (key) {
    case K_X: number_i16(p, what, v, 0, LAYOUT_SCREEN_W, &e->x); break;
    case K_Y: number_i16(p, what, v, 0, LAYOUT_SCREEN_H, &e->y); break;
    case K_RIGHT: number_i16(p, what, v, 0, LAYOUT_SCREEN_W, &e->right); break;
    case K_BOTTOM: number_i16(p, what, v, 0, LAYOUT_SCREEN_H, &e->bottom); break;
    case K_W: number_i16(p, what, v, 1, LAYOUT_SCREEN_W, &e->w); break;
    case K_H: {
        int role = e->kind == LK_TEXT ? theme_pick(v, LAYOUT_FONTS, LFONT_N) : -1;
        if (role >= 0) { e->h_font = (int8_t)role; e->h = LAYOUT_UNSET; }
        else if (!number(p, what, v, 1, LAYOUT_SCREEN_H, &n)) { e->h = (int16_t)n; e->h_font = -1; }
        break;
    }
    case K_WHEN: {
        e->n_when = 0;
        for (char *save = NULL, *tok = strtok_r(v, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
            if (e->n_when == LAYOUT_MAX_WHEN) { fail(p, "%s: at most %d states", what, LAYOUT_MAX_WHEN); break; }
            if (!cond(p, tok, &e->when[e->n_when])) e->n_when++;
        }
        break;
    }
    case K_OPACITY: number_u8(p, what, v, 0, 100, &e->opacity); break;
    case K_BG: color(p, what, v, &e->bg); p->said_bg[idx] = 1; break;
    case K_BG_TO: color(p, what, v, &e->bg_to); break;
    case K_COLOR_TO: color(p, what, v, &e->color_to); break;
    case K_GRADIENT: gradient(p, what, v, &e->grad_h); p->said_grad[idx] = 1; break;
    case K_IMAGE: if (!picture_ok(p, what, v)) e->bar_image = pool_add(p, v); break;
    case K_BG_IMAGE: if (!picture_ok(p, what, v)) e->bar_bg = pool_add(p, v); break;
    case K_DIRECTION: {
        static const char *const o[] = {"right", "left", "up", "down"};
        choice(p, what, v, o, 4, &e->direction);
        break;
    }
    case K_BLUR: number_u8(p, what, v, 1, 10, &e->blur); break;
    case K_DIM: number_u8(p, what, v, 0, 90, &e->dim); break;
    case K_COLOR: color(p, what, v, &e->color); break;
    case K_BORDER_COLOR: color(p, what, v, &e->border_color); break;
    case K_MARKER_COLOR: color(p, what, v, &e->marker_color); break;
    case K_RADIUS: radius(p, what, v, &e->radius); break;
    case K_BORDER: number_u8(p, what, v, 0, 8, &e->border); break;
    case K_TEXT: if (!text_ok(p, what, v)) e->text = pool_add(p, v); else p->said[idx] = 1; break;
    case K_FONT: font(p, what, v, &e->font, &e->font_px); p->said_font[idx] = 1; break;
    case K_ALIGN: {
        static const char *const o[] = {"left", "center", "right"};
        choice(p, what, v, o, 3, &e->align);
        break;
    }
    case K_VALIGN: {
        static const char *const o[] = {"top", "middle", "bottom", "caps"};
        choice(p, what, v, o, 4, &e->valign);
        break;
    }
    case K_OVERFLOW: {
        static const char *const o[] = {"dots", "scroll", "clip"};
        choice(p, what, v, o, 3, &e->overflow);
        break;
    }
    case K_WRAP: yes_no(p, what, v, &e->wrap); break;
    case K_LINES: number_u8(p, what, v, 2, 6, &e->lines); break;
    case K_PAD: number_i16(p, what, v, 0, 40, &e->pad); break;
    case K_LETTER_SPACE: if (!number(p, what, v, -4, 20, &n)) e->letter_space = (int8_t)n; break;
    case K_LINE_SPACE: if (!number(p, what, v, -8, 20, &n)) e->line_space = (int8_t)n; break;
    case K_BETWEEN: {
        char *comma = strchr(v, ',');
        if (!comma) { fail(p, "%s = %s: two texts' names, as: between = album, next", what, v); break; }
        *comma = '\0';
        p->ref_between[idx][0] = pool_add(p, theme_trim(v));
        p->ref_between[idx][1] = pool_add(p, theme_trim(comma + 1));
        break;
    }
    case K_GIVES_WAY: p->ref_gives[idx] = pool_add(p, v); break;
    case K_CASE: {
        static const char *const cases[] = {"normal", "upper"};
        choice(p, what, v, cases, 2, &e->upper);
        break;
    }
    case K_FACE: p->said_font[idx] = 1; face(p, what, v, &e->face); break;
    case K_BELOW: {                                   /* "below = title" or "below = title, 4" */
        char *comma = strchr(v, ',');
        if (comma) {
            *comma = '\0';
            if (number(p, what, theme_trim(comma + 1), 0, 40, &n)) break;
            e->below_gap = (int8_t)n;
        }
        p->ref_below[idx] = pool_add(p, theme_trim(v));
        break;
    }
    case K_RIGHT_OF: {                                /* "right_of = format" or "right_of = format, 10" */
        char *comma = strchr(v, ',');
        e->right_of_gap = 6;
        if (comma) {
            *comma = '\0';
            if (number(p, what, theme_trim(comma + 1), 0, 40, &n)) break;
            e->right_of_gap = (int8_t)n;
        }
        p->ref_right[idx] = pool_add(p, theme_trim(v));
        break;
    }
    case K_LEVEL_WITH: p->ref_level[idx] = pool_add(p, v); break;
    case K_ENDS_BEFORE: p->ref_ends[idx] = pool_add(p, v); break;
    case K_LEFT_OF: p->ref_left[idx] = pool_add(p, v); break;
    case K_SPACE: number_i16(p, what, v, 0, 40, &e->space); break;
    case K_FILE:
    case K_KNOB: if (!picture_ok(p, what, v)) e->file = pool_add(p, v); else p->said[idx] = 1; break;
    case K_SIZE: if (!number(p, what, v, e->kind == LK_DIAL ? 8 : 34, LAYOUT_SCREEN_H, &n)) e->w = e->h = (int16_t)n; break;
    case K_FROM: number_i16(p, what, v, -360, 360, &e->from); break;
    case K_TO: number_i16(p, what, v, -360, 360, &e->to); break;
    case K_HAND: {
        static const char *const o[] = {"dot", "needle"};
        choice(p, what, v, o, 2, &e->hand);
        break;
    }
    case K_DOT: number_u8(p, what, v, 1, 24, &e->dot); break;
    case K_INNER: number_u8(p, what, v, 0, 120, &e->inner); break;
    case K_SPIN: number_u8(p, what, v, 1, 60, &e->spin); break;
    case K_SHADOW: {
        static const char *const o[] = {"theme", "none", "hard"};
        choice(p, what, v, o, 3, &e->shadow);
        break;
    }
    case K_PAUSE: yes_no(p, what, v, &e->pause); break;
    case K_PAUSE_IMAGE: if (!picture_ok(p, what, v)) e->file = pool_add(p, v); break;   /* (a cover's file: its pause sign) */
    case K_PAUSE_COLOR: color(p, what, v, &e->marker_color); break;                      /* (a cover's marker_color: the bars') */
    case K_SHADOW_COLOR: color(p, what, v, &e->shadow_color); break;
    case K_SHADOW_OFFSET: number_u8(p, what, v, 1, 16, &e->shadow_off); break;
    case K_HIDE: {                                    /* the icons the row leaves out: "hide = play, shuffle" */
        /* (the value itself, cut where its commas are: a copy of 160 bytes cut a long one short, and refused
         * what the checker read) */
        for (char *save = NULL, *t = strtok_r(v, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
            t = theme_trim(t);
            int r = theme_pick(t, LAYOUT_ICONS, LAYOUT_ICON_N);
            if (r < 0) { fail(p, "%s = %s: %s", what, t, layout_words(LAYOUT_ICONS, LAYOUT_ICON_N)); break; }
            e->hide |= (uint8_t)(1u << r);
        }
        break;
    }
    case K_SOURCE: {
        int r = theme_pick(v, LAYOUT_SOURCES, LSRC_N);
        if (r < 0) fail(p, "%s = %s: %s", what, v, layout_words(LAYOUT_SOURCES, LSRC_N));
        else if (e->kind == LK_IMAGE) e->follow = (uint8_t)(r + 1);
        else e->source = (uint8_t)r;
        break;
    }
    case K_STYLE: {
        static const char *const o[] = {"theme", "bar", "segments", "text", "wave"};
        choice(p, what, v, o, 5, &e->style);
        break;
    }
    case K_CHARS: {                                   /* "#.": two characters, the part done and the rest */
        int cps = 0;
        for (const unsigned char *s = (const unsigned char *)v; *s; s++) cps += (*s & 0xC0) != 0x80;
        if (cps != 2 || strchr(v, '{') || strchr(v, '}')) fail(p, "%s = %s: two characters, the part done and the rest, as #.", what, v);
        else e->chars = pool_add(p, v);
        break;
    }
    case K_SEGMENTS: number_u8(p, what, v, 2, 64, &e->segments); break;
    case K_FRAMES: number_u8(p, what, v, 2, 32, &e->frames); break;
    case K_FPS: number_u8(p, what, v, 1, 12, &e->fps); break;
    case K_COLUMNS: number_u8(p, what, v, 1, 32, &e->columns); break;
    case K_STEPS: number_u8(p, what, v, 2, 32, &e->steps); break;
    case K_GAP: number_u8(p, what, v, 0, 8, &e->gap); break;
    case K_BARS:
        if (e->kind == LK_PROGRESS) number_u8(p, what, v, 8, LAYOUT_WAVE_BARS_MAX, &e->bars);   /* (a wave's) */
        else number_u8(p, what, v, 2, LAYOUT_METER_BARS_MAX, &e->bars);
        break;
    case K_PEAK: yes_no(p, what, v, &e->peak); break;
    case K_PEAK_COLOR:
    case K_PLAY_COLOR: color(p, what, v, &e->marker_color); break;
    case K_MARKER: {                           /* (yes: a line across the bar; square: a square the bar's thickness) */
        static const char *const mk[] = {"no", "yes", "square"};
        word(p, what, v, mk, 3, "yes, no or square", &e->marker);
        break;
    }
    default: break;
    }
}

/* "color.scrubbing = signal": the property while the state holds */
static void elem_state(parse_t *p, int idx, int key, char *flag, const char *what, char *v)
{
    layout_elem_t *e = &p->l->el[idx];
    int prop = -1;
    for (size_t i = 0; i < sizeof STATE_KEYS / sizeof STATE_KEYS[0]; i++)
        if (STATE_KEYS[i].key == key) prop = STATE_KEYS[i].prop;
    if (prop < 0) {
        fail(p, "%s: a state can change color, bg, border_color, opacity, text, file, x, y, right and bottom, not %s", what, KEYS[key].name);
        return;
    }
    /* (the cover's colour and ground are its square's, under the picture: its opacity, border and place change with a state) */
    if (e->kind == LK_COVER && (prop == LP_COLOR || prop == LP_BG)) {
        fail(p, "%s: a state can change the cover's opacity, border_color and place, not its %s", what, KEYS[key].name);
        return;
    }
    if (e->n_state == LAYOUT_MAX_STATES) { fail(p, "%s: at most %d lines like this for an element", what, LAYOUT_MAX_STATES); return; }
    layout_state_t st;
    memset(&st, 0, sizeof st);
    st.prop = (uint8_t)prop;
    int bad = p->bad, n = 0;
    cond(p, flag, &st.on);
    switch (prop) {
    case LP_COLOR:
    case LP_BG:
    case LP_BORDER_COLOR: color(p, what, v, &st.color); break;
    case LP_OPACITY: if (!number(p, what, v, 0, 100, &n)) st.v = (uint16_t)n; break;
    case LP_TEXT: if (!text_ok(p, what, v)) st.v = pool_add(p, v); break;
    case LP_FILE: if (!picture_ok(p, what, v)) st.v = pool_add(p, v); break;
    case LP_X: case LP_RIGHT: if (!number(p, what, v, 0, LAYOUT_SCREEN_W, &n)) st.v = (uint16_t)n; break;
    case LP_Y: case LP_BOTTOM: if (!number(p, what, v, 0, LAYOUT_SCREEN_H, &n)) st.v = (uint16_t)n; break;
    default: break;
    }
    if (bad == p->bad) e->state[e->n_state++] = st;
}

/* "[list] color.current = signal": a list's colour while a row's state holds */
static void list_state(parse_t *p, char *k, char *v)
{
    static const char *const which[LLC_N] = {"color", "value_color", "icon_color", "mark_color"};
    layout_t *l = p->l;
    char *dot = strchr(k, '.');
    *dot = '\0';
    int w = theme_pick(k, which, LLC_N);
    char what[256];
    snprintf(what, sizeof what, "[list] %s.%s", k, dot + 1);
    if (w < 0) { fail(p, "%s: a row's state can change color, value_color, icon_color and mark_color", what); return; }
    if (l->list.n_state == LAYOUT_MAX_STATES) { fail(p, "%s: at most %d lines like this in [list]", what, LAYOUT_MAX_STATES); return; }
    layout_cond_t on;
    layout_color_t c;
    int bad = p->bad;
    cond(p, dot + 1, &on);
    color(p, what, v, &c);
    if (bad != p->bad) return;
    l->list.state[l->list.n_state].which = (uint8_t)w;
    l->list.state[l->list.n_state].on = on;
    l->list.state[l->list.n_state].color = c;
    l->list.n_state++;
}

static int find_elem(const layout_t *l, const char *id)
{
    for (int i = 0; i < l->n; i++) if (!strcmp(l->el[i].id, id)) return i;
    return -1;
}

/* An element's size one way, for one that has it (w, or both x and right: finish's has_w): what it
 * says, or what its two ends leave of the area's `all` px */
static int elem_room(int size, int from, int to, int all) { return size != LAYOUT_UNSET ? size : all - from - to; }

/* An element's bars, gap apart and a pixel wide at least, in the mw px it has across: 1, or 0 and
 * it is said */
static int bars_room(parse_t *p, const char *what, const layout_elem_t *e, int mw)
{
    int need = e->bars + (e->bars - 1) * e->gap;
    if (need <= mw) return 1;
    fail(p, "%s: %d bars %d px apart need %d px across; it is %d", what, e->bars, e->gap, need, mw);
    return 0;
}

/* Element i is of a kind a layout has one of (the cover, a backdrop, the icons' row): a second one
 * is told so (said: "a layout has one cover"), with the first's name */
static void only_one(parse_t *p, int i, const char *what, const char *said)
{
    const layout_t *l = p->l;
    int kind = l->el[i].kind, k = first_kind(l, kind, i);
    if (k >= 0) fail(p, "%s: %s ([%s %s] is it)", what, said, LAYOUT_KINDS[kind], l->el[k].id);
}

/* What only shows once the whole file is read: an element with what it needs,
 * and the elements it names */
static void finish(parse_t *p)
{
    layout_t *l = p->l;
    int W, H;                                       /* (the area its elements are placed in) */
    layout_cell(l, &W, &H);
    for (int i = 0; i < l->n; i++) {
        layout_elem_t *e = &l->el[i];
        char what[64];
        snprintf(what, sizeof what, "[%s %s]", LAYOUT_KINDS[e->kind], e->id);
        p->line = e->line;
        for (int k = 0; k < e->n_state; k++) {      /* a place in a state: moved from its own */
            int pr = e->state[k].prop;
            int16_t own = pr == LP_X ? e->x : pr == LP_Y ? e->y : pr == LP_RIGHT ? e->right : pr == LP_BOTTOM ? e->bottom : 0;
            if (pr >= LP_X && pr <= LP_BOTTOM && own == LAYOUT_UNSET) {
                static const char *const nm[] = {"x", "y", "right", "bottom"};
                fail(p, "%s: %s.%s%s moves it from its own %s: give it %s", what, nm[pr - LP_X],
                     e->state[k].on.neg ? "!" : "", LAYOUT_FLAGS[e->state[k].on.flag], nm[pr - LP_X], nm[pr - LP_X]);
            }
        }
        if (p->ref_between[i][0]) {
            int a = find_elem(l, l->pool + p->ref_between[i][0]), b = find_elem(l, l->pool + p->ref_between[i][1]);
            if (a < 0 || b < 0 || a == i || b == i || l->el[a].kind != LK_TEXT || l->el[b].kind != LK_TEXT)
                fail(p, "%s between: the names of two other texts of this layout", what);
            else if (e->y != LAYOUT_UNSET || e->bottom != LAYOUT_UNSET)
                fail(p, "%s: between places it; leave y and bottom out", what);
            else if (e->h == LAYOUT_UNSET)
                fail(p, "%s: between needs its height (h, in px)", what);
            /* (one placed below another may be below this one: text_top would go round for ever) */
            else if (p->ref_between[a][0] || p->ref_between[b][0] || p->ref_below[a] || p->ref_below[b])
                fail(p, "%s between: two texts that have a place of their own (y or bottom), not between or below others", what);
            else { e->between[0] = (int8_t)a; e->between[1] = (int8_t)b; }
        }
        if (p->ref_below[i]) {
            int a = find_elem(l, l->pool + p->ref_below[i]);
            if (a < 0 || a >= i || (l->el[a].kind != LK_TEXT && l->el[a].kind != LK_BOX && l->el[a].kind != LK_IMAGE))
                fail(p, "%s below: the name of a text, box or picture before it in this layout", what);
            else if (e->y != LAYOUT_UNSET || e->bottom != LAYOUT_UNSET || p->ref_between[i][0])
                fail(p, "%s: below places it; leave y, bottom and between out", what);
            else e->below = (int8_t)a;
        }
        if (p->ref_right[i]) {
            int a = find_elem(l, l->pool + p->ref_right[i]);
            if (a < 0 || a >= i || l->el[a].kind != LK_TEXT)
                fail(p, "%s right_of: the name of a text before it in this layout", what);
            else if (e->x != LAYOUT_UNSET || e->right != LAYOUT_UNSET || e->y != LAYOUT_UNSET || e->bottom != LAYOUT_UNSET ||
                     p->ref_below[i])
                fail(p, "%s: right_of places it, across and down; leave x, right, y, bottom and below out", what);
            else e->right_of = (int8_t)a;
        }
        if (p->ref_level[i]) {
            int a = find_elem(l, l->pool + p->ref_level[i]);
            if (a < 0 || a >= i || l->el[a].kind != LK_TEXT)
                fail(p, "%s level_with: the name of a text before it in this layout", what);
            else if (e->y != LAYOUT_UNSET || e->bottom != LAYOUT_UNSET || p->ref_below[i] || p->ref_right[i])
                fail(p, "%s: level_with places it down the screen; leave y, bottom, below and right_of out", what);
            else e->level_with = (int8_t)a;
        }
        if (p->ref_gives[i]) {
            int a = find_elem(l, l->pool + p->ref_gives[i]);
            if (a < 0 || a == i || l->el[a].kind != LK_TEXT) fail(p, "%s gives_way_to: the name of another text of this layout", what);
            else e->gives_way = (int8_t)a;
        }
        if (p->ref_ends[i]) {
            int a = find_elem(l, l->pool + p->ref_ends[i]);
            if (a < 0 || a == i || (l->el[a].kind != LK_TEXT && l->el[a].kind != LK_ICONS))
                fail(p, "%s ends_before: the name of another text of this layout, or of its icons", what);
            else if (e->x == LAYOUT_UNSET || e->w != LAYOUT_UNSET || e->right != LAYOUT_UNSET)
                fail(p, "%s: ends_before gives its width, from x; leave w and right out", what);
            else e->ends_before = (int8_t)a;
        }
        if (p->ref_left[i]) {
            int a = find_elem(l, l->pool + p->ref_left[i]);
            if (a < 0 || l->el[a].kind != LK_TEXT) fail(p, "%s left_of: the name of a text of this layout", what);
            else if (e->x != LAYOUT_UNSET || e->right != LAYOUT_UNSET) fail(p, "%s: left_of places it; leave x and right out", what);
            else e->left_of = (int8_t)a;
        }
        if (e->kind == LK_BACKDROP) {
            /* the whole area unless it says less: from x (or 0) to right (or the edge), y (or 0) to bottom */
            if (e->x == LAYOUT_UNSET && e->right == LAYOUT_UNSET) e->x = 0;
            if (e->w == LAYOUT_UNSET && (e->x == LAYOUT_UNSET || e->right == LAYOUT_UNSET)) {
                if (e->x == LAYOUT_UNSET) e->x = 0;
                else e->right = 0;
            }
            if (e->y == LAYOUT_UNSET && e->bottom == LAYOUT_UNSET) e->y = 0;
            if (e->h == LAYOUT_UNSET && (e->y == LAYOUT_UNSET || e->bottom == LAYOUT_UNSET)) {
                if (e->y == LAYOUT_UNSET) e->y = 0;
                else e->bottom = 0;
            }
        }
        int has_w = e->w != LAYOUT_UNSET || (e->x != LAYOUT_UNSET && e->right != LAYOUT_UNSET) || e->ends_before >= 0;
        int has_h = e->h != LAYOUT_UNSET || (e->y != LAYOUT_UNSET && e->bottom != LAYOUT_UNSET);
        /* both ends given: the size between them, which must be there (x + right past the width left it below 0) */
        if (e->x != LAYOUT_UNSET && e->right != LAYOUT_UNSET && e->w == LAYOUT_UNSET && W - e->x - e->right < 1)
            fail(p, "%s: x %d and right %d leave it no width (the area is %d px wide)", what, e->x, e->right, W);
        if (e->y != LAYOUT_UNSET && e->bottom != LAYOUT_UNSET && e->h == LAYOUT_UNSET && H - e->y - e->bottom < 1)
            fail(p, "%s: y %d and bottom %d leave it no height (the area is %d px high)", what, e->y, e->bottom, H);
        if (e->x == LAYOUT_UNSET && e->right == LAYOUT_UNSET && !p->ref_left[i] && !p->ref_right[i])
            fail(p, "%s: where it is across the screen (x, or right)", what);
        if (e->y == LAYOUT_UNSET && e->bottom == LAYOUT_UNSET && e->between[0] < 0 && !p->ref_between[i][0] && !p->ref_below[i] &&
            !p->ref_right[i] && !p->ref_level[i])
            fail(p, "%s: where it is down the screen (y, or bottom)", what);
        if (e->border && !e->border_color.set) e->border_color = (layout_color_t){1, LCOL_TEXT_MUTED, 0};
        if (e->bg_to.set && !p->said_bg[i]) fail(p, "%s: bg_to is where its bg runs to: give it bg too", what);
        if (p->said_grad[i] && !e->bg_to.set && !e->color_to.set)
            fail(p, "%s: gradient is for a fill that runs from one colour to another (bg_to%s)", what, e->kind == LK_PROGRESS ? ", color_to" : "");
        /* the music's level: measured for Now Playing alone (while it shows one) */
        int src = layout_source(e);
        if (src >= LSRC_LEVEL && l->screen != LAYOUT_NOWPLAYING)
            fail(p, "%s: source = %s is Now Playing's alone (the music's level is measured there)", what, LAYOUT_SOURCES[src]);
        switch (e->kind) {
        case LK_BOX:
            if (!has_w || !has_h) fail(p, "%s: a box needs its size (w and h)", what);
            if (!e->bg.set && !e->border) fail(p, "%s: a box needs a colour (bg) or a border", what);
            break;
        case LK_TEXT:
            if (!e->text && !p->said[i]) fail(p, "%s: what it says (text = ...)", what);
            if (e->face == LFACE_EXTRA && e->font != LFONT_PX) fail(p, "%s: face = extra needs its size in px (font = 40)", what);
            if (e->lines && (e->h != LAYOUT_UNSET || e->h_font >= 0 || e->between[0] >= 0 ||
                             (e->y != LAYOUT_UNSET && e->bottom != LAYOUT_UNSET)))
                fail(p, "%s: lines works out its height, from y down (or from bottom up); leave h and between out, "
                        "and give y or bottom, not both", what);
            else if (e->lines && !has_w) fail(p, "%s: a text of several lines needs its width (w)", what);
            else if (e->lines) e->wrap = 1;
            if (e->wrap && !has_h && !e->lines) fail(p, "%s: a wrapped text needs how tall it is (lines, or h in px)", what);
            if (e->wrap && !e->lines && !has_w) fail(p, "%s: a wrapped text needs its width (w)", what);
            if (e->wrap && e->h_font >= 0) fail(p, "%s: h as a text size is for one line; a wrapped text needs h in px", what);
            if (e->overflow == LOVER_SCROLL && !has_w) fail(p, "%s: a scrolling text needs its width (w)", what);
            if (e->overflow == LOVER_SCROLL && e->wrap) fail(p, "%s: a text scrolls or wraps, not both", what);
            break;
        case LK_IMAGE:
            if (!e->file && !p->said[i]) fail(p, "%s: its picture (file = name.png)", what);
            if (e->fps && !e->frames) fail(p, "%s: fps is for a strip of frames (frames = 2 to 32)", what);
            if (e->follow && !e->frames) fail(p, "%s: source is for a strip of frames (frames = 2 to 32)", what);
            else if (e->follow && e->fps && !e->steps)
                fail(p, "%s: a strip moves by fps or follows its source; both at once take steps (its rows, down)", what);
            if (e->steps && !(e->frames && e->fps && e->follow))
                fail(p, "%s: steps is for a strip that turns and follows a value at once: frames, fps and source with it", what);
            else if (e->steps && e->columns) fail(p, "%s: a strip with steps has its frames across and its steps down: leave columns out", what);
            if (e->frames && !e->fps && !e->follow) e->fps = 4;
            if (e->columns && !e->frames) fail(p, "%s: columns is for a strip of frames (frames = 2 to 32)", what);
            else if (e->columns > e->frames) fail(p, "%s: columns %d, more than its %d frames", what, e->columns, e->frames);
            if (e->frames && !e->columns) e->columns = e->frames;
            break;
        case LK_COVER: only_one(p, i, what, "a layout has one cover"); break;
        case LK_BACKDROP: only_one(p, i, what, "a layout has one backdrop"); break;
        case LK_PROGRESS:
            if (e->style == LSTYLE_TEXT) {             /* written in characters: as wide as w, a line of its font high */
                if (!has_w) fail(p, "%s: a bar in characters needs its width (w)", what);
                if (e->face == LFACE_EXTRA && e->font != LFONT_PX) fail(p, "%s: face = extra needs its size in px (font = 40)", what);
                if (e->bg_to.set || e->color_to.set || p->said_grad[i])
                    fail(p, "%s: a bar in characters is in its two colours: color_to, bg_to and gradient are a drawn bar's", what);
                if (e->direction != LDIR_RIGHT) fail(p, "%s: a bar in characters fills towards the right (direction = right)", what);
            } else {
                /* (a bar of pictures: the pictures' size, checked with them, unless w and h say it) */
                if ((!has_w || !has_h) && !e->bar_image && !e->bar_bg) fail(p, "%s: a progress bar needs its size (w and h)", what);
                if (e->chars || p->said_font[i]) fail(p, "%s: chars, font and face are for a bar in characters (style = text)", what);
            }
            if ((e->bar_image || e->bar_bg) && (e->style == LSTYLE_SEGMENTS || e->style == LSTYLE_TEXT || e->style == LSTYLE_WAVE))
                fail(p, "%s: a bar of pictures (image, bg_image) is cut where it has got to: style = %s has none", what,
                     e->style == LSTYLE_TEXT ? "text" : e->style == LSTYLE_WAVE ? "wave" : "segments");
            if (e->style == LSTYLE_WAVE) {             /* the song's waveform: bars across it, the part played in color */
                int mw = elem_room(e->w, e->x, e->right, W);
                if (e->source != LSRC_POSITION) fail(p, "%s: a wave is the song's, and shows where it has got to (source = position)", what);
                if (e->direction != LDIR_RIGHT) fail(p, "%s: a wave runs with the song, towards the right (direction = right)", what);
                if (e->bg_to.set || e->color_to.set || p->said_grad[i])
                    fail(p, "%s: a wave is in its two colours: color_to, bg_to and gradient are a plain bar's", what);
                if (e->file) fail(p, "%s: a wave has no knob: its bars change colour where the song has got to", what);
                if (has_w && e->bars) bars_room(p, what, e, mw);
                else if (has_w && layout_wave_bars(0, e->gap, mw) < 8)
                    fail(p, "%s: a wave needs room for 8 bars; in %d px there are %d", what, mw, layout_wave_bars(0, e->gap, mw));
            } else if (e->bars) fail(p, "%s: bars is for a wave (style = wave): segments are a plain bar's", what);
            if (e->bar_image && e->color_to.set) fail(p, "%s: color_to is for a part done in colours: image draws it", what);
            if (e->bar_bg && e->bg_to.set) fail(p, "%s: bg_to is for a track in colours: bg_image draws it", what);
            if (e->peak && e->source < LSRC_LEVEL)
                fail(p, "%s: peak is for a bar of the music's level (source = level, level_left or level_right)", what);
            else if (e->peak && e->style == LSTYLE_TEXT) fail(p, "%s: peak is for a drawn bar: a bar in characters has none", what);
            else if (e->peak && (e->bar_image || e->bar_bg)) fail(p, "%s: peak is for a bar in colours: a bar of pictures has none", what);
            if (l->screen == LAYOUT_HEADER && e->source == LSRC_POSITION)
                fail(p, "%s: in the header a bar shows the battery or the volume (source = battery or volume)", what);
            /* (each may be 64 segments, an object each: a few bars, not 48) */
            if (count_kind(l, LK_PROGRESS, i + 1) == LAYOUT_MAX_BARS + 1) fail(p, "%s: at most %d progress bars in a layout", what, LAYOUT_MAX_BARS);
            break;
        case LK_DIAL:
            if (e->w == LAYOUT_UNSET) fail(p, "%s: a dial needs its size (size)", what);
            else if (e->dot * 2 > e->w) fail(p, "%s: a dot of %d px in a dial of %d", what, e->dot, e->w);
            else if (e->hand == LHAND_NEEDLE && e->inner * 2 >= e->w) fail(p, "%s: a needle from %d px out, in a dial of %d", what, e->inner, e->w);
            if (e->from == e->to) fail(p, "%s: from and to are the same angle", what);
            else if (abs(e->to - e->from) > 360) fail(p, "%s: from %d to %d is more than a turn", what, e->from, e->to);
            if (l->screen == LAYOUT_HEADER && e->source == LSRC_POSITION)
                fail(p, "%s: in the header a dial shows the battery or the volume (source = battery or volume)", what);
            break;
        case LK_METER: {
            /* (its size: w and h, or what x and right, y and bottom leave between them) */
            int mw = elem_room(e->w, e->x, e->right, W), mh = elem_room(e->h, e->y, e->bottom, H);
            if (!has_w || !has_h) fail(p, "%s: a meter needs its size (w and h)", what);
            else if (bars_room(p, what, e, mw) && e->segments && e->segments * 2 - 1 > mh)
                fail(p, "%s: %d segments need %d px down; it is %d", what, e->segments, e->segments * 2 - 1, mh);
            if (count_kind(l, LK_METER, i + 1) == LAYOUT_MAX_METERS + 1) fail(p, "%s: at most %d meters in a layout", what, LAYOUT_MAX_METERS);
            break;
        }
        case LK_ICONS: {
            if (l->screen == LAYOUT_NOWPLAYING && !l->no_header)
                fail(p, "%s: the status icons are the header's; on Now Playing they need [screen] header = hide", what);
            only_one(p, i, what, "a header has one row of icons");
            break;
        }
        default: break;
        }
    }
    p->line = 0;
}

/* The screen's and the selection's fills that run from one colour to another: from a bg said, and a
 * selection's only where it fills (each said at its line) */
static void fills(parse_t *p)
{
    layout_t *l = p->l;
    static const char *const styles[] = {"theme", "pill", "bar", "outline", "underline", "lines", "none"};
    if ((p->line = p->screen_to_line) && l->bg_to.set && !p->screen_bg) fail(p, "[screen] bg_to is where its bg runs to: give it bg too");
    if ((p->line = p->screen_grad) && !l->bg_to.set) fail(p, "[screen] gradient is for a bg that runs to bg_to");
    if ((p->line = p->sel_to_line) && l->list.sel_bg_to.set) {
        if (!p->sel_bg) fail(p, "[selection] bg_to is where its bg runs to: give it bg too");
        else if (l->list.sel_style >= LSEL_OUTLINE)
            fail(p, "[selection] bg_to: style = %s has no fill (a gradient is for theme, pill and bar)", styles[l->list.sel_style]);
    }
    if ((p->line = p->sel_grad) && !l->list.sel_bg_to.set) fail(p, "[selection] gradient is for a bg that runs to bg_to");
    p->line = 0;
}

/* (what rows may be on Home, said where a list's may not) */
#define TILE_ROWS_TOO(screen) ((screen) == LAYOUT_HOME || (screen) == LAYOUT_ALBUMS ? " (2 to 4 with tiles)" : "")
_Static_assert(LAYOUT_TILE_ROWS_MIN == 2 && LAYOUT_TILE_ROWS_MAX == 4, "TILE_ROWS_TOO says them");

/* A list's rows a screen, now that it is known whether they are rows of tiles; and the tiles' size */
static void list_rows(parse_t *p)
{
    layout_t *l = p->l;
    int line = p->line;
    p->line = p->rows_line;
    if (l->list.tiles && !p->rows_line) l->list.rows = LAYOUT_TILE_ROWS;
    else if (l->list.tiles && l->list.rows > LAYOUT_TILE_ROWS_MAX) {
        fail(p, "[list] rows = %d with tiles: a whole number from %d to %d", l->list.rows, LAYOUT_TILE_ROWS_MIN, LAYOUT_TILE_ROWS_MAX);
        l->list.rows = LAYOUT_TILE_ROWS;
    } else if (!l->list.tiles && p->rows_line && l->list.rows < LAYOUT_ROWS_MIN) {
        fail(p, "[list] rows = %d: a whole number from %d to %d%s", l->list.rows, LAYOUT_ROWS_MIN, LAYOUT_ROWS_MAX, TILE_ROWS_TOO(l->screen));
        l->list.rows = 5;
    }
    p->line = p->face_line;
    if (l->list.face == LFACE_EXTRA && l->list.font != LFONT_PX && l->list.value_font != LFONT_PX)
        fail(p, "[list] face = extra needs font or value_font in px (font = 20)");
    p->line = line;
    int w, h;
    layout_tile(l, &w, &h);
    if (l->list.tiles && (w < LAYOUT_TILE_MIN_W || h < LAYOUT_TILE_MIN_H))
        fail(p, "[list] tiles = %d and rows = %d leave tiles of %d x %d px: at least %d x %d (fewer tiles across or rows, "
                "or a smaller margin, gap or top)", l->list.tiles, l->list.rows, w, h, LAYOUT_TILE_MIN_W, LAYOUT_TILE_MIN_H);
}

/* A list's own parts before its layout says anything of them: Fathom's own rows */
static void list_defaults(layout_t *l)
{
    l->list.rows = 5;
    l->list.gap = 4;
    l->list.margin_l = l->list.margin_r = 6;
    l->list.font = LFONT_BODY;
    l->list.value_font = LFONT_VALUE;
    l->list.color = (layout_color_t){1, LCOL_TEXT, 0};
    l->list.value_color = l->list.icon_color = (layout_color_t){1, LCOL_TEXT_MUTED, 0};
    l->list.mark_color = (layout_color_t){1, LCOL_SIGNAL, 0};
    l->list.artist_color = (layout_color_t){1, LCOL_ARTIST, 0};
    l->list.selected_color = (layout_color_t){1, LCOL_SELECT_FG, 0};
    l->list.sel_bg = (layout_color_t){1, LCOL_SELECT_BG, 0};
    l->list.sel_radius = LAYOUT_RADIUS_THEME;
    l->list.sel_line = 2;
    l->list.tile_pad = LAYOUT_TILE_PAD;
    l->list.sel_edge_w = l->list.mark_edge_w = 3;
    l->list.sel_edge_color = (layout_color_t){1, LCOL_SIGNAL, 0};
    l->list.sb_color = (layout_color_t){1, LCOL_TEXT_MUTED, 0};
    l->list.sb_opacity = 60;
    l->list.sb_w = 3;
    l->list.sb_right = 1;
    l->list.sb_radius = 2;
    l->list.sb_x = 6;
    l->list.text_left = LAYOUT_TEXT_LEFT_STD;
    l->list.plain_left = LAYOUT_TEXT_LEFT_STD;
    l->list.sb_len = LAYOUT_UNSET;              /* (across: to as far from the right as x is from the left) */
    /* ([pane]: placed by the layout, nothing until then) */
    l->pane.x = l->pane.y = l->pane.w = l->pane.h = LAYOUT_UNSET;
    l->pane.border_color = (layout_color_t){1, LCOL_SURFACE, 0};
    l->pane.color = (layout_color_t){1, LCOL_TEXT, 0};
    l->pane.font = LFONT_BODY;
}

/* The sections a layout has: [layout], [screen], a list's [list], [selection] and [scrollbar], and
 * an element's; SEC_SKIP, one refused (its lines say nothing more) */
enum { SEC_NONE, SEC_LAYOUT, SEC_SCREEN, SEC_LIST, SEC_SELECTION, SEC_SCROLLBAR, SEC_ELEM, SEC_SKIP,
       SEC_ICON_IMAGES, SEC_PANE };

/* A section's line, "[kind name]" (t, trimmed): the section it starts. An element's is made here:
 * *cur is its number, and what its "[kind name]" for messages. */
static int section(parse_t *p, char *t, int *cur, char *what, size_t whatcap)
{
    layout_t *l = p->l;
    int is_list = layout_is_list(l->screen);
    char *end = strchr(t, ']');
    if (!end || end[1]) { fail(p, "a section is written [kind name], alone on its line"); return SEC_SKIP; }
    *end = '\0';
    char *name = theme_trim(t + 1);
    if (!strcmp(name, "layout")) return SEC_LAYOUT;
    if (!strcmp(name, "screen")) return SEC_SCREEN;
    if (is_list && !strcmp(name, "list")) return SEC_LIST;
    if (is_list && !strcmp(name, "selection")) return SEC_SELECTION;
    if (is_list && !strcmp(name, "scrollbar")) return SEC_SCROLLBAR;
    if (is_list && !strcmp(name, "icon_images")) return SEC_ICON_IMAGES;
    if (is_list && !strcmp(name, "pane")) {
        if (l->screen != LAYOUT_HOME) { fail(p, "[pane]: Home's alone (home.layout)"); return SEC_SKIP; }
        if (!l->pane.on) l->pane.line = p->line;
        l->pane.on = 1;
        return SEC_PANE;
    }
    char *sp = name;
    while (*sp && !isspace((unsigned char)*sp)) sp++;
    char *id = *sp ? theme_trim(sp + 1) : sp;
    *sp = '\0';
    int kind = theme_pick(name, LAYOUT_KINDS, LK_N);
    if (kind < 0) { fail(p, "[%s]: not a kind of element (%s)", name, layout_words(LAYOUT_KINDS, LK_N)); return SEC_SKIP; }
    if (!(LAYOUT_KIND_WHERE[kind] & p->where)) {
        fail(p, "[%s %s]: %s", name, id, (p->where & WHERE_LIST) ? "a list's layout has boxes and pictures; its texts are Fathom's"
                                         : kind == LK_COVER ? "the cover is Now Playing's"
                                         : kind == LK_METER ? "a meter is Now Playing's"
                                         : kind == LK_DIAL ? "a dial is Now Playing's or the header's"
                                         : kind == LK_BACKDROP ? "a backdrop is Now Playing's" : "the status icons are the header's");
        return SEC_SKIP;
    }
    int ok = *id && strlen(id) < sizeof l->el[0].id;
    for (const char *c = id; *c; c++) ok = ok && (isalnum((unsigned char)*c) || *c == '_' || *c == '-');
    if (!ok) { fail(p, "[%s %s]: an element needs a name of its own, of letters, digits, _ and -", name, id); return SEC_SKIP; }
    if (find_elem(l, id) >= 0) { fail(p, "[%s %s]: there is an element named %s already", name, id, id); return SEC_SKIP; }
    if (l->n == LAYOUT_MAX_ELEMS) { fail(p, "more than %d elements", LAYOUT_MAX_ELEMS); return SEC_SKIP; }
    if ((p->where & WHERE_LIST) && l->n == LAYOUT_MAX_DECOR) {
        fail(p, "more than %d boxes and pictures in a row", LAYOUT_MAX_DECOR);
        return SEC_SKIP;
    }
    *cur = l->n++;
    elem_defaults(&l->el[*cur], kind);
    snprintf(l->el[*cur].id, sizeof l->el[*cur].id, "%s", id);
    l->el[*cur].line = (uint16_t)p->line;
    snprintf(what, whatcap, "[%s %s]", name, id);
    return SEC_ELEM;
}

/* [layout] format: 1 if the file is written for a newer Fathom (nothing more of it is read: its
 * keys may mean other things) */
static int layout_key(parse_t *p, const char *k, const char *v)
{
    int f = 0;
    if (strcmp(k, "format")) { fail(p, "[layout] has no %s (it has: format)", k); return 0; }
    if (number(p, "[layout] format", v, 1, 9999, &f)) return 0;
    p->l->format = f;
    if (f <= LAYOUT_FORMAT) return 0;
    fail(p, "written for a newer Fathom (layout format %d; this one reads %d)", f, LAYOUT_FORMAT);
    return 1;
}

static void screen_key(parse_t *p, const char *k, const char *v)
{
    layout_t *l = p->l;
    layout_screen_t screen = l->screen;
    if (!strcmp(k, "bg") && !strcmp(v, "none") && (screen == LAYOUT_HEADER || screen == LAYOUT_FOOTER))
        l->bg.set = 0, p->screen_bg = 0;              /* (what is behind shows) */
    else if (!strcmp(k, "bg")) { color(p, "[screen] bg", v, &l->bg); p->screen_bg = 1; }
    else if (!strcmp(k, "bg_to")) { color(p, "[screen] bg_to", v, &l->bg_to); p->screen_to_line = p->line; }
    else if (!strcmp(k, "gradient")) { gradient(p, "[screen] gradient", v, &l->grad_h); p->screen_grad = p->line; }
    else if (!strcmp(k, "image")) { if (!picture_ok(p, "[screen] image", v)) l->image = pool_add(p, v); }
    else if (!strcmp(k, "header")) {             /* Now Playing on the whole screen, its header not drawn */
        static const char *const o[] = {"show", "hide"};
        if (screen != LAYOUT_NOWPLAYING) fail(p, "[screen] header = %s: only Now Playing's layout hides the header", v);
        else word(p, "[screen] header", v, o, 2, "show or hide", &l->no_header);
    }
    else if (!strcmp(k, "volume")) {             /* Now Playing shows the volume itself: no pop-up over it */
        static const char *const o[] = {"popup", "layout"};
        if (screen != LAYOUT_NOWPLAYING) fail(p, "[screen] volume = %s: only Now Playing's layout shows the volume itself", v);
        else word(p, "[screen] volume", v, o, 2, "popup or layout", &l->own_volume);
    }
    else if (!strcmp(k, "height") && screen == LAYOUT_FOOTER)   /* the footer's px, at the foot of the lists */
        number_u8(p, "[screen] height", v, 12, 80, &l->footer_h);
    /* the header's px on every screen, at the top or the foot, or none at all (every screen's area follows it) */
    else if (!strcmp(k, "height") && screen == LAYOUT_HEADER) {
        number_u8(p, "[screen] height", v, LAYOUT_HEADER_H_MIN, LAYOUT_HEADER_H_MAX, &l->header.h);
        p->hdr_h_line = p->line;
    }
    else if (!strcmp(k, "place") && screen == LAYOUT_HEADER) {
        static const char *const o[] = {"top", "bottom"};
        word(p, "[screen] place", v, o, 2, "top or bottom", &l->header.bottom);
        p->hdr_place_line = p->line;
    }
    else if (!strcmp(k, "show") && screen == LAYOUT_HEADER) {
        uint8_t on = 1;
        if (!yes_no(p, "[screen] show", v, &on)) l->header.off = !on;
    }
    else fail(p, "[screen] has no %s (it has: bg, bg_to, gradient, image%s)", k, screen == LAYOUT_NOWPLAYING ? ", header, volume"
                                                               : screen == LAYOUT_FOOTER ? ", height"
                                                               : screen == LAYOUT_HEADER ? ", height, place, show" : "");
}

/* The header's height and place said with show = no: there is no header for them (each said at its line) */
static void header_keys(parse_t *p)
{
    layout_t *l = p->l;
    if (!l->header.off) return;
    if ((p->line = p->hdr_h_line)) fail(p, "[screen] height: the header has show = no (none on any screen): leave height out");
    if ((p->line = p->hdr_place_line)) fail(p, "[screen] place: the header has show = no (none on any screen): leave place out");
    p->line = 0;
}

static void list_key(parse_t *p, char *k, char *v)
{
    layout_t *l = p->l;
    layout_screen_t screen = l->screen;
    int n = 0;
    if (!strcmp(k, "rows")) {
        /* (2 to 4 with tiles, which may come after it: checked together at the end) */
        if (!whole(v, LAYOUT_TILE_ROWS_MIN, LAYOUT_ROWS_MAX, &n))
            fail(p, "[list] rows = %s: a whole number from %d to %d%s", v, LAYOUT_ROWS_MIN, LAYOUT_ROWS_MAX, TILE_ROWS_TOO(screen));
        else { l->list.rows = (uint8_t)n; p->rows_line = p->line; }
    }
    else if (!strcmp(k, "gap")) number_u8(p, "[list] gap", v, 0, 12, &l->list.gap);
    else if (!strcmp(k, "margin")) { if (!number(p, "[list] margin", v, 0, 40, &n)) l->list.margin_l = l->list.margin_r = (uint8_t)n; }
    else if (!strcmp(k, "margin_left")) number_u8(p, "[list] margin_left", v, 0, LAYOUT_MARGIN_MAX, &l->list.margin_l);
    else if (!strcmp(k, "margin_right")) number_u8(p, "[list] margin_right", v, 0, LAYOUT_MARGIN_MAX, &l->list.margin_r);
    else if (!strcmp(k, "top")) number_u8(p, "[list] top", v, 0, 40, &l->list.top);
    else if (!strcmp(k, "bottom")) number_u8(p, "[list] bottom", v, 0, 80, &l->list.bottom);
    else if (!strcmp(k, "detail")) {
        static const char *const where[] = {"right", "below"};
        word(p, "[list] detail", v, where, 2, "right or below", &l->list.detail_below);
    }
    else if (!strcmp(k, "font")) font(p, "[list] font", v, &l->list.font, &l->list.font_px);
    else if (!strcmp(k, "value_font")) font(p, "[list] value_font", v, &l->list.value_font, &l->list.value_font_px);
    else if (!strcmp(k, "face")) { if (!face(p, "[list] face", v, &l->list.face)) p->face_line = p->line; }
    else if (strchr(k, '.')) list_state(p, k, v);
    else if (!strcmp(k, "color")) color(p, "[list] color", v, &l->list.color);
    else if (!strcmp(k, "value_color")) { color(p, "[list] value_color", v, &l->list.value_color); l->list.value_said = 1; }
    else if (!strcmp(k, "artist_color")) { color(p, "[list] artist_color", v, &l->list.artist_color); l->list.artist_said = 1; }
    else if (!strcmp(k, "icon_color")) color(p, "[list] icon_color", v, &l->list.icon_color);
    else if (!strcmp(k, "mark_color")) color(p, "[list] mark_color", v, &l->list.mark_color);
    else if (!strcmp(k, "selected_color")) color(p, "[list] selected_color", v, &l->list.selected_color);
    else if (!strcmp(k, "tiles") && screen != LAYOUT_HOME && screen != LAYOUT_ALBUMS)
        fail(p, "[list] tiles: Home's and the albums' alone (home.layout, albums.layout); the other lists are rows");
    else if (!strcmp(k, "tiles")) {
        static const char *const across[] = {"0", "2", "3", "4"};   /* (4 across: the albums' covers alone) */
        uint8_t w = 0;
        if (!word(p, "[list] tiles", v, across, screen == LAYOUT_ALBUMS ? 4 : 3,
                  screen == LAYOUT_ALBUMS ? "2, 3 or 4 (covers across), or 0 (rows)" : "2 or 3 (tiles across), or 0 (rows)", &w))
            l->list.tiles = (uint8_t)(w ? w + 1 : 0);
    }
    else if (!strcmp(k, "cover") && !strcmp(v, "no")) l->list.no_covers = 1;
    else if (!strcmp(k, "cover") && !digits(v))
        fail(p, "[list] cover = %s: px from %d to %d, or no", v, LAYOUT_COVER_MIN, LAYOUT_COVER_MAX);
    else if (!strcmp(k, "cover")) number_u8(p, "[list] cover", v, LAYOUT_COVER_MIN, LAYOUT_COVER_MAX, &l->list.cover);
    else if (!strcmp(k, "cover_radius") && !strcmp(v, "pill")) l->list.cover_radius = 255;
    else if (!strcmp(k, "cover_radius") && !digits(v))
        fail(p, "[list] cover_radius = %s: px from 0 to %d, or pill", v, LAYOUT_COVER_MAX / 2);
    else if (!strcmp(k, "cover_radius")) { if (!number(p, "[list] cover_radius", v, 0, LAYOUT_COVER_MAX / 2, &n)) l->list.cover_radius = (uint8_t)(n + 1); }
    else if (!strcmp(k, "number")) yes_no(p, "[list] number", v, &l->list.number);
    else if (!strcmp(k, "mark_image")) { if (!picture_ok(p, "[list] mark_image", v)) l->list.mark_image = pool_add(p, v); }
    else if (!strcmp(k, "mark_paused")) { if (!picture_ok(p, "[list] mark_paused", v)) l->list.mark_paused = pool_add(p, v); }
    else if (!strcmp(k, "mark_edge")) edge(p, "[list] mark_edge", v, &l->list.mark_edge);
    else if (!strcmp(k, "mark_edge_w")) number_u8(p, "[list] mark_edge_w", v, 1, 8, &l->list.mark_edge_w);
    else if (!strcmp(k, "text_right")) number_i16(p, "[list] text_right", v, -10, 120, &l->list.text_right);
    else if (!strcmp(k, "plain_left")) number_u8(p, "[list] plain_left", v, 0, 40, &l->list.plain_left);
    else if (!strcmp(k, "text_left")) number_u8(p, "[list] text_left", v, 0, 40, &l->list.text_left);
    else if ((!strcmp(k, "tile_icon") || !strcmp(k, "tile_top") || !strcmp(k, "tile_pad") || !strcmp(k, "tile_wrap") ||
              !strcmp(k, "tile_line_space")) && screen != LAYOUT_HOME && (screen != LAYOUT_ALBUMS || !strcmp(k, "tile_icon")))
        fail(p, "[list] %s: Home's tiles alone (home.layout, with tiles)%s", k,
             screen == LAYOUT_ALBUMS ? ": the albums' covers are as large as their tiles hold" : "");
    else if (!strcmp(k, "tile_name") && screen != LAYOUT_ALBUMS)
        fail(p, "[list] tile_name: the albums' grid alone (albums.layout, with tiles)");
    else if (!strcmp(k, "tile_name")) {
        uint8_t on = 1;
        if (!yes_no(p, "[list] tile_name", v, &on)) l->grid_no_name = !on;
    }
    else if (!strcmp(k, "tile_top")) number_u8(p, "[list] tile_top", v, 0, 60, &l->list.tile_top);
    else if (!strcmp(k, "tile_pad")) number_u8(p, "[list] tile_pad", v, 0, 40, &l->list.tile_pad);
    else if (!strcmp(k, "tile_wrap")) yes_no(p, "[list] tile_wrap", v, &l->list.tile_wrap);
    else if (!strcmp(k, "tile_line_space")) {
        if (!number(p, "[list] tile_line_space", v, -8, 12, &n)) l->list.tile_line_space = (int8_t)n;
    }
    else if (!strcmp(k, "tile_icon")) number_u8(p, "[list] tile_icon", v, LAYOUT_TILE_ICON_MIN, LAYOUT_TILE_ICON_MAX, &l->list.tile_icon);
    else if (!strcmp(k, "icons") || !strcmp(k, "mark")) {
        uint8_t on = 1;
        yes_no(p, k[0] == 'i' ? "[list] icons" : "[list] mark", v, &on);
        if (k[0] == 'i') l->list.no_icons = !on; else l->list.no_mark = !on;
    }
    else fail(p, "[list] has no %s (it has: rows, gap, margin, margin_left, margin_right, top, bottom, detail, font, value_font, face, color, value_color, "
                 "artist_color, icon_color, mark_color, selected_color, cover, cover_radius, number, icons, mark, mark_image, mark_paused, mark_edge, mark_edge_w, text_right, text_left, plain_left%s)", k,
                 screen == LAYOUT_HOME ? ", tiles, tile_icon, tile_top, tile_pad, tile_wrap, tile_line_space"
                 : screen == LAYOUT_ALBUMS ? ", tiles, tile_top, tile_pad, tile_wrap, tile_line_space, tile_name" : "");
}

static void selection_key(parse_t *p, const char *k, const char *v)
{
    static const char *const styles[] = {"theme", "pill", "bar", "outline", "underline", "lines", "none"};
    layout_t *l = p->l;
    if (!strcmp(k, "style")) choice(p, "[selection] style", v, styles, 7, &l->list.sel_style);
    else if (!strcmp(k, "line")) number_u8(p, "[selection] line", v, 1, 6, &l->list.sel_line);
    else if (!strcmp(k, "edge")) edge(p, "[selection] edge", v, &l->list.sel_edge);
    else if (!strcmp(k, "edge_w")) number_u8(p, "[selection] edge_w", v, 1, 8, &l->list.sel_edge_w);
    else if (!strcmp(k, "edge_color")) color(p, "[selection] edge_color", v, &l->list.sel_edge_color);
    else if (!strcmp(k, "slice")) number_u8(p, "[selection] slice", v, 0, 40, &l->list.sel_slice);
    else if (!strcmp(k, "bold")) yes_no(p, "[selection] bold", v, &l->list.sel_bold);
    else if (!strcmp(k, "indent")) number_u8(p, "[selection] indent", v, 0, 40, &l->list.sel_indent);
    else if (!strcmp(k, "size")) number_u8(p, "[selection] size", v, 8, 120, &l->list.sel_size);
    else if (!strcmp(k, "bg")) { color(p, "[selection] bg", v, &l->list.sel_bg); p->sel_bg = 1; }
    else if (!strcmp(k, "bg_to")) { color(p, "[selection] bg_to", v, &l->list.sel_bg_to); p->sel_to_line = p->line; }
    else if (!strcmp(k, "gradient")) { gradient(p, "[selection] gradient", v, &l->list.sel_grad_h); p->sel_grad = p->line; }
    else if (!strcmp(k, "radius")) radius(p, "[selection] radius", v, &l->list.sel_radius);
    else if (!strcmp(k, "image")) { if (!picture_ok(p, "[selection] image", v)) l->list.sel_image = pool_add(p, v); }
    else fail(p, "[selection] has no %s (it has: style, bg, bg_to, gradient, radius, image, slice, line, edge, edge_w, edge_color, bold, "
                 "indent, size)", k);
}

enum { SB_SAID_RIGHT = 1, SB_SAID_ACROSS = 2 };   /* ([scrollbar] right; x, y, length or thumb) */

static void scrollbar_key(parse_t *p, const char *k, const char *v)
{
    layout_t *l = p->l;
    if (!strcmp(k, "color")) color(p, "[scrollbar] color", v, &l->list.sb_color);
    else if (!strcmp(k, "opacity")) number_u8(p, "[scrollbar] opacity", v, 0, 100, &l->list.sb_opacity);
    else if (!strcmp(k, "w")) number_u8(p, "[scrollbar] w", v, 1, 12, &l->list.sb_w);
    else if (!strcmp(k, "right")) { number_u8(p, "[scrollbar] right", v, 0, 40, &l->list.sb_right); l->list.sb_said |= SB_SAID_RIGHT; }
    else if (!strcmp(k, "direction")) {
        if (!strcmp(v, "vertical")) l->list.sb_across = 0;
        else if (!strcmp(v, "horizontal")) l->list.sb_across = 1;
        else fail(p, "[scrollbar] direction = %s: vertical or horizontal", v);
    } else if (!strcmp(k, "x")) { number_i16(p, "[scrollbar] x", v, 0, LAYOUT_SCREEN_W - 16, &l->list.sb_x); l->list.sb_said |= SB_SAID_ACROSS; }
    else if (!strcmp(k, "y")) { number_i16(p, "[scrollbar] y", v, 0, layout_area_h() - 1, &l->list.sb_y); l->list.sb_said |= SB_SAID_ACROSS; }
    else if (!strcmp(k, "length")) { number_i16(p, "[scrollbar] length", v, 16, LAYOUT_SCREEN_W, &l->list.sb_len); l->list.sb_said |= SB_SAID_ACROSS; }
    else if (!strcmp(k, "thumb")) { number_i16(p, "[scrollbar] thumb", v, 4, LAYOUT_SCREEN_W, &l->list.sb_thumb); l->list.sb_said |= SB_SAID_ACROSS; }
    else if (!strcmp(k, "radius")) {
        if (!strcmp(v, "pill")) l->list.sb_radius = LAYOUT_RADIUS_PILL;
        else number_i16(p, "[scrollbar] radius", v, 0, 6, &l->list.sb_radius);
    } else if (!strcmp(k, "show")) {
        uint8_t on = 1;
        yes_no(p, "[scrollbar] show", v, &on);
        l->list.sb_hide = !on;
    } else fail(p, "[scrollbar] has no %s (it has: color, opacity, w, right, radius, show, direction, x, y, length, thumb)", k);
}

/* [scrollbar] direction = horizontal: x, y, length and thumb, its track in the screen's width and the area's height;
 * right is a vertical bar's, and those a horizontal one's */
static void scrollbar_finish(parse_t *p)
{
    layout_t *l = p->l;
    p->line = 0;
    if (!l->list.sb_across) {
        if (l->list.sb_said & SB_SAID_ACROSS) fail(p, "[scrollbar]: x, y, length and thumb are for a bar across (direction = horizontal)");
        return;
    }
    if (l->list.sb_said & SB_SAID_RIGHT) fail(p, "[scrollbar]: right is for a bar down the side (direction = vertical): across, x and length place it");
    if (l->list.sb_len == LAYOUT_UNSET) l->list.sb_len = (int16_t)(LAYOUT_SCREEN_W - 2 * l->list.sb_x);
    if (l->list.sb_len < 16) fail(p, "[scrollbar]: x = %d leaves a track of %d px: 16 at least", l->list.sb_x, l->list.sb_len);
    else if (l->list.sb_x + l->list.sb_len > LAYOUT_SCREEN_W)
        fail(p, "[scrollbar]: x = %d and length = %d end past the screen's %d px", l->list.sb_x, l->list.sb_len, LAYOUT_SCREEN_W);
    else if (l->list.sb_thumb > l->list.sb_len) fail(p, "[scrollbar]: a thumb of %d px on a track of %d", l->list.sb_thumb, l->list.sb_len);
    if (l->list.sb_y + l->list.sb_w > layout_area_h())
        fail(p, "[scrollbar]: y = %d and w = %d end below the area's %d px", l->list.sb_y, l->list.sb_w, layout_area_h());
}

/* [icon_images]: "albums = disc.png", a picture of the theme's for one of Fathom's icons, and tint. A name that
 * isn't an icon is warned of (layout_validate), not refused: a newer Fathom's icon in an older one */
static void icon_images_key(parse_t *p, const char *k, const char *v)
{
    layout_t *l = p->l;
    char what[96];
    if (!strcmp(k, "tint")) { yes_no(p, "[icon_images] tint", v, &l->icon_tint); return; }
    int i = theme_pick(k, LAYOUT_ICON_IMAGES, LII_N);
    if (i < 0) {
        if (l->n_icon_unknown < LAYOUT_ICON_UNKNOWN_MAX) l->icon_unknown[l->n_icon_unknown] = pool_add(p, k);
        if (l->n_icon_unknown < 255) l->n_icon_unknown++;
        return;
    }
    snprintf(what, sizeof what, "[icon_images] %s", k);
    if (!picture_ok(p, what, v)) l->icon_image[i] = pool_add(p, v);
}

/* [pane] (Home's): its place and size in Home's area (320 x 212 under the standard header), what it shows, its box,
 * and a line under its picture */
static void pane_key(parse_t *p, const char *k, const char *v)
{
    layout_t *l = p->l;
    static const char *const shows[] = {"playing", "selected"};
    if (!strcmp(k, "x")) number_i16(p, "[pane] x", v, 0, LAYOUT_SCREEN_W - 1, &l->pane.x);
    else if (!strcmp(k, "y")) number_i16(p, "[pane] y", v, 0, layout_area_h() - 1, &l->pane.y);
    else if (!strcmp(k, "w")) number_i16(p, "[pane] w", v, 1, LAYOUT_SCREEN_W, &l->pane.w);
    else if (!strcmp(k, "h")) number_i16(p, "[pane] h", v, 1, layout_area_h(), &l->pane.h);
    else if (!strcmp(k, "show")) word(p, "[pane] show", v, shows, 2, "playing or selected", &l->pane.show);
    else if (!strcmp(k, "size")) number_u8(p, "[pane] size", v, LAYOUT_PANE_SIZE_MIN, LAYOUT_PANE_SIZE_MAX, &l->pane.size);
    else if (!strcmp(k, "radius")) radius(p, "[pane] radius", v, &l->pane.radius);
    else if (!strcmp(k, "bg")) color(p, "[pane] bg", v, &l->pane.bg);
    else if (!strcmp(k, "border")) number_u8(p, "[pane] border", v, 0, 8, &l->pane.border);
    else if (!strcmp(k, "border_color")) color(p, "[pane] border_color", v, &l->pane.border_color);
    else if (!strcmp(k, "name")) yes_no(p, "[pane] name", v, &l->pane.name);
    else if (!strcmp(k, "font")) font(p, "[pane] font", v, &l->pane.font, &l->pane.font_px);
    else if (!strcmp(k, "color")) color(p, "[pane] color", v, &l->pane.color);
    else fail(p, "[pane] has no %s (it has: x, y, w, h, show, size, radius, bg, border, border_color, name, font, color)", k);
}

/* ...placed, beside rows, and room in it for a picture (said where [pane] starts); the rows between the margins */
static void pane_finish(parse_t *p)
{
    layout_t *l = p->l;
    int line = p->line, rows_w = LAYOUT_SCREEN_W - l->list.margin_l - l->list.margin_r;
    if (rows_w < LAYOUT_ROWS_W_MIN)
        fail(p, "[list] margin_left = %d and margin_right = %d leave %d px between them: at least %d", l->list.margin_l,
             l->list.margin_r, rows_w, LAYOUT_ROWS_W_MIN);
    if (!l->pane.on) return;
    p->line = l->pane.line;
    if (l->pane.x == LAYOUT_UNSET || l->pane.y == LAYOUT_UNSET || l->pane.w == LAYOUT_UNSET || l->pane.h == LAYOUT_UNSET)
        fail(p, "[pane]: its place in Home's %d x %d (x, y, w and h, in px)", LAYOUT_SCREEN_W, layout_area_h());
    else if (l->list.tiles)
        fail(p, "[pane]: beside Home's rows, not its tiles (tiles = 0, or no pane)");
    else if (layout_pane_size(l, 0) < LAYOUT_PANE_SIZE_MIN)
        fail(p, "[pane] w = %d and h = %d (border = %d) hold a picture of %d px: at least %d", l->pane.w, l->pane.h, l->pane.border,
             layout_pane_size(l, 0), LAYOUT_PANE_SIZE_MIN);
    p->line = line;
}

/* An element's line: "key = value", or "key.state = value" (what: its "[kind name]") */
static void elem_line(parse_t *p, int cur, const char *what, char *k, char *v)
{
    const layout_elem_t *e = &p->l->el[cur];
    char *dot = strchr(k, '.');
    if (dot) *dot = '\0';
    int key = -1;
    for (int i = 0; i < K_N; i++) if (!strcmp(k, KEYS[i].name)) key = i;
    if (key < 0 || !(KEYS[key].kinds & (1u << e->kind))) {
        char has[400] = "";
        for (int i = 0; i < K_N; i++)
            if (KEYS[i].kinds & (1u << e->kind))
                snprintf(has + strlen(has), sizeof has - strlen(has), "%s%s", has[0] ? ", " : "", KEYS[i].name);
        static const char *const a_kind[LK_N] = {"a box", "a text", "an image", "the cover", "a progress bar", "the icons' row",
                                                 "a meter", "a dial", "a backdrop"};
        fail(p, "%s: %s has no %s (it has: %s)", what, a_kind[e->kind], k, has);
        return;
    }
    /* "[text a] x.playing", whole in what is said of it (cut at 320 bytes, a long list of states lost its end) */
    size_t n = strlen(what) + strlen(k) + (dot ? strlen(dot + 1) : 0) + 3;
    char *full = malloc(n);
    if (!full) { fail(p, "out of memory"); return; }
    snprintf(full, n, "%s %s%s%s", what, k, dot ? "." : "", dot ? dot + 1 : "");
    if (dot) elem_state(p, cur, key, dot + 1, full, v);
    else elem_key(p, cur, key, full, v);
    free(full);
}

int layout_parse(const char *text, layout_screen_t screen, layout_t *l, char *err, size_t errcap)
{
    if (err && errcap) err[0] = '\0';
    layout_release(l);
    memset(l, 0, sizeof *l);
    l->screen = screen;
    l->pool_len = 1;                              /* (pool[0]: the empty text) */
    l->bg = (layout_color_t){screen != LAYOUT_HEADER, LCOL_BG, 0};   /* (the header: none of its own) */
    l->footer_h = screen == LAYOUT_FOOTER ? LAYOUT_FOOTER_H : 0;
    l->header = LAYOUT_HEADER_STD;
    parse_t *p = calloc(1, sizeof *p);
    char *copy = strdup(text ? text : "");
    /* (read into room for the most a layout may have, then kept at its own size) */
    layout_elem_t *work = calloc(LAYOUT_MAX_ELEMS, sizeof *work);
    if (!p || !copy || !work) {
        free(p);
        free(copy);
        free(work);
        if (err && errcap) snprintf(err, errcap, "out of memory\n");
        return -1;
    }
    l->el = work;
    p->l = l;
    p->err = err;
    p->errcap = errcap;
    p->where = 1u << screen;
    int is_list = layout_is_list(screen);
    list_defaults(l);
    int sec = SEC_NONE, cur = -1, newer = 0;
    char what[96] = "";
    char *start = !strncmp(copy, "\xEF\xBB\xBF", 3) ? copy + 3 : copy;
    /* (50 mistakes are enough to say: a long file of them, each with its list of names, took a tenth of a second on the H2) */
    for (char *next = start; next && !newer && p->bad < LAYOUT_MAX_MISTAKES; ) {
        char *line = next;
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        p->line++;
        /* a comment: ";" at the start of a line or after a space (so "a;b" in a text stays) */
        for (char *s = line; *s; s++)
            if (*s == ';' && (s == line || isspace((unsigned char)s[-1]))) { *s = '\0'; break; }
        char *t = theme_trim(line);
        if (!*t) continue;
        if (*t == '[') { sec = section(p, t, &cur, what, sizeof what); continue; }
        char *eq = strchr(t, '=');
        if (!eq) { fail(p, "expected key = value (a comment starts with ;)"); continue; }
        *eq = '\0';
        char *k = theme_trim(t), *v = theme_trim(eq + 1);
        size_t vn = strlen(v);
        if (vn >= 2 && v[0] == '"' && v[vn - 1] == '"') { v[vn - 1] = '\0'; v++; }   /* "  quoted  ": its spaces kept */
        switch (sec) {
        case SEC_SKIP: break;                     /* (a section already refused: its lines said nothing more) */
        case SEC_NONE: fail(p, "%s: before any section; a layout starts with [layout]", k); break;
        case SEC_LAYOUT: newer = layout_key(p, k, v); break;
        case SEC_SCREEN: screen_key(p, k, v); break;
        case SEC_LIST: list_key(p, k, v); break;
        case SEC_SELECTION: selection_key(p, k, v); break;
        case SEC_SCROLLBAR: scrollbar_key(p, k, v); break;
        case SEC_ICON_IMAGES: icon_images_key(p, k, v); break;
        case SEC_PANE: pane_key(p, k, v); break;
        default: elem_line(p, cur, what, k, v); break;
        }
    }
    if (!newer) {
        p->line = 0;
        if (!l->format) fail(p, "no [layout] format: the file starts with [layout] and format = %d", LAYOUT_FORMAT);
        fills(p);
        header_keys(p);
        if (is_list) list_rows(p);
        if (is_list) scrollbar_finish(p);
        if (is_list) pane_finish(p);
        finish(p);
        int sizes[LAYOUT_PX_SIZES_MAX + 1];
        if (layout_font_sizes(l, sizes, LAYOUT_PX_SIZES_MAX + 1) > LAYOUT_PX_SIZES_MAX)
            fail(p, "more than %d text sizes of its own (font = a number)", LAYOUT_PX_SIZES_MAX);
        int cw, ch;
        layout_cell(l, &cw, &ch);
        if (is_list && !l->list.tiles && ch - l->list.gap < LAYOUT_ROW_H_MIN)
            fail(p, "[list] rows = %d and gap = %d leave rows of %d px: at least %d (fewer rows, or a smaller gap or top)", l->list.rows,
                 l->list.gap, ch - l->list.gap, LAYOUT_ROW_H_MIN);
    }
    int bad = p->bad;
    free(copy);
    free(p);
    size_t keep = (size_t)(l->n > 0 ? l->n : 1);   /* (one at least: el is never NULL after a parse) */
    layout_elem_t *fit = keep < LAYOUT_MAX_ELEMS ? malloc(keep * sizeof *fit) : NULL;
    if (fit) {                                    /* (no memory for it: the whole room kept) */
        memcpy(fit, work, keep * sizeof *fit);
        free(work);
        l->el = fit;
    }
    return bad ? -1 : 0;
}

int layout_load_file(const char *path, layout_screen_t screen, layout_t *l, char *err, size_t errcap)
{
    FILE *f = fopen(path, "rbe");
    if (!f) { if (err && errcap) snprintf(err, errcap, "cannot open %s\n", path); return -1; }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = len >= 0 && len <= LAYOUT_FILE_MAX ? malloc((size_t)len + 1) : NULL;
    size_t got = buf ? fread(buf, 1, (size_t)len, f) : 0;
    fclose(f);
    if (!buf || got != (size_t)len) {
        free(buf);
        if (err && errcap) snprintf(err, errcap, len > LAYOUT_FILE_MAX ? "larger than %d KB\n" : "can't be read\n", LAYOUT_FILE_MAX / 1024);
        return -1;
    }
    buf[got] = '\0';
    int r = layout_parse(buf, screen, l, err, errcap);
    free(buf);
    return r;
}

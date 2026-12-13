/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* A theme's folder of layouts checked (layout.h): its files, its pictures and their memory, what to warn of. */
#include "ui/layout.h"
#include "ui/layout_internal.h"
#include "core/bytes.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* The lists whose rows have covers (or a station's or a show's picture), and those that are numbered */
static int has_covers(layout_screen_t s) { return s == LAYOUT_LIST || s == LAYOUT_ALBUMS || s == LAYOUT_SONGS || s == LAYOUT_STATIONS; }
static int has_numbers(layout_screen_t s) { return s == LAYOUT_LIST || s == LAYOUT_ALBUMS || s == LAYOUT_SONGS || s == LAYOUT_ARTISTS; }

/* ---------- a theme's layouts ---------- */

int layout_png_info(const char *path, int *w, int *h, int *alpha)
{
    FILE *f = fopen(path, "rbe");
    if (!f) return -1;
    unsigned char b[33];
    int ok = fread(b, 1, sizeof b, f) == sizeof b && !memcmp(b, "\x89PNG\r\n\x1a\n", 8) && !memcmp(b + 12, "IHDR", 4);
    if (ok) {
        uint32_t ww = be32(b + 16), hh = be32(b + 20);
        int type = b[25];
        ok = ww > 0 && hh > 0 && ww < 100000 && hh < 100000;
        *w = (int)ww;
        *h = (int)hh;
        *alpha = type == 4 || type == 6;
        /* a tRNS chunk before the pixels: transparency in a picture without an alpha channel */
        for (int guard = 0; ok && !*alpha && guard < 64; guard++) {
            unsigned char c[8];
            if (fread(c, 1, 8, f) != 8 || !memcmp(c + 4, "IDAT", 4) || !memcmp(c + 4, "IEND", 4)) break;
            if (!memcmp(c + 4, "tRNS", 4)) *alpha = 1;
            if (fseek(f, (long)be32(c) + 4, SEEK_CUR)) break;
        }
    }
    fclose(f);
    return ok ? 0 : -1;
}

static void say(char *all, size_t cap, const char *file, const char *msg)
{
    if (!all || !cap) return;
    for (const char *s = msg; *s; ) {             /* (each of its lines, the file's name first) */
        const char *nl = strchr(s, '\n');
        int n = nl ? (int)(nl - s) : (int)strlen(s);
        size_t len = strlen(all);
        if (n && len + 1 < cap) snprintf(all + len, cap - len, "%s: %.*s\n", file, n, s);
        s += n + (nl ? 1 : 0);
    }
}

static void first_line(char *out, size_t cap, const char *msg)
{
    snprintf(out, cap, "%s", msg);
    char *nl = strchr(out, '\n');
    if (nl) *nl = '\0';
}

/* A screen's layout found usable with a warning, or refused: its note the message's first line,
 * and each of its lines in all */
static void report(layout_report_t *r, int s, int status, const char *msg, char *all, size_t allcap)
{
    r->status[s] = status;
    first_line(r->note[s], sizeof r->note[s], msg);
    say(all, allcap, LAYOUT_FILES[s], msg);
}

/* A theme's layout of a screen (s), as its folder has it: its path into `path`, and 1 if it is there, a
 * file; 0 if nothing has that name; -1 if what has isn't a file (a folder) */
static int theme_file(const char *dir, const char *prefix, int s, char *path, size_t cap)
{
    struct stat st;
    snprintf(path, cap, "%s/%s%s", dir, prefix, LAYOUT_FILES[s]);
    if (stat(path, &st)) return 0;
    return S_ISREG(st.st_mode) ? 1 : -1;
}

/* A picture in a theme's folder, by the name a layout gives it: its size and transparency from the
 * start of its file (layout_png_info: 0, or -1) */
static int theme_png(const char *dir, const char *name, int *w, int *h, int *alpha)
{
    char path[1400];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    return layout_png_info(path, w, h, alpha);
}

/* A picture a layout names, as the player would have it: its size and transparency, and in msg
 * why it can't be used ("" if it can) */
static void picture_check(const char *dir, const char *name, int *w, int *h, int *alpha, char *msg, size_t cap)
{
    char path[1400];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    struct stat st;
    long size = stat(path, &st) == 0 && S_ISREG(st.st_mode) ? (long)st.st_size : -1;   /* (a folder of its name: can't be read) */
    msg[0] = '\0';
    if (size < 0 || layout_png_info(path, w, h, alpha))
        snprintf(msg, cap, "picture %s can't be read (a PNG in the theme's folder)", name);
    else if (*w > LAYOUT_SCREEN_W || *h > LAYOUT_SCREEN_H)
        snprintf(msg, cap, "picture %s is %d x %d, larger than the screen's %d x %d", name, *w, *h, LAYOUT_SCREEN_W, LAYOUT_SCREEN_H);
    else if (size > LAYOUT_PICTURE_FILE_MAX)
        snprintf(msg, cap, "picture %s is a file of %ld KB, over %d KB", name, (size + 1023) / 1024, LAYOUT_PICTURE_FILE_MAX / 1024);
}

/* A layout's bars of pictures, their size as their pictures': without w (or h) a bar takes its image's
 * size (or its bg_image's), and with them its pictures must be that size. 0, or -1 with why in msg
 * (the pictures can be read: picture_check has said so). */
static int bar_sizes(const char *dir, layout_t *l, char *msg, size_t cap)
{
    int W, H;
    layout_cell(l, &W, &H);
    for (int i = 0; i < l->n; i++) {
        layout_elem_t *e = &l->el[i];
        if (e->kind != LK_PROGRESS || (!e->bar_image && !e->bar_bg)) continue;
        int pw[2] = {0, 0}, ph[2] = {0, 0}, alpha;
        uint16_t at[2] = {e->bar_image, e->bar_bg};
        for (int k = 0; k < 2; k++)
            if (at[k] && theme_png(dir, l->pool + at[k], &pw[k], &ph[k], &alpha)) pw[k] = ph[k] = 0;
        int k0 = at[0] ? 0 : 1;                   /* (the picture it takes its size from) */
        if (e->w == LAYOUT_UNSET && !(e->x != LAYOUT_UNSET && e->right != LAYOUT_UNSET)) e->w = (int16_t)pw[k0];
        if (e->h == LAYOUT_UNSET && !(e->y != LAYOUT_UNSET && e->bottom != LAYOUT_UNSET)) e->h = (int16_t)ph[k0];
        int x, y, w, h;
        layout_place(e, W, H, pw[k0], ph[k0], &x, &y, &w, &h);
        for (int k = 0; k < 2; k++)
            if (at[k] && (pw[k] != w || ph[k] != h)) {
                snprintf(msg, cap, "line %d: [progress %s] %s %s is %d x %d, not the bar's %d x %d (without w and h, a bar is "
                         "its pictures' size)", e->line, e->id, k ? "bg_image" : "image", l->pool + at[k], pw[k], ph[k], w, h);
                return -1;
            }
    }
    return 0;
}

/* A layout's pictures, each as the player would have it (picture_check), then its bars of pictures
 * (bar_sizes). How many it names, in pics, each one's memory in cost (unless NULL); or -1 at the first
 * that can't be used, or a bar that isn't its pictures' size, with why in msg. */
static int pictures_pass(const char *dir, layout_t *l, const char **pics, long *cost, char *msg, size_t cap)
{
    int np = layout_pictures(l, pics, LAYOUT_PICTURE_REFS);   /* (every one: no layout names more) */
    for (int i = 0; i < np; i++) {
        int w = 0, h = 0, alpha = 0;
        picture_check(dir, pics[i], &w, &h, &alpha, msg, cap);
        if (msg[0]) return -1;
        /* (with transparency: RGB565A8; a refused one's size, up to 2^31 a
         * side from its header, not multiplied: it isn't counted) */
        if (cost) cost[i] = layout_picture_bytes(w, h, alpha);
    }
    return bar_sizes(dir, l, msg, cap) ? -1 : np;
}

static void warn(char *msg, size_t cap, int *n, const char *fmt, ...);

/* [icon_images]' pictures larger than their place: in a row, LAYOUT_ICON_IMAGE_W_MAX across and the row's height;
 * on Home's tiles, layout_tile_icon_room (less the name's line, which the player measures). Such a one is left out
 * where it doesn't fit, and Fathom's own icon shows. The number of warnings, a line each added to msg. */
static int icon_images_room(const char *dir, const layout_t *l, char *msg, size_t cap)
{
    int n = 0, W, H, rw, rh;
    layout_cell(l, &W, &H);
    if (l->list.tiles) rw = rh = layout_tile_icon_room(l);
    else { rw = LAYOUT_ICON_IMAGE_W_MAX; rh = H - l->list.gap; }
    for (int i = 0; i < LII_N; i++) {
        if (!l->icon_image[i]) continue;
        int w, h, alpha;
        if (theme_png(dir, layout_str(l, l->icon_image[i]), &w, &h, &alpha) || (w <= rw && h <= rh)) continue;
        if (l->list.tiles)
            warn(msg, cap, &n, "[icon_images] %s = %s is %d x %d: a tile's icon has %d px at most, less its name's line "
                 "(it is left out: Fathom's icon shows)", LAYOUT_ICON_IMAGES[i], layout_str(l, l->icon_image[i]), w, h, rw);
        else
            warn(msg, cap, &n, "[icon_images] %s = %s is %d x %d: a row's icon has %d x %d px at most (it is left out: Fathom's "
                 "icon shows)", LAYOUT_ICON_IMAGES[i], layout_str(l, l->icon_image[i]), w, h, rw, rh);
    }
    return n;
}

/* The heart Fathom's own Now Playing shows for a favourite: heart.png in the theme's folder (layout_builtin's) */
#define FATHOMS_HEART "heart.png"

static int layout_shows(const layout_t *l, const char *call, int src);

/* The header a theme's screens have: its header.layout's height, place and show, if that layout can be
 * used (read, and its pictures there and of the right size); else the standard one (Fathom's own header).
 * Read into l, which is read into again after. */
static layout_header_t theme_header(const char *dir, const char *prefix, layout_t *l)
{
    char path[1400], msg[256];
    const char *pics[LAYOUT_PICTURE_REFS];
    if (theme_file(dir, prefix, LAYOUT_HEADER, path, sizeof path) != 1 || layout_load_file(path, LAYOUT_HEADER, l, NULL, 0))
        return LAYOUT_HEADER_STD;
    if (pictures_pass(dir, l, pics, NULL, msg, sizeof msg) < 0) return LAYOUT_HEADER_STD;
    return l->header;
}

/* A theme that is one file (Fathom's own pixel-pastel.theme, beside the others in one folder):
 * its layouts are its own, named after it (pixel-pastel.nowplaying.layout); a folder's, as they are */
static void layout_prefix(const theme_t *t, char *prefix, size_t cap)
{
    size_t fl = strlen(t->file);
    prefix[0] = '\0';
    if (t->own[0]) snprintf(prefix, cap, "%s.", t->own);
    else if (fl > 6 && !strcmp(t->file + fl - 6, ".theme")) {
        const char *base = strrchr(t->file, '/');
        base = base ? base + 1 : t->file;
        int stem = (int)(strlen(base) - 6);
        if (stem > 0 && stem + 2 < (int)cap) snprintf(prefix, cap, "%.*s.", stem, base);
    }
}

int layout_theme_has_layouts(const theme_t *t)
{
    const char *dir = t ? theme_folder(t) : NULL;
    char prefix[sizeof ((layout_report_t *)0)->prefix], path[1400];
    if (!dir || !dir[0]) return 0;
    layout_prefix(t, prefix, sizeof prefix);
    for (int s = 0; s < LAYOUT_N; s++)
        if (theme_file(dir, prefix, s, path, sizeof path) == 1) return 1;
    return 0;
}

/* A warning of a layout that is used, found once the others are read (m, a line): its note if it has
 * none yet, and a line more among its warnings (warned, cap bytes) */
static void warn_used(layout_report_t *r, int s, char *warned, size_t cap, const char *m)
{
    if (r->status[s] == LAYOUT_OK) first_line(r->note[s], sizeof r->note[s], m);
    r->status[s] = LAYOUT_WARN;
    size_t len = strlen(warned);
    snprintf(warned + len, cap - len, "%s\n", m);
}

void layout_check_theme(const char *dir, const theme_t *t, layout_report_t *r, char *all, size_t allcap)
{
    memset(r, 0, sizeof *r);
    if (!t || !dir) return;                       /* (the theme is needed: its layouts are checked against it) */
    layout_prefix(t, r->prefix, sizeof r->prefix);
    if (all && allcap) all[0] = '\0';
    /* (a layout read, and the theme's pictures each counted once: about 6 KB more, on the heap while it is
     * checked, not kept for good) */
    struct {
        layout_t l;
        char seen[LAYOUT_PICTURES_MAX + 1][LAYOUT_PICTURE_NAME_MAX + 1];
        const char *pics[LAYOUT_PICTURE_REFS];
        long cost[LAYOUT_PICTURE_REFS];            /* (each of pics' memory: counted once its layout passes) */
        char warned[LAYOUT_N][2048];               /* (each layout's warnings: said once it is known to be used) */
    } *c = calloc(1, sizeof *c);                  /* (zeroed: layout_parse reads into c->l) */
    if (!c) return;
    layout_t *l = &c->l;
    char (*seen)[LAYOUT_PICTURE_NAME_MAX + 1] = c->seen;
    const char **pics = c->pics;
    /* (its own fonts, all its layouts': a size in a face each, as the player makes them) */
    int nseen = 0, sizes[LAYOUT_THEME_PX_SIZES_MAX + 1], nsizes = 0, heart = 0;
    int foot_h = 0;                                /* the footer's height (it comes before the lists) */
    int battery = 0;                               /* the footer or a list shows the battery (for a theme with no header) */
    /* the header first: the other screens' areas are what it leaves (their rows, tiles, what reaches outside) */
    const layout_header_t was = layout_header();
    layout_use_header(theme_header(dir, r->prefix, l));
    for (int s = 0; s < LAYOUT_N; s++) {
        char path[1400], msg[2048];
        int there = theme_file(dir, r->prefix, s, path, sizeof path);
        if (!there) continue;
        if (there < 0) {                           /* (a folder of that name: refused, as the checkers say) */
            report(r, s, LAYOUT_REFUSED, "can't be read: it isn't a file", all, allcap);
            continue;
        }
        if (layout_load_file(path, (layout_screen_t)s, l, msg, sizeof msg)) {
            report(r, s, LAYOUT_REFUSED, msg, all, allcap);
            continue;
        }
        r->status[s] = LAYOUT_OK;
        int np = pictures_pass(dir, l, pics, c->cost, msg, sizeof msg);
        if (np < 0) {                              /* (its pictures not counted: it isn't used) */
            report(r, s, LAYOUT_REFUSED, msg, all, allcap);
            continue;
        }
        for (int i = 0; i < np; i++) {
            int known = 0;
            for (int k = 0; k < nseen; k++) known |= !strcmp(seen[k], pics[i]);
            if (!known && nseen <= LAYOUT_PICTURES_MAX) {
                snprintf(seen[nseen++], sizeof seen[0], "%s", pics[i]);
                r->picture_bytes += c->cost[i];
            }
        }
        int mine[LAYOUT_FONT_KEYS_MAX], nm = layout_font_keys(l, t, mine, LAYOUT_FONT_KEYS_MAX);
        for (int i = 0; i < nm && i < LAYOUT_FONT_KEYS_MAX; i++) {
            int known = 0;
            for (int k = 0; k < nsizes && k <= LAYOUT_THEME_PX_SIZES_MAX; k++) known |= sizes[k] == mine[i];
            if (!known && nsizes <= LAYOUT_THEME_PX_SIZES_MAX) sizes[nsizes++] = mine[i];
        }
        int warned = layout_validate(l, t, msg, sizeof msg);
        if (layout_is_list((layout_screen_t)s)) {
            size_t len = strlen(msg);
            warned += icon_images_room(dir, l, msg + len, sizeof msg - len);
        }
        if (s == LAYOUT_FOOTER) foot_h = l->footer_h;
        if (s == LAYOUT_FOOTER || layout_is_list((layout_screen_t)s)) battery |= layout_shows(l, "{battery}", LSRC_BATTERY);
        /* a list under the footer: its rows leave it room ([list] bottom), or its lines go over the last row */
        if (layout_is_list((layout_screen_t)s) && foot_h && l->list.bottom < foot_h && !(s == LAYOUT_HOME && l->list.tiles)) {
            size_t len = strlen(msg);
            snprintf(msg + len, sizeof msg - len, "[list] bottom = %d: the footer is %d px high, over the last rows (bottom = %d)\n",
                     l->list.bottom, foot_h, foot_h);
            warned = 1;
        }
        if (warned) {
            report(r, s, LAYOUT_WARN, msg, NULL, 0);
            snprintf(c->warned[s], sizeof c->warned[s], "%s", msg);
        }
    }
    /* Now Playing Fathom's own (none of the theme's, or one refused): its heart is the theme's heart.png, if
     * it has one the player can use, from the same memory as the layouts' pictures (once: a layout may name it) */
    if (r->status[LAYOUT_NOWPLAYING] == LAYOUT_NONE || r->status[LAYOUT_NOWPLAYING] == LAYOUT_REFUSED) {
        int w = 0, h = 0, alpha = 0, known = 0;
        char msg[200];
        for (int k = 0; k < nseen; k++) known |= !strcmp(seen[k], FATHOMS_HEART);
        picture_check(dir, FATHOMS_HEART, &w, &h, &alpha, msg, sizeof msg);
        if (!known && !msg[0] && nseen <= LAYOUT_PICTURES_MAX) {
            snprintf(seen[nseen++], sizeof seen[0], "%s", FATHOMS_HEART);
            r->picture_bytes += layout_picture_bytes(w, h, alpha);
            heart = 1;
        }
    }
    layout_release(&c->l);
    if (r->picture_bytes > LAYOUT_PICTURE_BUDGET || nseen > LAYOUT_PICTURES_MAX || nsizes > LAYOUT_THEME_PX_SIZES_MAX) {
        /* too much for the player's memory, or more than it keeps: none of the theme's layouts is used */
        char msg[200];
        if (nsizes > LAYOUT_THEME_PX_SIZES_MAX)
            snprintf(msg, sizeof msg, "the theme's layouts use more than %d text sizes of their own (font = a number), all together "
                     "(a size in two faces is two)", LAYOUT_THEME_PX_SIZES_MAX);
        else if (nseen > LAYOUT_PICTURES_MAX)
            snprintf(msg, sizeof msg, "the theme names more than %d pictures%s", LAYOUT_PICTURES_MAX,
                     heart ? " (heart.png, Fathom's Now Playing's, among them)" : "");
        else
            snprintf(msg, sizeof msg, "the theme's pictures take %ld KB of memory, over %d KB%s", (r->picture_bytes + 1023) / 1024,
                     LAYOUT_PICTURE_BUDGET / 1024, heart ? " (heart.png, Fathom's Now Playing's, among them)" : "");
        for (int s = 0; s < LAYOUT_N; s++)
            if (r->status[s] != LAYOUT_NONE && r->status[s] != LAYOUT_REFUSED) report(r, s, LAYOUT_REFUSED, msg, all, allcap);
    } else if (foot_h && r->status[LAYOUT_LIST] == LAYOUT_NONE && r->status[LAYOUT_FOOTER] != LAYOUT_REFUSED) {
        warn_used(r, LAYOUT_FOOTER, c->warned[LAYOUT_FOOTER], sizeof c->warned[0],
                  "no list.layout: Fathom's own rows go under the footer (a list.layout with [list] bottom leaves it room)");
    }
    /* no header: what it showed of the battery, something on the lists should (the footer, or a list's own pictures) */
    if ((r->status[LAYOUT_HEADER] == LAYOUT_OK || r->status[LAYOUT_HEADER] == LAYOUT_WARN) && layout_header().off && !battery)
        warn_used(r, LAYOUT_HEADER, c->warned[LAYOUT_HEADER], sizeof c->warned[0],
                  "[screen] show = no: nothing on the lists shows the battery ({battery} in the footer, or a picture, "
                  "bar or dial with source = battery)");
    /* the warnings of the layouts that are used (a refused one's would be of nothing shown) */
    for (int s = 0; s < LAYOUT_N; s++)
        if (r->status[s] == LAYOUT_WARN) say(all, allcap, LAYOUT_FILES[s], c->warned[s]);
    /* the header its screens have: its own, if it is used (else Fathom's, the standard one) */
    r->header = r->status[LAYOUT_HEADER] == LAYOUT_OK || r->status[LAYOUT_HEADER] == LAYOUT_WARN ? layout_header() : LAYOUT_HEADER_STD;
    layout_use_header(was);
    free(c);
}

int layout_load_theme(const char *dir, layout_screen_t screen, const theme_t *t, layout_t *l)
{
    layout_report_t r;
    if (!dir || !dir[0]) return -1;
    layout_check_theme(dir, t, &r, NULL, 0);
    return layout_load_checked(dir, screen, &r, l);
}

int layout_load_checked(const char *dir, layout_screen_t screen, const layout_report_t *r, layout_t *l)
{
    char path[1400], err[256];
    if (!dir || !dir[0] || (r->status[screen] != LAYOUT_OK && r->status[screen] != LAYOUT_WARN)) return -1;
    snprintf(path, sizeof path, "%s/%s%s", dir, r->prefix, LAYOUT_FILES[screen]);
    /* (read for the theme's header, as it was checked: the player says the same one in use) */
    const layout_header_t was = layout_header();
    layout_use_header(r->header);
    int bad = layout_load_file(path, screen, l, err, sizeof err) || bar_sizes(dir, l, err, sizeof err);   /* (its bars of pictures: their size) */
    layout_use_header(was);
    if (bad) { layout_release(l); return -1; }
    return 0;
}

static void warn(char *msg, size_t cap, int *n, const char *fmt, ...)
{
    (*n)++;
    if (!msg || !cap) return;
    size_t len = strlen(msg);
    if (len + 2 >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg + len, cap - len - 1, fmt, ap);
    va_end(ap);
    len = strlen(msg);
    msg[len] = '\n';
    msg[len + 1] = '\0';
}

/* A text that makes this call ("{battery}"; not "{{battery}": the word itself after a brace, which
 * shows nothing of the battery) */
static int text_calls(const char *s, const char *call)
{
    size_t len = strlen(call);
    for (; *s; s++) {
        if (*s != '{') continue;
        if (s[1] == '{') { s++; continue; }
        if (!strncmp(s, call, len)) return 1;
    }
    return 0;
}

/* Something in the layout shows this value: a text with its call (or a state's text), a bar, a dial
 * or a picture that follows it */
static int layout_shows(const layout_t *l, const char *call, int src)
{
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        if (e->kind == LK_TEXT && text_calls(layout_str(l, e->text), call)) return 1;
        for (int s = 0; s < e->n_state; s++)
            if (e->state[s].prop == LP_TEXT && text_calls(layout_str(l, e->state[s].v), call)) return 1;
        if (layout_source(e) == src) return 1;
    }
    return 0;
}

/* A colour's contrast on a ground that may run from one colour to another (to set): the worse of its two ends */
static double contrast_on(uint32_t fg, layout_color_t bg, layout_color_t to, const theme_t *t)
{
    double a = theme_contrast(fg, layout_rgb(bg, t));
    if (!to.set) return a;
    double b = theme_contrast(fg, layout_rgb(to, t));
    return b < a ? b : a;
}

int layout_validate(const layout_t *l, const theme_t *t, char *msg, size_t cap)
{
    if (msg && cap) msg[0] = '\0';
    int n = 0, W, H;
    layout_cell(l, &W, &H);
    if (layout_is_list(l->screen)) {
        /* a list's own texts: their size, in rows that hold them, on what is behind them */
        int tiles = l->list.tiles, row_h = tiles ? H : H - l->list.gap;   /* (a tile's cell is the tile) */
        const struct { const char *key; uint8_t role; int px; } f[] = {{"font", l->list.font, l->list.font_px},
                                                                        {"value_font", l->list.value_font, l->list.value_font_px}};
        if (l->list.sel_size && !tiles) {          /* (the selected row's own size: a line a fifth taller than it) */
            if (l->list.sel_size < THEME_MIN_PX && !t->small_text)
                warn(msg, cap, &n, "[selection] size is %d px, under %d px", l->list.sel_size, THEME_MIN_PX);
            if (l->list.sel_size * 6 / 5 > row_h)
                warn(msg, cap, &n, "[selection] size is %d px, in rows of %d px (its line is cut)", l->list.sel_size, row_h);
        }
        if (l->list.face == LFACE_EXTRA && !t->font_file_extra[0])
            warn(msg, cap, &n, "[list] face = extra: the theme has no [font] extra (its own font is used)");
        for (int i = 0; i < 2; i++) {
            if (f[i].role != LFONT_PX) continue;
            if (f[i].px < THEME_MIN_PX && !t->small_text) warn(msg, cap, &n, "[list] %s is %d px, under %d px", f[i].key, f[i].px, THEME_MIN_PX);
            if (f[i].px > row_h) warn(msg, cap, &n, tiles ? "[list] %s is %d px, in tiles %d px high" : "[list] %s is %d px, in rows of %d px",
                                      f[i].key, f[i].px, row_h);
            /* a tile: its name's line (about 5/4 of its size), and an icon over it (the albums': a cover; no name, none) */
            else if (tiles && !i && !l->grid_no_name && row_h - 2 * LAYOUT_TILE_PAD - LAYOUT_TILE_SPACE - f[i].px * 5 / 4 < LAYOUT_TILE_ICON_MIN)
                warn(msg, cap, &n, "[list] font is %d px: tiles %d px high have no room for %s over the name (it shows alone)",
                     f[i].px, row_h, l->screen == LAYOUT_ALBUMS ? "a cover" : "an icon");
        }
        /* covers and numbers: Home has neither, Settings neither, artists no covers, Radio and Podcasts no
         * numbers; covers in rows too low for any */
        static const char *const whose[LAYOUT_N] = {[LAYOUT_HOME] = "Home's rows", [LAYOUT_SETTINGS] = "Settings' rows",
                                                    [LAYOUT_ARTISTS] = "lists of artists", [LAYOUT_STATIONS] = "Radio's and Podcasts' rows"};
        if (!has_covers(l->screen) && l->list.cover) warn(msg, cap, &n, "[list] cover: %s have no covers", whose[l->screen]);
        if (!has_numbers(l->screen) && l->list.number) warn(msg, cap, &n, "[list] number: %s are not numbered", whose[l->screen]);
        if (tiles && l->screen == LAYOUT_ALBUMS && l->list.cover)   /* (the albums' grid: its covers are its tiles') */
            warn(msg, cap, &n, "[list] cover = %d: the grid's covers are as large as its tiles hold (cover is the rows')", l->list.cover);
        else if (has_covers(l->screen) && l->list.cover && !layout_cover_px(l->list.cover, row_h))
            warn(msg, cap, &n, "[list] cover = %d: rows of %d px are too low for covers (%d px at least)", l->list.cover, row_h,
                 l->list.cover < LAYOUT_COVER_MIN + 2 ? l->list.cover : LAYOUT_COVER_MIN + 2);
        if (!l->image) {
            const struct { const char *key; layout_color_t c; } c[] = {{"color", l->list.color}, {"value_color", l->list.value_color},
                                                                      {"icon_color", l->list.icon_color}, {"mark_color", l->list.mark_color},
                                                                      {"artist_color", l->list.artist_color}};
            /* (the artist after a name: its own colour when that is what's drawn, said or the theme's artist) */
            for (int i = 0; i < 4 + (l->list.artist_said || !l->list.value_said); i++) {
                double r = contrast_on(layout_rgb(c[i].c, t), l->bg, l->bg_to, t);
                if (r < 4.5) warn(msg, cap, &n, "[list] %s on the list's background: %.1f < 4.5", c[i].key, r);
            }
            /* ...and in a row's states (a selected row's text is selected_color: measured below) */
            for (int s = 0; s < l->list.n_state; s++) {
                const layout_cond_t on = l->list.state[s].on;
                if (on.flag == LF_selected && !on.neg) continue;
                double r = contrast_on(layout_rgb(l->list.state[s].color, t), l->bg, l->bg_to, t);
                if (r < 4.5) warn(msg, cap, &n, "[list] %s.%s%s on the list's background: %.1f < 4.5",
                                  c[l->list.state[s].which].key, on.neg ? "!" : "", LAYOUT_FLAGS[on.flag], r);
            }
        }
        /* [icon_images]: a name that isn't one of Fathom's icons (a newer Fathom's, or a slip) */
        for (int i = 0; i < l->n_icon_unknown && i < LAYOUT_ICON_UNKNOWN_MAX; i++)
            warn(msg, cap, &n, "[icon_images] %s: not an icon (the icons: %s)", layout_str(l, l->icon_unknown[i]),
                 layout_words(LAYOUT_ICON_IMAGES, LII_N));
        if (l->n_icon_unknown > LAYOUT_ICON_UNKNOWN_MAX)
            warn(msg, cap, &n, "[icon_images]: %d more names that aren't icons", l->n_icon_unknown - LAYOUT_ICON_UNKNOWN_MAX);
        /* rows too narrow to read (margins that leave a pane its room) */
        int rows_w = LAYOUT_SCREEN_W - l->list.margin_l - l->list.margin_r;
        if (rows_w < LAYOUT_ROWS_W_READ)
            warn(msg, cap, &n, "[list] margin_left and margin_right leave %d px between them (%d at least, to read the rows)",
                 rows_w, LAYOUT_ROWS_W_READ);
        /* [pane]: on the screen, beside the rows (not over them, nor the footer's room), its picture's size, its name */
        if (l->pane.on) {
            const int H2 = layout_area_h(), px = l->pane.x, py = l->pane.y, pw = l->pane.w, ph = l->pane.h;
            if (px + pw > LAYOUT_SCREEN_W || py + ph > H2)
                warn(msg, cap, &n, "[pane] reaches outside Home's %d x %d", LAYOUT_SCREEN_W, H2);
            if (px < LAYOUT_SCREEN_W - l->list.margin_r && px + pw > l->list.margin_l)
                warn(msg, cap, &n, "[pane] is over the rows (from %d to %d px across): give it margin_left or margin_right",
                     l->list.margin_l, LAYOUT_SCREEN_W - l->list.margin_r);
            if (l->list.bottom && py + ph > H2 - l->list.bottom)
                warn(msg, cap, &n, "[pane] reaches into [list] bottom's room (the footer's lines)");
            if (l->pane.size && layout_pane_size(l, 0) < l->pane.size)
                warn(msg, cap, &n, "[pane] size = %d: it holds a picture of %d px (drawn so)", l->pane.size, layout_pane_size(l, 0));
            if (l->pane.name && l->pane.font == LFONT_PX && l->pane.font_px < THEME_MIN_PX && !t->small_text)
                warn(msg, cap, &n, "[pane] font is %d px, under %d px", l->pane.font_px, THEME_MIN_PX);
            if (l->pane.name && (l->pane.bg.set || !l->image)) {
                double r = theme_contrast(layout_rgb(l->pane.color, t), layout_rgb(l->pane.bg.set ? l->pane.bg : l->bg, t));
                if (r < 4.5) warn(msg, cap, &n, "[pane] color on %s: %.1f < 4.5", l->pane.bg.set ? "its bg" : "the list's background", r);
            }
        }
        /* a row's state "selected" for a list's colour: the selected row's words are selected_color (it was
         * accepted and never drawn) */
        for (int s = 0; s < l->list.n_state; s++)
            if (l->list.state[s].on.flag == LF_selected && !l->list.state[s].on.neg) {
                static const char *const key[LLC_N] = {"color", "value_color", "icon_color", "mark_color"};
                warn(msg, cap, &n, "[list] %s.selected: the selected row is drawn in selected_color: give that instead",
                     key[l->list.state[s].which]);
            }
        /* (a selection that is a line, an outline, an underline or lines: its text is on the list's background) */
        int line = l->list.sel_style == LSEL_OUTLINE || l->list.sel_style == LSEL_UNDERLINE || l->list.sel_style == LSEL_LINES ||
                   l->list.sel_style == LSEL_NONE;
        /* bold needs a heavier cut of the font: a theme's own font without [font] file_title, or a
         * family that has one weight (VT323, Ark Pixel, Galmuri), draws it as it is */
        if (l->list.sel_bold && t && !theme_has_bold(t))
            warn(msg, cap, &n, "[selection] bold: the theme's font has no heavier weight ([font] file_title): drawn as it is");
        if (!l->list.sel_image && !(line && l->image)) {
            double r = line ? contrast_on(layout_rgb(l->list.selected_color, t), l->bg, l->bg_to, t)
                            : contrast_on(layout_rgb(l->list.selected_color, t), l->list.sel_bg, l->list.sel_bg_to, t);
            if (r < 7.0) warn(msg, cap, &n, line ? "[list] selected_color on the list's background (the selection is a line): %.1f < 7.0"
                                               : "[list] selected_color on the selection: %.1f < 7.0", r);
        }
    }
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        char what[64];
        snprintf(what, sizeof what, "[%s %s]", LAYOUT_KINDS[e->kind], e->id);
        int x, y, w, h;
        layout_place(e, W, H, 0, 0, &x, &y, &w, &h);
        if (x < 0 || y < 0 || x + w > W || y + h > H)
            warn(msg, cap, &n, "%s reaches outside the %s %d x %d", what,
                 l->list.tiles ? "tile's" : layout_is_list(l->screen) ? "row's" : "screen's", W, H);
        if (!LAYOUT_HAS_FONT(e)) continue;
        if (e->font == LFONT_PX && e->font_px < THEME_MIN_PX && !t->small_text)   /* ([font] small = yes: chosen) */
            warn(msg, cap, &n, "%s text is %d px, under %d px", what, e->font_px, THEME_MIN_PX);
        if (e->face == LFACE_EXTRA && !t->font_file_extra[0])
            warn(msg, cap, &n, "%s face = extra: the theme has no [font] extra (its own font is used)", what);
        if (e->kind != LK_TEXT) continue;          /* (a bar in characters: its colours are a bar's) */
        /* its colour on what is behind it: its own bg, or the screen's (a picture there: not measured) */
        /* (or the cover blurred, a backdrop's: it changes with the cover, and is darkened to be read on) */
        if (!e->bg.set && (l->image || first_kind(l, LK_BACKDROP, l->n) >= 0)) continue;
        /* (a ground that runs from one colour to another: the worse of its ends) */
        layout_color_t under = e->bg.set ? e->bg : l->bg.set ? l->bg : (layout_color_t){1, LCOL_BG, 0};
        layout_color_t to = e->bg.set ? e->bg_to : l->bg.set ? l->bg_to : (layout_color_t){0, 0, 0};
        /* (the cover's colours: they change with the cover, and art_text is made to be read on art) */
        int art = LCOL_IS_ART(under.role) || (to.set && LCOL_IS_ART(to.role));
        double c = contrast_on(layout_rgb(e->color, t), under, to, t);
        if (!art && !LCOL_IS_ART(e->color.role) && c < 4.5) warn(msg, cap, &n, "%s text on what is behind it: %.1f < 4.5", what, c);
        for (int s = 0; s < e->n_state && !art; s++) {
            if (e->state[s].prop != LP_COLOR || LCOL_IS_ART(e->state[s].color.role)) continue;
            c = contrast_on(layout_rgb(e->state[s].color, t), under, to, t);
            if (c < 4.5) warn(msg, cap, &n, "%s text while %s%s: %.1f < 4.5", what, e->state[s].on.neg ? "not " : "",
                              LAYOUT_FLAGS[e->state[s].on.flag], c);
        }
    }
    /* what the header (or the pop-up) showed: something on a Now Playing without it should */
    if (l->screen == LAYOUT_NOWPLAYING && l->no_header && !layout_shows(l, "{battery}", LSRC_BATTERY))
        warn(msg, cap, &n, "[screen] header = hide: nothing on Now Playing shows the battery ({battery}, or a bar or dial with source = battery)");
    if (l->screen == LAYOUT_NOWPLAYING && l->own_volume && !layout_shows(l, "{volume}", LSRC_VOLUME)
        && !layout_shows(l, "{volume_db}", LSRC_VOLUME))
        warn(msg, cap, &n, "[screen] volume = layout: nothing on Now Playing shows the volume ({volume}, {volume_db}, or a picture, bar or dial with source = volume)");
    return n;
}

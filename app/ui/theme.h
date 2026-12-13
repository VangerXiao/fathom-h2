/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Theme files (THEMES.md): parsing and legibility validation. */
#ifndef FATHOM_THEME_H
#define FATHOM_THEME_H

#include <stddef.h>
#include <stdint.h>

typedef enum { THEME_CORNER_ROUND, THEME_CORNER_STEPPED, THEME_CORNER_SQUARE } theme_corner_t;

typedef enum { THEME_OK, THEME_WARN, THEME_ERROR } theme_status_t;
enum { THEME_POPUP_BOTTOM, THEME_POPUP_MIDDLE, THEME_POPUP_TOP };
#define THEME_POPUP_PILL (-2)
extern const char *const THEME_COLOR_NAMES[16];   /* [color]'s, in theme_t's order: bg, surface ... chip_fg */

/* Pixel sizes of the five text roles. */
enum { THEME_PX_META, THEME_PX_BODY, THEME_PX_SUB, THEME_PX_TITLE, THEME_PX_HEAD, THEME_PX_N };
#define THEME_MIN_PX 15
#define THEME_FORMAT 1        /* the format this Fathom reads ([theme] format) */

/* Header icons a theme may replace with its own 16x16 PNGs ([icons] section). */
enum { THEME_ICON_PLAY, THEME_ICON_PAUSE, THEME_ICON_SHUFFLE, THEME_ICON_REPEAT, THEME_ICON_REPEAT_ONE,
       THEME_ICON_CHARGE, THEME_ICON_STOP, THEME_ICON_BLUETOOTH, THEME_ICON_WIFI, THEME_ICON_N };
#define THEME_ICON_PX 16
extern const char *const THEME_ICON_KEYS[THEME_ICON_N];

/* The most a theme's files may be: its own font (read whole at every start to check its letters,
 * and kept once the theme is shown; Fathom's are 50 to 160 KB), and an icon (16 x 16 pixels: any
 * real one is far under this) */
#define THEME_FONT_FILE_MAX (2 * 1024 * 1024)
#define THEME_ICON_FILE_MAX (64 * 1024)

typedef struct {
    char name[48];
    char author[48];
    char licence[48];
    int  format;            /* [theme] format (THEME_FORMAT; another is refused); unknown keys warn, so a
                             * newer key still loads */
    int  dark;

    /* colours as 0xRRGGBB */
    uint32_t bg, surface, text, text_muted, select_bg, select_fg;
    uint32_t signal, info, mode, battery, warning, danger;
    uint32_t artist, album, chip_bg, chip_fg;   /* Now Playing (optional; defaults from the others) */

    char font[24];          /* built-in family: "atkinson" | "arkpixel" | "galmuri" | "vt323" */
    char font_file[96];     /* or the theme's own font, relative to `dir` ([font] file) */
    char font_file_title[96];   /* optional heavier cut for titles and the header ([font] file_title) */
    char font_file_extra[96];   /* optional other font for layouts' texts that ask for it ([font] extra; face = extra) */
    int  font_px[THEME_PX_N];   /* [font] meta/body/sub/title/head pixel sizes; 0 = the family's default */
    int  small_text;            /* [font] small = yes: text under THEME_MIN_PX is the theme's choice (no warning) */
    char icon[THEME_ICON_N][96];   /* [icons] PNG files, relative to `dir`; "" = the built-in symbol */

    int  selection_bar;     /* 0 = pill, 1 = full-width bar */
    theme_corner_t corner;
    int  radius;
    int  shadow_hard;
    int  progress_segments;
    int  cursor_arrow;
    int  playing_equalizer;
    int  motion_stepped;
    int  icons_pixel;       /* Home's and the radio's icons drawn on the pixel grid (Pixel Pastel's) */
    /* [popup]: the toasts, the helps and the volume and brightness bar. Its colours: has_*
     * 0 = Fathom's (surface, text, signal); role >= 0 = that [color] (THEME_COLOR_NAMES), else rgb */
    struct {
        int any;                                   /* the file has the section (written back by theme_format) */
        int has_bg, has_color, has_border_color;
        int role_bg, role_color, role_border_color;
        uint32_t bg, color, border_color;
        /* (the volume and brightness bar's: its lit part, Fathom's signal, and its track, Fathom's bg) */
        int has_bar_color, has_bar_bg;
        int role_bar_color, role_bar_bg;
        uint32_t bar_color, bar_bg;
        int border;                                /* px, 0 to 6 (2) */
        int radius;                                /* px 0 to 40, THEME_POPUP_PILL, or -1: [shape] radius */
        int pad;                                   /* px at its sides, 0 to 24 (14) */
        int font_px;                               /* its text's size, 8 to 40 (0: Fathom's) */
        int face;                                  /* 0 the theme's font, 1 its [font] extra */
        int place;                                 /* THEME_POPUP_BOTTOM, _MIDDLE, _TOP */
    } popup;

    /* [covers]: with style = dither, every cover and picture (albums', shows', stations') is
     * drawn in two colours, in dots, made as it is shown (nothing is kept on the card).
     * light and dark: a role's place in THEME_COLOR_NAMES + 1 (0: an rgb, if has_*) */
    struct {
        int any;                                   /* the file has the section (written back by theme_format) */
        int dither;                                /* style = dither (plain: as they are) */
        int dot;                                   /* a dot's side, px: 1 to 4 (0: not said, 1) */
        int tones;                                 /* how many tones a picture is cut down to, 2 to 6: plain dark, a few
                                                    * sparse, even patterns of dots, plain light (0: not said, every
                                                    * tone the pattern has, a smooth picture) */
        int has_light, has_dark, role_light, role_dark;
        uint32_t light, dark;                      /* (see theme_cover_inks for the ones not said) */
    } covers;

    /* set by whoever loads it */
    char dir[256];          /* the theme's folder (its fonts are relative to it); "" = built in */
    char file[128];         /* its file, relative to the card's themes folder ("Name.theme",
                             * "Name/theme.ini"); "" = built in */
    int  builtin;           /* one of Fathom's own (fathom/assets/themes): a file, or a folder
                             * there (`dir`) with its layouts and pictures; never edited or deleted */
    char own[32];           /* one of Fathom's own that is a file: its name ("pixel-pastel"). Its `dir` is
                             * fathom/assets/themes, where its pictures are and its layouts, named after it
                             * (pixel-pastel.nowplaying.layout) */
    theme_status_t status;  /* loads fine / loads with a legibility warning / can't be used */
    char note[160];         /* the first warning or the error, for the theme list */
    int  unknown_keys;      /* keys this firmware doesn't know (ignored) */
    char preview[96];       /* [theme] preview: a picture of the theme (PNG, relative to `dir`) the theme list shows
                             * while its row is selected; "" = none */
} theme_t;

/* A theme that is a folder of its own (NAME/theme.ini, on the card or one of
 * Fathom's own): the folder, where its layouts and pictures are; NULL for a
 * NAME.theme file. */
const char *theme_folder(const theme_t *t);
/* A built-in pixel family (Ark Pixel, Galmuri): one weight, crisp at whole steps, Home's icons
 * on the pixel grid by default */
int theme_pixel_family(const char *family);
/* The theme's font has a heavier cut, for bold: its own font's [font] file_title, or a built-in family
 * of two weights (VT323, Ark Pixel and Galmuri have one: bold is drawn as it is) */
int theme_has_bold(const theme_t *t);

/* [covers] style = dither: 1, and the two colours its pictures are drawn in (a picture's bright
 * parts in *light, its dark ones in *dark): those the theme says, else the lighter and the darker
 * of its text and bg; and a dot's side in px. 0: covers are drawn as they are. */
int theme_cover_inks(const theme_t *t, uint32_t *light, uint32_t *dark, int *dot);

/* Parse theme text. Returns 0 on success; on error writes a message to err. */
int theme_parse(const char *text, theme_t *t, char *err, size_t errcap);
/* A [color] by its place in THEME_COLOR_NAMES (0: none such) */
uint32_t theme_color(const theme_t *t, int role);
int theme_load_file(const char *path, theme_t *t, char *err, size_t errcap);

/* A file a theme names (a font, an icon, a layout's picture), as it names it: 0 if it may be one;
 * THEME_PATH_OUTSIDE if it isn't inside the theme's folder (from the top, or a ".." in it);
 * THEME_PATH_SEPARATOR if it has a "\" or ":" ("img\wood.png", "C:a.png": "/" between folders) */
enum { THEME_PATH_OK, THEME_PATH_OUTSIDE, THEME_PATH_SEPARATOR };
int theme_path_check(const char *name);
/* What the readers of a theme's files share (theme.ini's here, a layout's in layout_parse.c): s without the
 * spaces at its ends (cut in place, where its first word starts); v's place among the n words opts
 * (-1: not one of them); and a colour written #RRGGBB into *out (0; or -1 and *out as it was) */
char *theme_trim(char *s);
int theme_pick(const char *v, const char *const *opts, int n);
int theme_hex_color(const char *v, uint32_t *out);

/* A font file of a theme's (path: where it is; name: as theme.ini names it), checked as the
 * player uses it: a file of 1 byte to THEME_FONT_FILE_MAX with a table of characters it can read
 * (TrueType or OpenType). 0 if it can be used, its characters in *cov unless cov is NULL (to
 * font_cov_free); else -1, and in msg why. */
struct font_cov;
int theme_font_file(const char *path, const char *name, struct font_cov **cov, char *msg, size_t cap);
/* An icon's file: a PNG of 1 byte to THEME_ICON_FILE_MAX. 0 and its size in *w, *h (from its
 * header); else -1, and in msg why. */
int theme_icon_file(const char *path, const char *name, int *w, int *h, char *msg, size_t cap);
/* [theme] preview's file: a PNG of 1 byte to THEME_PREVIEW_FILE_MAX, THEME_PREVIEW_W x THEME_PREVIEW_H at most.
 * 0 and its size in *w, *h; else -1, and in msg why (a warning: the theme list shows no preview of it). */
#define THEME_PREVIEW_W 160
#define THEME_PREVIEW_H 120
#define THEME_PREVIEW_FILE_MAX (128 * 1024)
int theme_preview_file(const char *path, const char *name, int *w, int *h, char *msg, size_t cap);

/* Legibility rules: contrast measured after RGB565 quantization, text sizes, and
 * (for themes without their own font file) a vetted built-in family.
 * Returns the number of failures; each one is described in err (newline separated). */
int theme_validate(const theme_t *t, char *err, size_t errcap);

/* The theme as a file theme_parse reads back the same (every key written out).
 * Returns the length, or -1 if it doesn't fit in cap. */
int theme_format(const theme_t *t, char *out, size_t cap);

/* Colours as hue (0..359), saturation and lightness (0..100), and back. */
void theme_to_hsl(uint32_t rgb, int *h, int *s, int *l);
uint32_t theme_from_hsl(int h, int s, int l);

/* The colour c, made lighter or darker (away from bg) until it reads at min
 * contrast on bg, keeping its hue; c itself if it already does. */
uint32_t theme_fit(uint32_t c, uint32_t bg, double min);

/* Made from a few choices (the theme editor): dark or light, and an accent hue
 * and saturation. theme_make sets every colour from them; theme_accent only
 * the selection, its text, signal and mode, against the theme's own bg. */
void theme_make(theme_t *t, int dark, int hue, int sat);
void theme_accent(theme_t *t, int hue, int sat);

/* The colour of a key's name in a hint ("Play: 7 days"): the theme's accent (signal),
 * or its text colour where the accent wouldn't read on the background. */
uint32_t theme_key_color(const theme_t *t);
/* ...and whether that colour reads on another ground (a popup's, a highlighted row's):
 * where it doesn't, the name is in the text's own colour there. */
int theme_key_reads(const theme_t *t, uint32_t ground);
/* WCAG contrast ratio between two colours after RGB565 quantization. */
double theme_contrast(uint32_t a, uint32_t b);
/* Colour as the panel shows it (RGB565 expanded back to 8 bits per channel). */
uint32_t theme_rgb565(uint32_t rgb);

#endif

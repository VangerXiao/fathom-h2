/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * make-logo: draw Fathom's boot screen (320x240): a drop falling into four
 * rings of ripples, and FATHOM below it, in Pixel Pastel's lavenders.
 *
 *   make-logo FONT.ttf OUT.png [CARD-OUT.h [HAT-OUT.png]]
 *
 * OUT.png (assets/logo.png) is the bootloader's boot logo (png2rle.py, while
 * building the bootloader) and README's. It keeps to 224 colours, the most the
 * kernel's logo format took when the kernel drew it (every edge is one of 16
 * blends of its colour with the background). FONT is Atkinson Hyperlegible
 * Next Medium, as in the UI. The PNG is checked in; run this again only to
 * change the design.
 *
 * CARD-OUT.h (device/card_out.h, checked in too) is the screen fathom-cardout
 * shows while the microSD card is out: the player and its fonts are on the
 * card, so it's a picture, kept in the RAM disk. Each element is one colour
 * over the background, so a pixel is just its coverage (0-15), and runs of
 * those take about half the bytes png2rle.py's (count, colour) pairs would.
 *
 * HAT-OUT.png (assets/logo-hat.png, checked in) is the same picture with
 * a small Christmas hat on the drop: the player shows it while it starts from
 * December 1 to January 6 (the card's fathom/assets/logo-hat.png, beside the
 * plain logo.png; see post-image.sh and device/main.c). The bootloader keeps the
 * plain logo.png: it's part of the bootloader's id, and a new id would offer
 * every H2 a bootloader update for a hat.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype_htcw.h"

#define W 320
#define H 240
#define SS 4                 /* supersamples per axis */
#define LEVELS 15            /* edge blends: coverage in 1/15 steps */

static const uint32_t BG = 0x17142A;
static uint8_t g_rgb[H][W][3];
/* card-out: coverage 0..LEVELS and the one colour drawn in each row */
static uint8_t g_lvl[H][W];
static uint32_t g_row_rgb[H];
static int g_levels, g_clash, g_wide;

/* Blend `rgb` over the picture with coverage cov[y][x] (0..1), quantised. */
static void paint(float cov[H][W], uint32_t rgb)
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            float a = roundf(cov[y][x] * LEVELS) / LEVELS;
            if (a <= 0) continue;
            if (g_levels) {
                if (g_row_rgb[y] && g_row_rgb[y] != rgb) g_clash = 1;
                g_row_rgb[y] = rgb;
                int l = (int)lroundf(a * LEVELS);
                if (l > g_lvl[y][x]) g_lvl[y][x] = (uint8_t)l;
            }
            for (int c = 0; c < 3; c++) {
                float fg = (float)((rgb >> (16 - 8 * c)) & 0xFF);
                g_rgb[y][x][c] = (uint8_t)lroundf(g_rgb[y][x][c] * (1 - a) + fg * a);
            }
        }
}

static float g_cov[H][W];

/* An elliptical ring: centre, radii, stroke width (approximate distance). */
static void ring(float cx, float cy, float rx, float ry, float sw, uint32_t rgb)
{
    memset(g_cov, 0, sizeof g_cov);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int in = 0;
            for (int sy = 0; sy < SS; sy++)
                for (int sx = 0; sx < SS; sx++) {
                    float px = x + (sx + 0.5f) / SS - cx, py = y + (sy + 0.5f) / SS - cy;
                    float f = px * px / (rx * rx) + py * py / (ry * ry) - 1;
                    float gx = 2 * px / (rx * rx), gy = 2 * py / (ry * ry);
                    float g = sqrtf(gx * gx + gy * gy);
                    if (g > 0 && fabsf(f / g) <= sw / 2) in++;
                }
            g_cov[y][x] = (float)in / (SS * SS);
        }
    paint(g_cov, rgb);
}

/* The drop: two cubic curves from the tip, round at the bottom. */
static void drop(uint32_t rgb)
{
    float pt[2][4][2] = {{{160, 30}, {170, 46}, {172, 56}, {160, 64}},
                         {{160, 64}, {148, 56}, {150, 46}, {160, 30}}};
    float poly[129][2];
    int n = 0;
    for (int c = 0; c < 2; c++)
        for (int i = 0; i < 64; i++) {
            float t = i / 64.0f, u = 1 - t;
            for (int k = 0; k < 2; k++)
                poly[n][k] = u * u * u * pt[c][0][k] + 3 * u * u * t * pt[c][1][k] +
                             3 * u * t * t * pt[c][2][k] + t * t * t * pt[c][3][k];
            n++;
        }
    memset(g_cov, 0, sizeof g_cov);
    for (int y = 20; y < 80; y++)
        for (int x = 130; x < 190; x++) {
            int in = 0;
            for (int sy = 0; sy < SS; sy++)
                for (int sx = 0; sx < SS; sx++) {
                    float px = x + (sx + 0.5f) / SS, py = y + (sy + 0.5f) / SS;
                    int odd = 0;
                    for (int i = 0, j = n - 1; i < n; j = i++)
                        if ((poly[i][1] > py) != (poly[j][1] > py) &&
                            px < (poly[j][0] - poly[i][0]) * (py - poly[i][1]) / (poly[j][1] - poly[i][1]) + poly[i][0])
                            odd = !odd;
                    in += odd;
                }
            g_cov[y][x] = (float)in / (SS * SS);
        }
    paint(g_cov, rgb);
}

/* A closed outline of cubic curves: start x y, then (c1 c2 end) per curve. */
static void outline(const float *p, int curves, uint32_t rgb)
{
    float poly[8 * 32][2];
    int n = 0;
    for (int c = 0; c < curves; c++) {
        const float *q = p + c * 6 - 2;    /* q[0..1] the curve's start */
        for (int i = 0; i < 32; i++) {
            float t = i / 32.0f, u = 1 - t;
            for (int k = 0; k < 2; k++)
                poly[n][k] = u * u * u * q[k] + 3 * u * u * t * q[2 + k] + 3 * u * t * t * q[4 + k] + t * t * t * q[6 + k];
            n++;
        }
    }
    memset(g_cov, 0, sizeof g_cov);
    for (int y = 0; y < 60; y++)
        for (int x = 130; x < 190; x++) {
            int in = 0;
            for (int sy = 0; sy < SS; sy++)
                for (int sx = 0; sx < SS; sx++) {
                    float px = x + (sx + 0.5f) / SS, py = y + (sy + 0.5f) / SS;
                    int odd = 0;
                    for (int i = 0, j = n - 1; i < n; j = i++)
                        if ((poly[i][1] > py) != (poly[j][1] > py) &&
                            px < (poly[j][0] - poly[i][0]) * (py - poly[i][1]) / (poly[j][1] - poly[i][1]) + poly[i][0])
                            odd = !odd;
                    in += odd;
                }
            g_cov[y][x] = (float)in / (SS * SS);
        }
    paint(g_cov, rgb);
}

/* A stroke with round ends from (x0, y0) to (x1, y1), `w` wide; w = 0 and
 * x0 = x1, y0 = y1 make it a dot of radius r. */
static void stroke(float x0, float y0, float x1, float y1, float r, uint32_t rgb)
{
    float vx = x1 - x0, vy = y1 - y0, l2 = vx * vx + vy * vy;
    memset(g_cov, 0, sizeof g_cov);
    for (int y = 0; y < 60; y++)
        for (int x = 130; x < 190; x++) {
            int in = 0;
            for (int sy = 0; sy < SS; sy++)
                for (int sx = 0; sx < SS; sx++) {
                    float px = x + (sx + 0.5f) / SS - x0, py = y + (sy + 0.5f) / SS - y0;
                    float t = l2 > 0 ? (px * vx + py * vy) / l2 : 0;
                    t = t < 0 ? 0 : t > 1 ? 1 : t;
                    float dx = px - t * vx, dy = py - t * vy;
                    in += dx * dx + dy * dy <= r * r;
                }
            g_cov[y][x] = (float)in / (SS * SS);
        }
    paint(g_cov, rgb);
}

/* The Christmas hat on the drop's tip: a red cone leaning a little right, a
 * white band where it sits on the drop, a pompom at its point. */
static void hat(void)
{
    static const float cone[] = {154.6f, 33.75f,
                                 155.5f, 27.9f, 158.2f, 23.4f, 163.15f, 19.8f,
                                 164.5f, 24.3f, 165.85f, 28.8f, 166.3f, 33.3f,
                                 166.3f, 33.3f, 154.6f, 33.75f, 154.6f, 33.75f};
    outline(cone + 2, 3, 0xD8414F);
    stroke(154.15f, 34.65f, 166.3f, 33.75f, 2.25f, 0xF1EDFF);
    stroke(163.6f, 19.35f, 163.6f, 19.35f, 2.52f, 0xF1EDFF);
}

/* Text centred on x = 160 with its baseline at `base`, `px` per em, extra `spacing`. */
static int text(const char *font_path, const char *s, float px, float spacing, float base, uint32_t rgb)
{
    FILE *f = fopen(font_path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    unsigned char *data = malloc((size_t)n);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) { fclose(f); return -1; }
    fclose(f);
    stbtt_fontinfo info;
    if (!stbtt_InitFont(&info, data, 0)) return -1;
    float scale = stbtt_ScaleForMappingEmToPixels(&info, px);

    float width = 0;                       /* advance of the whole string */
    for (const char *c = s; *c; c++) {
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&info, *c, &adv, &lsb);
        width += adv * scale + (c[1] ? spacing + stbtt_GetCodepointKernAdvance(&info, c[0], c[1]) * scale : 0);
    }
    memset(g_cov, 0, sizeof g_cov);
    g_wide = width > W - 8;
    float x = 160 - width / 2;
    for (const char *c = s; *c; c++) {
        int adv, lsb, x0, y0, x1, y1;
        stbtt_GetCodepointHMetrics(&info, *c, &adv, &lsb);
        float fx = x - floorf(x);
        stbtt_GetCodepointBitmapBoxSubpixel(&info, *c, scale, scale, fx, 0, &x0, &y0, &x1, &y1);
        int gw = x1 - x0, gh = y1 - y0;
        unsigned char *bm = calloc((size_t)(gw * gh) + 1, 1);
        stbtt_MakeCodepointBitmapSubpixel(&info, bm, gw, gh, gw, scale, scale, fx, 0, *c);
        for (int j = 0; j < gh; j++)
            for (int i = 0; i < gw; i++) {
                int X = (int)floorf(x) + x0 + i, Y = (int)base + y0 + j;
                if (X >= 0 && X < W && Y >= 0 && Y < H) g_cov[Y][X] = fmaxf(g_cov[Y][X], bm[j * gw + i] / 255.0f);
            }
        free(bm);
        x += adv * scale + (c[1] ? spacing + stbtt_GetCodepointKernAdvance(&info, c[0], c[1]) * scale : 0);
    }
    free(data);
    paint(g_cov, rgb);
    return 0;
}

static void be32(unsigned char *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static int chunk(FILE *f, const char *type, const unsigned char *d, uint32_t n)
{
    unsigned char b[4];
    be32(b, n);
    fwrite(b, 1, 4, f);
    fwrite(type, 1, 4, f);
    if (n) fwrite(d, 1, n, f);
    uLong crc = crc32(crc32(0, (const Bytef *)type, 4), d, n);
    be32(b, (uint32_t)crc);
    return fwrite(b, 1, 4, f) == 4 ? 0 : -1;
}

static int write_png(const char *path)
{
    static unsigned char raw[H * (1 + W * 3)];
    for (int y = 0; y < H; y++) {
        raw[y * (1 + W * 3)] = 0;          /* filter: none */
        memcpy(raw + y * (1 + W * 3) + 1, g_rgb[y], W * 3);
    }
    uLongf zn = compressBound(sizeof raw);
    unsigned char *z = malloc(zn);
    if (!z || compress2(z, &zn, raw, sizeof raw, 9) != Z_OK) return -1;
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    unsigned char ihdr[13] = {0};
    be32(ihdr, W);
    be32(ihdr + 4, H);
    ihdr[8] = 8;                           /* 8 bits, RGB */
    ihdr[9] = 2;
    fwrite(sig, 1, 8, f);
    int bad = chunk(f, "IHDR", ihdr, 13) || chunk(f, "IDAT", z, (uint32_t)zn) || chunk(f, "IEND", NULL, 0);
    free(z);
    return fclose(f) || bad ? -1 : 0;
}

/* The card-out screens: the drop alone, and what to do. Runs, row by row
 * (none crosses a row's end): a byte under 0x80 is 1-128 pixels of
 * background; one from 0x80 is 1-8 pixels (bits 0-2) at coverage 1-15
 * (bits 3-6). Each screen's rows up to its first band's end are the drop
 * alone, the same in every screen. */
typedef struct { const char *s; float px, base; uint32_t rgb; } line_t;

static int card_screen(FILE *f, const char *font, const char *name, const line_t *lines, int n_lines)
{
    memset(g_lvl, 0, sizeof g_lvl);
    memset(g_row_rgb, 0, sizeof g_row_rgb);
    g_clash = 0;
    g_levels = 1;
    drop(0xC3D3E4);
    for (int k = 0; k < n_lines; k++) {
        if (text(font, lines[k].s, lines[k].px, 0, lines[k].base, lines[k].rgb)) {
            fprintf(stderr, "cannot use font %s\n", font);
            return 1;
        }
        if (g_wide) { fprintf(stderr, "%s: \"%s\" is wider than the screen\n", name, lines[k].s); return 1; }
    }
    if (g_clash) { fprintf(stderr, "%s: two colours in one row\n", name); return 1; }
    static uint8_t runs[W * H];
    int n = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W;) {
            int l = g_lvl[y][x], len = 1, max = l ? 8 : 128;
            while (x + len < W && len < max && g_lvl[y][x + len] == l) len++;
            runs[n++] = (uint8_t)(l ? 0x80 | l << 3 | (len - 1) : len - 1);
            x += len;
        }
    /* empty rows take the colour of the rows above (the first ones, below) */
    uint32_t c = 0;
    for (int y = 0; y < H && !c; y++) c = g_row_rgb[y];
    for (int y = 0; y < H; y++) {
        if (g_row_rgb[y]) c = g_row_rgb[y];
        g_row_rgb[y] = c;
    }
    fprintf(f, "static const struct card_band %s_bands[] = {\n", name);
    int bands = 0;
    for (int y = 0; y < H; y++)
        if (y == H - 1 || g_row_rgb[y + 1] != g_row_rgb[y]) {
            fprintf(f, "    {%d, 0x%06x},\n", y + 1, (unsigned)g_row_rgb[y]);
            bands++;
        }
    fprintf(f, "};\nstatic const unsigned char %s_runs[%d] = {\n", name, n);
    for (int i = 0; i < n; i += 16) {
        fprintf(f, "   ");
        for (int j = i; j < n && j < i + 16; j++) fprintf(f, " %d,", runs[j]);
        fprintf(f, "\n");
    }
    fprintf(f, "};\n");
    printf("%s: %d bands, %d bytes of runs\n", name, bands, n);
    return 0;
}

/* card_out: a card pulled out, or one Linux can't use (the one screen for
 * both, as before); card_tiny: an exFAT card whose clusters are so many that
 * the kernel's map of them would take the memory the player needs (card.sh,
 * card_exfat_too_many) */
static int card_out(const char *font, const char *out)
{
    static const line_t out_lines[] = {
        {"No/bad card", 30, 124, 0xF1EDFF},
        {"Put in a card with Fathom on it.", 19, 160, 0xC3D3E4},
        {"Hold Power to switch off.", 15, 214, 0x717BA6},
    };
    static const line_t tiny_lines[] = {
        {"Can't use this card", 30, 124, 0xF1EDFF},
        {"Its clusters are too small: format", 17, 154, 0xC3D3E4},
        {"it again with the default", 17, 175, 0xC3D3E4},
        {"allocation unit size.", 17, 196, 0xC3D3E4},
        {"Hold Power to switch off.", 15, 226, 0x717BA6},
    };
    FILE *f = fopen(out, "w");
    if (!f) { fprintf(stderr, "cannot write %s\n", out); return 1; }
    fprintf(f, "/* Generated by tools/logo/make_logo.c (make-logo FONT.ttf logo.png card_out.h): do not edit. */\n");
    fprintf(f, "#define CARD_OUT_W %d\n#define CARD_OUT_H %d\n#define CARD_OUT_BG 0x%06x\n#define CARD_OUT_LEVELS %d\n",
            W, H, (unsigned)BG, LEVELS);
    fprintf(f, "/* the colour drawn over the background, up to (not including) each row */\n");
    fprintf(f, "struct card_band { unsigned short end; unsigned long rgb; };\n");
    int bad = card_screen(f, font, "card_out", out_lines, (int)(sizeof out_lines / sizeof out_lines[0])) ||
              card_screen(f, font, "card_tiny", tiny_lines, (int)(sizeof tiny_lines / sizeof tiny_lines[0]));
    if (fclose(f) || bad) { fprintf(stderr, "cannot write %s\n", out); return 1; }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 3 || argc > 5) { fprintf(stderr, "usage: %s FONT.ttf OUT.png [CARD-OUT.h [HAT-OUT.png]]\n", argv[0]); return 2; }
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            for (int c = 0; c < 3; c++) g_rgb[y][x][c] = (BG >> (16 - 8 * c)) & 0xFF;

    drop(0xC3D3E4);
    ring(160, 112, 24, 8, 5, 0xC3D3E4);
    ring(160, 114, 46, 15, 5, 0x9AA7C9);
    ring(160, 116, 70, 23, 5, 0x717BA6);
    ring(160, 118, 94, 31, 5, 0x4E5480);
    if (text(argv[1], "FATHOM", 28, 6, 206, 0xF1EDFF)) { fprintf(stderr, "cannot use font %s\n", argv[1]); return 1; }

    /* the kernel takes at most 224 colours */
    static uint32_t seen[W * H];
    int ncol = 0;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint32_t v = (uint32_t)g_rgb[y][x][0] << 16 | g_rgb[y][x][1] << 8 | g_rgb[y][x][2];
            int k = 0;
            while (k < ncol && seen[k] != v) k++;
            if (k == ncol) seen[ncol++] = v;
        }
    if (ncol > 224) { fprintf(stderr, "%d colours: the kernel takes 224 at most\n", ncol); return 1; }
    if (write_png(argv[2])) { fprintf(stderr, "cannot write %s\n", argv[2]); return 1; }
    printf("%s: %dx%d, %d colours\n", argv[2], W, H, ncol);
    if (argc == 5) {
        hat();
        if (write_png(argv[4])) { fprintf(stderr, "cannot write %s\n", argv[4]); return 1; }
        printf("%s: %dx%d, with the hat\n", argv[4], W, H);
    }
    return argc >= 4 ? card_out(argv[1], argv[3]) : 0;
}

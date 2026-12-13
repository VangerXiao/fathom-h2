/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Pixels a layout's screen makes itself (declared in ui_internal.h): the cover as a backdrop,
 * blurred, the cover at a layout's size, and a picture stretched from its nine parts. Loops
 * over 16-bit pixels; the screen's elements are ui_layout.c's (lay_backdrop gives the
 * backdrop's picture its new pixels, and makes nothing).
 */
#include "ui/ui_internal.h"

/* a pixel's three colours apart (r 5 bits, g 6, b 5), and together again */
#define R5(p) ((p) >> 11)
#define G6(p) (((p) >> 5) & 63)
#define B5(p) ((p) & 31)

/* Fathom draws a backdrop on a grid of BD_CELL px squares: the cover cropped to the box's shape
 * and averaged into it, darkened, blurred there (a box blur of `blur` squares, twice), and
 * smoothed back up to the box's pixels with an ordered dither (no bands in 16-bit colour) */
#define BD_CELL 4
_Static_assert(BD_CELL == 4, "lay_backdrop's smoothing counts in 8ths of a square: 2 per pixel");

/* One line of a channel blurred: each value the average of those r either side of it (the
 * line's ends repeated past them), step apart in v; tmp holds the line */
static void bd_blur_line(uint16_t *v, int n, int step, int r, uint16_t *tmp)
{
    for (int i = 0; i < n; i++) tmp[i] = v[i * step];
    int sum = 0;
    for (int j = -r; j <= r; j++) sum += tmp[j < 0 ? 0 : j >= n ? n - 1 : j];
    for (int i = 0; i < n; i++) {
        v[i * step] = (uint16_t)((sum + r) / (2 * r + 1));
        int in = i + r + 1, out = i - r;
        sum += tmp[in >= n ? n - 1 : in] - tmp[out < 0 ? 0 : out];
    }
}

void lay_backdrop(lay_view_t *v, const uint16_t *art, int n)
{
    if (!v->bd) return;
    if (cover_inked()) return;                 /* (a theme's covers in two colours: no blurred colours behind them, its bg alone) */
    const lay_part_t *p = &v->part[v->bd - v->l->el];
    int w = p->w, h = p->h;
    if (w < 1 || h < 1) return;
    if (!v->bd_px) {
        v->bd_px = malloc((size_t)w * h * 2);
        if (!v->bd_px) return;                 /* (no room: its bg alone) */
    }
    int gw = (w + BD_CELL - 1) / BD_CELL, gh = (h + BD_CELL - 1) / BD_CELL;
    uint16_t *g = malloc((size_t)gw * gh * 3 * 2 + (size_t)(gw > gh ? gw : gh) * 2);   /* r, g, b planes (0..255), a line */
    if (!g) return;
    uint16_t *tmp = g + (size_t)gw * gh * 3;
    /* the part of the cover the box shows: all of its longer side, centred */
    int m = w > h ? w : h, cw = n * w / m, ch = n * h / m, ox = (n - cw) / 2, oy = (n - ch) / 2;
    int keep = 100 - v->bd->dim;
    for (int gy = 0; gy < gh; gy++) {
        int y0 = oy + gy * BD_CELL * ch / h, y1 = oy + (gy + 1) * BD_CELL * ch / h;
        if (y1 > oy + ch) y1 = oy + ch;
        if (y1 <= y0) y1 = y0 + 1;
        if (y0 >= n) y0 = n - 1, y1 = n;
        for (int gx = 0; gx < gw; gx++) {
            int x0 = ox + gx * BD_CELL * cw / w, x1 = ox + (gx + 1) * BD_CELL * cw / w;
            if (x1 > ox + cw) x1 = ox + cw;
            if (x1 <= x0) x1 = x0 + 1;
            if (x0 >= n) x0 = n - 1, x1 = n;
            unsigned r = 0, gg = 0, b = 0, c = (unsigned)((y1 - y0) * (x1 - x0));
            for (int sy = y0; sy < y1; sy++)
                for (int sx = x0; sx < x1; sx++) {
                    uint16_t q = art[sy * n + sx];
                    r += R5(q) * 255 / 31; gg += G6(q) * 255 / 63; b += B5(q) * 255 / 31;
                }
            int at = gy * gw + gx;
            g[at] = (uint16_t)(r * keep / (c * 100));
            g[gw * gh + at] = (uint16_t)(gg * keep / (c * 100));
            g[2 * gw * gh + at] = (uint16_t)(b * keep / (c * 100));
        }
    }
    for (int k = 0; k < 3; k++) {              /* blurred: across, down, twice (near enough a Gaussian's softness) */
        uint16_t *pl = g + (size_t)k * gw * gh;
        for (int pass = 0; pass < 2; pass++) {
            for (int y = 0; y < gh; y++) bd_blur_line(pl + y * gw, gw, 1, v->bd->blur, tmp);
            for (int x = 0; x < gw; x++) bd_blur_line(pl + x, gh, gw, v->bd->blur, tmp);
        }
    }
    /* up to the box's pixels: each between the four squares' middles around it (in 8ths of a square),
     * in 64ths of a level, then cut to 5 and 6 bits at a 4 x 4 pattern of thresholds */
    static const uint8_t BAYER[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
    for (int y = 0; y < h; y++) {
        int fy = 2 * y - (BD_CELL - 1), y0 = fy < 0 ? 0 : fy / 8, wy = fy < 0 ? 0 : fy & 7, y1 = y0 + 1 < gh ? y0 + 1 : y0;
        for (int x = 0; x < w; x++) {
            int fx = 2 * x - (BD_CELL - 1), x0 = fx < 0 ? 0 : fx / 8, wx = fx < 0 ? 0 : fx & 7, x1 = x0 + 1 < gw ? x0 + 1 : x0;
            int d = BAYER[(y & 3) * 4 + (x & 3)];
            unsigned c[3];
            for (int k = 0; k < 3; k++) {
                const uint16_t *pl = g + (size_t)k * gw * gh;
                c[k] = (unsigned)((pl[y0 * gw + x0] * (8 - wx) + pl[y0 * gw + x1] * wx) * (8 - wy) +
                                  (pl[y1 * gw + x0] * (8 - wx) + pl[y1 * gw + x1] * wx) * wy);   /* (0..255 * 64) */
            }
            unsigned r = (c[0] + d * 32 + 16) / 512, gg = (c[1] + d * 16 + 8) / 256, b = (c[2] + d * 32 + 16) / 512;
            v->bd_px[y * w + x] = (uint16_t)((r > 31 ? 31 : r) << 11 | (gg > 63 ? 63 : gg) << 5 | (b > 31 ? 31 : b));
        }
    }
    free(g);
    image_dsc(&v->bd_dsc, LV_COLOR_FORMAT_RGB565, w, h, v->bd_px, (size_t)w * h * 2);
    lv_image_cache_drop(&v->bd_dsc);           /* (same descriptor, new pixels) */
    if (lv_image_get_src(v->bd_img) != &v->bd_dsc) lv_image_set_src(v->bd_img, &v->bd_dsc);
    else lv_obj_invalidate(v->bd_img);
}

/* ---------- the cover at a layout's size ---------- */

void lay_scale_565(const uint16_t *src, int sn, uint16_t *dst, int dn)
{
    if (dn < sn) {
        /* smaller: each pixel the average of the square of the source it covers */
        for (int y = 0; y < dn; y++) {
            int y0 = y * sn / dn, y1 = (y + 1) * sn / dn;
            if (y1 <= y0) y1 = y0 + 1;
            for (int x = 0; x < dn; x++) {
                int x0 = x * sn / dn, x1 = (x + 1) * sn / dn;
                if (x1 <= x0) x1 = x0 + 1;
                unsigned r = 0, g = 0, b = 0, n = (unsigned)((y1 - y0) * (x1 - x0));
                for (int sy = y0; sy < y1; sy++)
                    for (int sx = x0; sx < x1; sx++) {
                        uint16_t p = src[sy * sn + sx];
                        r += R5(p); g += G6(p); b += B5(p);
                    }
                dst[y * dn + x] = (uint16_t)(((r + n / 2) / n) << 11 | ((g + n / 2) / n) << 5 | (b + n / 2) / n);
            }
        }
        return;
    }
    /* larger: between the four source pixels around it, by how near each is (in 256ths) */
    for (int y = 0; y < dn; y++) {
        int fy = dn > 1 ? y * (sn - 1) * 256 / (dn - 1) : 0, y0 = fy >> 8, wy = fy & 255, y1 = y0 + 1 < sn ? y0 + 1 : y0;
        for (int x = 0; x < dn; x++) {
            int fx = dn > 1 ? x * (sn - 1) * 256 / (dn - 1) : 0, x0 = fx >> 8, wx = fx & 255, x1 = x0 + 1 < sn ? x0 + 1 : x0;
            uint16_t a = src[y0 * sn + x0], b = src[y0 * sn + x1], c = src[y1 * sn + x0], d = src[y1 * sn + x1];
#define MIX(F) (unsigned)(((F(a) * (256 - wx) + F(b) * wx) * (256 - wy) + (F(c) * (256 - wx) + F(d) * wx) * wy + 32768) >> 16)
            dst[y * dn + x] = (uint16_t)(MIX(R5) << 11 | MIX(G6) << 5 | MIX(B5));
#undef MIX
        }
    }
}

/* Where pixel d of a side n long comes from, in a side sn long, k kept at each end */
static int slice_from(int d, int n, int sn, int k)
{
    if (d < k) return d;
    if (d >= n - k) return sn - (n - d);
    return k + (int)((int64_t)(d - k) * (sn - 2 * k) / (n - 2 * k));
}

int lay_slice(lay_sliced_t *out, const lv_image_dsc_t *src, int w, int h, int k)
{
    free(out->px);
    out->px = NULL;
    memset(&out->dsc, 0, sizeof out->dsc);
    if (w <= 0 || h <= 0 || !src || !src->data) return -1;
    int sw = (int)src->header.w, sh = (int)src->header.h;
    int alpha = src->header.cf == LV_COLOR_FORMAT_RGB565A8;
    if ((!alpha && src->header.cf != LV_COLOR_FORMAT_RGB565) || sw <= 0 || sh <= 0) return -1;
    /* (k no more than half of either side, the picture's or the size's: a middle left to stretch) */
    int kx = k, ky = k;
    if (kx > (sw - 1) / 2) kx = (sw - 1) / 2;
    if (kx > (w - 1) / 2) kx = (w - 1) / 2;
    if (ky > (sh - 1) / 2) ky = (sh - 1) / 2;
    if (ky > (h - 1) / 2) ky = (h - 1) / 2;
    size_t bytes = (size_t)layout_picture_bytes(w, h, alpha);
    uint8_t *px = malloc(bytes);
    if (!px) return -1;
    const uint16_t *sc = (const uint16_t *)(const void *)src->data;
    const uint8_t *sa = src->data + (size_t)sw * sh * 2;
    uint16_t *c = (uint16_t *)(void *)px;
    uint8_t *a = px + (size_t)w * h * 2;
    for (int y = 0; y < h; y++) {
        int fy = slice_from(y, h, sh, ky);
        for (int x = 0; x < w; x++) {
            size_t from = (size_t)fy * sw + slice_from(x, w, sw, kx), to = (size_t)y * w + x;
            c[to] = sc[from];
            if (alpha) a[to] = sa[from];
        }
    }
    out->px = px;
    image_dsc(&out->dsc, src->header.cf, w, h, px, bytes);   /* (with transparency too: 2 bytes a pixel in a row, the alpha after them) */
    lv_image_cache_drop(&out->dsc);
    return 0;
}

/* ---- a theme's [covers] style = dither: a picture in the theme's two colours, in dots ---- */

/* The 8 x 8 ordered pattern (Bayer's): where a dot is light, by how light the picture is there.
 * A pattern fixed to the picture's own corner, so a cover looks the same wherever it is drawn,
 * and holds still while it scrolls (dots that carry their error on to their neighbours
 * shimmer as the picture moves). */
static const uint8_t INK8[8][8] = {
    { 0, 32,  8, 40,  2, 34, 10, 42}, {48, 16, 56, 24, 50, 18, 58, 26},
    {12, 44,  4, 36, 14, 46,  6, 38}, {60, 28, 52, 20, 62, 30, 54, 22},
    { 3, 35, 11, 43,  1, 33,  9, 41}, {51, 19, 59, 27, 49, 17, 57, 25},
    {15, 47,  7, 39, 13, 45,  5, 37}, {63, 31, 55, 23, 61, 29, 53, 21}};

/* a pixel's lightness, 0 to 250 */
static inline int ink_luma(uint16_t p) { return (R5(p) * 616 + G6(p) * 600 + B5(p) * 232) >> 8; }

int cover_inked(void) { return theme_cover_inks(T(), NULL, NULL, NULL); }

void cover_ink(uint16_t *px, int w, int h, int own_range)
{
    uint32_t li, da;
    int d;
    if (!px || w <= 0 || h <= 0 || !theme_cover_inks(T(), &li, &da, &d)) return;
    const uint16_t hi = rgb565_of(li), lo = rgb565_of(da);
    int from, to;
    if (own_range) {
        /* a cover: from its own darkest to its own lightest (the 2 % at either end left out), so a
         * dark cover isn't one dark square; over a third of the whole range at least, so a cover of
         * one colour stays one colour */
        uint32_t hist[64] = {0}, cut = (uint32_t)(w * h) / 50, acc = 0;
        for (int i = 0; i < w * h; i++) hist[ink_luma(px[i]) >> 2]++;
        int a = 0, b = 63;
        while (a < 63 && acc + hist[a] <= cut) acc += hist[a++];
        acc = 0;
        while (b > a && acc + hist[b] <= cut) acc += hist[b--];
        from = a * 4;
        to = b * 4 + 3;
        if (to - from < 84) {
            int more = 84 - (to - from);
            from -= more / 2;
            to += more - more / 2;
            if (from < 0) { to -= from; from = 0; }
            if (to > 250) { from -= to - 250; to = 250; }
        }
    } else {
        /* a whole picture of the screen's (the cover flow's): from the dark colour's own lightness
         * to the light one's, so the theme's ground around the covers is one of the two, clean */
        from = ink_luma(lo);
        to = ink_luma(hi);
        if (from > to) { int t = from; from = to; to = t; }
        if (to - from < 16) { from = 0; to = 250; }
    }
    /* tones = 2 to 6: the picture cut down to that many tones, each a plain colour or one of the
     * pattern's sparse, even grids of dots (an eighth, a quarter... of them light): how many of
     * a tile's 64 places are light, from the darkest tone to the lightest */
    static const uint8_t TONES[7][6] = {{0}, {0}, {0, 64}, {0, 8, 64}, {0, 8, 16, 64}, {0, 8, 16, 32, 64}, {0, 4, 8, 16, 32, 64}};
    const int tones = T()->covers.tones >= 2 && T()->covers.tones <= 6 ? T()->covers.tones : 0;
    const int span = to - from;
    for (int by = 0; by < h; by += d) {
        const uint8_t *row = INK8[(by / d) & 7];
        int bh = by + d <= h ? d : h - by;
        for (int bx = 0; bx < w; bx += d) {
            int bw = bx + d <= w ? d : w - bx, sum = 0;
            for (int y = 0; y < bh; y++)
                for (int x = 0; x < bw; x++) sum += ink_luma(px[(by + y) * w + bx + x]);
            int v = (sum / (bw * bh) - from) * 255 / span;
            v = v < 0 ? 0 : v > 255 ? 255 : v;
            int lit = tones ? row[(bx / d) & 7] < TONES[tones][v * tones / 256] : v > row[(bx / d) & 7] * 4 + 2;
            uint16_t c = lit ? hi : lo;
            for (int y = 0; y < bh; y++)
                for (int x = 0; x < bw; x++) px[(by + y) * w + bx + x] = c;
        }
    }
}

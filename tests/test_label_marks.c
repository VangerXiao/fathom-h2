/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* A key's name in a hint, in another colour (patches/lvgl/0009): the letters between
 * LV_TEXT_MARK_ON and LV_TEXT_MARK_OFF in a label's text are drawn in the colour given to
 * lv_label_set_mark_color, the marks themselves as nothing. Drawn here as the player
 * draws them, into an RGB565 screen: white text on black, the marked words red. */
#include "lvgl.h"
#include "test_util.h"

#include <string.h>

#define W 320
#define H 240
static uint16_t g_fb[W * H], g_was[W * H];

static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px) { (void)a; (void)px; lv_display_flush_ready(d); }

#define G6(p) (((p) >> 5) & 63)
#define B5(p) ((p) & 31)
static int is_red(uint16_t p) { return p && !G6(p) && !B5(p); }      /* (red over black: no green, no blue) */
static int is_white(uint16_t p) { return G6(p) != 0; }

static lv_obj_t *g_l;
/* text drawn alone at the screen's corner (width: wrapped at it; 0: one line) */
static void draw(const char *text, int width)
{
    lv_obj_clean(lv_screen_active());
    g_l = lv_label_create(lv_screen_active());
    lv_obj_set_style_text_color(g_l, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_pos(g_l, 0, 0);
    if (width) lv_obj_set_width(g_l, width);
    lv_label_set_text(g_l, text);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
}

/* The red and the white pixels in the columns x0..x1-1 (x1 0: to the screen's edge), rows y0..y1-1 */
static void count(int x0, int x1, int y0, int y1, int *red, int *white)
{
    *red = *white = 0;
    for (int y = y0; y < (y1 ? y1 : H); y++)
        for (int x = x0; x < (x1 ? x1 : W); x++) {
            *red += is_red(g_fb[y * W + x]);
            *white += is_white(g_fb[y * W + x]);
        }
}

int main(void)
{
    lv_init();
    lv_display_t *d = lv_display_create(W, H);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(d, g_fb, NULL, sizeof g_fb, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(d, flush);
    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
    int red, white;

    /* ---- the marks are nothing on the screen: the same pixels, the same size ---- */
    draw("Play: 7 days", 0);
    memcpy(g_was, g_fb, sizeof g_fb);
    int w_plain = lv_obj_get_width(g_l), h_line = lv_obj_get_height(g_l);
    count(0, 0, 0, 0, &red, &white);
    CHECKF(white > 50 && !red && w_plain > 20, "%d white, %d red, %d wide", white, red, w_plain);
    /* (before a colour is set: as the rest of the text) */
    draw("\x01Play\x02: 7 days", 0);
    CHECK(!memcmp(g_was, g_fb, sizeof g_fb));
    CHECKF(lv_obj_get_width(g_l) == w_plain, "%d wide, not %d", (int)lv_obj_get_width(g_l), w_plain);

    /* ---- a colour set: the marked word in it, the rest as it was ---- */
    lv_label_set_mark_color(lv_color_hex(0xFF0000));
    draw("Play", 0);
    int w_word = lv_obj_get_width(g_l);
    draw("\x01Play\x02: 7 days", 0);
    CHECKF(lv_obj_get_width(g_l) == w_plain, "%d wide, not %d", (int)lv_obj_get_width(g_l), w_plain);
    count(0, w_word, 0, 0, &red, &white);
    CHECKF(red > 20 && !white, "the word: %d red, %d white", red, white);
    count(w_word + 1, 0, 0, 0, &red, &white);
    CHECKF(!red && white > 20, "after it: %d red, %d white", red, white);
    /* (where the letters are is unchanged: every pixel lit before is lit now, and no other) */
    int moved = 0;
    for (int i = 0; i < W * H; i++) moved += !g_was[i] != !g_fb[i];
    CHECKF(!moved, "%d pixels lit or not where they weren't", moved);
    /* a text without marks: untouched by the colour */
    draw("Play: 7 days", 0);
    CHECK(!memcmp(g_was, g_fb, sizeof g_fb));

    /* ---- a label told to keep its own colour (a highlighted row), and back ---- */
    draw("\x01Play\x02: 7 days", 0);
    lv_label_set_mark_plain(g_l, true);
    lv_refr_now(NULL);
    CHECK(!memcmp(g_was, g_fb, sizeof g_fb));
    lv_label_set_mark_plain(g_l, false);
    lv_refr_now(NULL);
    count(0, w_word, 0, 0, &red, &white);
    CHECKF(red > 20 && !white, "the word again: %d red, %d white", red, white);

    /* ---- two keys in a hint: each in the colour, the words between not ---- */
    draw("\x01Play\x02 or ", 0);
    int w_first = lv_obj_get_width(g_l);
    draw("\x01Play\x02 or \x01" "Back\x02: done", 0);
    count(0, w_word, 0, 0, &red, &white);
    CHECKF(red > 20 && !white, "the first key: %d red, %d white", red, white);
    count(w_word + 1, w_first - 1, 0, 0, &red, &white);
    CHECKF(!red && white > 5, "between them: %d red, %d white", red, white);
    count(w_first, 0, 0, 0, &red, &white);
    CHECKF(red > 20 && white > 20, "the second key and the rest: %d red, %d white", red, white);

    /* ---- a mark left open ends with its line (a marked word is one word) ---- */
    draw("\x01Play\nBack", 0);
    count(0, 0, 0, h_line, &red, &white);
    CHECKF(red > 20 && !white, "the first line: %d red, %d white", red, white);
    count(0, 0, h_line, 0, &red, &white);
    CHECKF(!red && white > 20, "the second line: %d red, %d white", red, white);
    /* ...and a marked word is kept whole when the text is wrapped: it goes to the next line in one piece */
    draw("a \x01Play\x02", w_word + 4);
    count(0, 0, 0, h_line, &red, &white);
    CHECKF(!red && white > 0, "wrapped, the first line: %d red, %d white", red, white);
    count(0, 0, h_line, 0, &red, &white);
    CHECKF(red > 20 && !white, "wrapped, the second line: %d red, %d white", red, white);

    return t_result();
}

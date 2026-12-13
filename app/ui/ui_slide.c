/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The slides between screens: a picture of the screen as it was (capture), slid away under or over the new one. */
#include "ui/ui_internal.h"

/* What the ghost image shows between transitions. LVGL warns on a NULL source,
 * and the image must not keep pointing at a freed snapshot. */
static const uint16_t ghost_empty_px[1];
static const lv_image_dsc_t ghost_empty = {
    .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = 1, .h = 1, .stride = 2},
    .data = (const uint8_t *)ghost_empty_px,
    .data_size = sizeof ghost_empty_px,
};

static void ghost_free(void)
{
    if (S.ghost_buf) {
        lv_image_set_src(S.ghost, &ghost_empty);
        lv_image_cache_drop(S.ghost_buf);
        lv_draw_buf_destroy(S.ghost_buf);
        S.ghost_buf = NULL;
    }
    show(S.ghost, 0);
}

void pending_free(void)
{
    if (S.pending) { lv_draw_buf_destroy(S.pending); S.pending = NULL; }
}

/* An object's place and opacity, set only where they differ: LVGL marks it to be drawn
 * again for every set, the same values too. Every OK and Back put the list at rest
 * (finish_transition, with no slide running), and the screen's copy for a slide's
 * picture (capture) first drew the whole list again: ~7 ms of an OK's 8 on the H2. */
static void at_rest(lv_obj_t *o, int y)
{
    if (lv_obj_get_style_x(o, 0) != 0 || lv_obj_get_style_y(o, 0) != y) lv_obj_set_pos(o, 0, y);
    if (lv_obj_get_style_opa(o, 0) != LV_OPA_COVER) lv_obj_set_style_opa(o, LV_OPA_COVER, 0);
}

static void layers_at_rest(void)
{
    at_rest(S.list, AREA_Y);
    at_rest(S.np, np_top());
    hdr_place();                          /* (Now Playing on the whole screen, up: the list's header under it goes) */
}

static void anim_transition(void *var, int32_t p);

struct slide_timing g_slide;

static void slide_timing_start(trans_t tr)
{
    g_slide.on = access("/tmp/fathom-slides", F_OK) == 0;
    if (!g_slide.on) return;
    g_slide.tr = (int)tr;
    g_slide.frames = 0;
    g_slide.gap = g_slide.gap_at = 0;
    g_slide.t0 = g_slide.last = (long)clock_us();
    g_slide.took_what = NULL;
    g_slide.took_us = 0;
}

static void slide_timing_frame(void)
{
    if (!g_slide.on) return;
    long t = (long)clock_us();
    if (t - g_slide.last > g_slide.gap) { g_slide.gap = t - g_slide.last; g_slide.gap_at = g_slide.frames; }
    g_slide.last = t;
    g_slide.frames++;
}

static void slide_timing_end(const char *how)
{
    if (!g_slide.on) return;
    g_slide.on = 0;
    static const char *const NAME[] = {"none", "forward", "back", "into Now Playing", "out of Now Playing"};
    int k = g_slide.tr >= 0 && g_slide.tr < 5 ? g_slide.tr : 0;
    fprintf(stderr, "slide %s: %d frames in %ld ms (%s), longest gap %ld ms before frame %d; longest on the UI's thread: %s %ld ms\n",
            NAME[k], g_slide.frames, ((long)clock_us() - g_slide.t0) / 1000, how, g_slide.gap / 1000, g_slide.gap_at,
            g_slide.took_what ? g_slide.took_what : "-", g_slide.took_us / 1000);
}

/* Jump any running transition to its end state. */
void finish_transition(void)
{
    if (S.tr != TR_NONE) {
        lv_anim_delete(S.ghost, anim_transition);
        slide_timing_end("cut short");
    }
    S.tr = TR_NONE;
    ghost_free();
    layers_at_rest();
}

void ui_test_at_rest(void) { finish_transition(); }

static void transition_done(lv_anim_t *a)
{
    (void)a;
    slide_timing_end("to its end");
    S.tr = TR_NONE;
    ghost_free();
    layers_at_rest();
}

static int dim_at(int p)   /* covered layer opacity for progress p (0..1024) towards covered */
{
    int opa = 255 - UNDER_DIM * p / 1024;
    return T()->motion_stepped ? 255 - (255 - opa) / 32 * 32 : opa;
}

/* p goes 0..1024. The "live" layer is the real new screen; the ghost is the old one. */
static void anim_transition(void *var, int32_t p)
{
    (void)var;
    slide_timing_frame();
    switch (S.tr) {
    case TR_FORWARD:   /* new level on top, sliding in from the right */
        lv_obj_set_x(S.list, quantize(UI_W * (1024 - p) / 1024, 0));
        lv_obj_set_x(S.ghost, quantize(-UNDER_SHIFT * p / 1024, -UNDER_SHIFT));
        lv_obj_set_style_opa(S.ghost, dim_at(p), 0);
        break;
    case TR_BACK:      /* old level on top, sliding out to the right */
        lv_obj_set_x(S.ghost, quantize(UI_W * p / 1024, UI_W));
        lv_obj_set_x(S.list, quantize(-UNDER_SHIFT * (1024 - p) / 1024, 0));
        lv_obj_set_style_opa(S.list, dim_at(1024 - p), 0);
        break;
    case TR_NP_IN: {   /* Now Playing slides up over the list (on the whole screen: over its header too; with the
                        * header at the screen's foot, out from behind it) */
        int top = np_top(), h = np_h();
        lv_obj_set_y(S.np, top + quantize(h * (1024 - p) / 1024, 0));
        lv_obj_set_style_opa(S.ghost, dim_at(p), 0);
        break;
    }
    case TR_NP_OUT: {  /* Now Playing slides down, revealing the list (behind the header, when that is at the foot) */
        int top = S.ghost_top, h = S.ghost_buf ? (int)S.ghost_buf->header.h : UI_H - top;
        lv_obj_set_y(S.ghost, top + quantize(h * p / 1024, h));
        lv_obj_set_style_opa(S.list, dim_at(1024 - p), 0);
        break;
    }
    default: break;
    }
}

/* Something over the screen (a toast, the letter of a fast spin, the volume): a
 * copy of the screen would carry it, sliding away under the live one */
static int top_layer_busy(void)
{
    lv_obj_t *layers[2] = {lv_layer_top(), lv_layer_sys()};
    for (int k = 0; k < 2; k++)
        for (uint32_t i = 0; layers[k] && i < lv_obj_get_child_count(layers[k]); i++)
            if (!lv_obj_has_flag(lv_obj_get_child(layers[k], (int32_t)i), LV_OBJ_FLAG_HIDDEN)) return 1;
    return 0;
}

/* `what` as it is on the screen now, copied from what was drawn (the platform's
 * screen_copy): the list or Now Playing at rest, the whole width, nothing over it.
 * NULL where that isn't sure to be what lv_snapshot would draw. */
static lv_draw_buf_t *capture_copy(lv_obj_t *what, int was_moving)
{
    if (!S.hooks.screen_copy || was_moving || top_layer_busy()) return NULL;
    /* (over the list on the screen, not in its picture: Find cover's screen; a footer that
     * lets the list show through it: an opaque one covers its copy as the list slides) */
    if (!lv_obj_has_flag(S.cf, LV_OBJ_FLAG_HIDDEN)) return NULL;
    if (what == S.list && !lv_obj_has_flag(S.foot, LV_OBJ_FLAG_HIDDEN) && lv_obj_get_style_bg_opa(S.foot, 0) < LV_OPA_COVER)
        return NULL;
    lv_area_t a;
    lv_obj_get_coords(what, &a);
    int w = lv_area_get_width(&a), h = lv_area_get_height(&a);
    if (a.x1 != 0 || w != UI_W || a.y1 < 0 || a.y2 >= UI_H || h <= 0 ||
        lv_obj_get_style_opa(what, 0) != LV_OPA_COVER)
        return NULL;
    long t0 = capture_check() ? (long)clock_us() : 0;
    lv_refr_now(NULL);                    /* (what was due drawn first: the screen's buffer is the screen) */
    long t1 = t0 ? (long)clock_us() : 0;
    lv_draw_buf_t *b = lv_draw_buf_create((uint32_t)w, (uint32_t)h, LV_COLOR_FORMAT_RGB565, 0);
    long t2 = t0 ? (long)clock_us() : 0;
    if (b && S.hooks.screen_copy(a.y1, h, (uint16_t *)(void *)b->data, (int)b->header.stride) == 0) {
        if (t0) fprintf(stderr, "capture: drawing what was due %ld us, the buffer %ld us, the copy %ld us\n",
                        t1 - t0, t2 - t1, (long)clock_us() - t2);
        return b;
    }
    if (b) lv_draw_buf_destroy(b);
    return NULL;
}

/* Snapshot what is on screen now, before a key changes it. Copied from the screen
 * where the platform can (a millisecond); drawn again otherwise (lv_snapshot: the
 * list or Now Playing drawn whole, about half of an OK's or Back's own work, for
 * every one, though most don't slide: a letter typed, a setting, Back at Home). */
void capture(void)
{
    int was_moving = S.tr != TR_NONE;
    finish_transition();
    pending_free();
    lv_obj_update_layout(S.scr);
    lv_obj_t *what = S.now_playing_view ? S.np : S.list;
    int check = capture_check();
    long t0 = check ? (long)clock_us() : 0;
    S.pending = capture_copy(what, was_moving);
    long t1 = check ? (long)clock_us() : 0;
    if (S.pending && check) {             /* (both, compared: the copy must be the drawing) */
        long ts = (long)clock_us();
        lv_draw_buf_t *d = lv_snapshot_take(what, LV_COLOR_FORMAT_RGB565);
        int same = d && d->header.w == S.pending->header.w && d->header.h == S.pending->header.h;
        long diff = 0;
        for (uint32_t y = 0; same && y < d->header.h; y++)
            for (uint32_t x = 0; x < d->header.w; x++)
                diff += ((const uint16_t *)(const void *)(d->data + y * d->header.stride))[x] !=
                        ((const uint16_t *)(const void *)(S.pending->data + y * S.pending->header.stride))[x];
        fprintf(stderr, "capture: copied in %ld us, drawn in %ld us; the copy %s the drawing (%ld pixels differ)\n",
                t1 - t0, (long)clock_us() - ts, same && !diff ? "is" : "is NOT", same ? diff : -1L);
        if (d) lv_draw_buf_destroy(d);
    }
    if (!S.pending) {
        S.pending = lv_snapshot_take(what, LV_COLOR_FORMAT_RGB565);
        if (check) fprintf(stderr, "capture: drawn in %ld us (not copied)\n", (long)clock_us() - t1);
    }
    S.pending_top = S.now_playing_view ? np_top() : AREA_Y;
}

void start_transition(trans_t tr)
{
    if (!S.pending) return;               /* no snapshot: just show the new screen */
    S.ghost_buf = S.pending;
    S.pending = NULL;
    lv_image_set_src(S.ghost, S.ghost_buf);
    S.ghost_top = S.pending_top;
    lv_obj_set_pos(S.ghost, 0, S.ghost_top);
    lv_obj_set_style_opa(S.ghost, LV_OPA_COVER, 0);
    show(S.ghost, 1);
    S.tr = tr;

    /* stacking: whichever layer moves over the other goes on top */
    if (tr == TR_FORWARD) { lv_obj_move_background(S.ghost); lv_obj_move_foreground(S.list); }
    else if (tr == TR_NP_IN) { lv_obj_move_background(S.ghost); lv_obj_move_foreground(S.np); }
    else lv_obj_move_foreground(S.ghost);
    /* a theme's footer: over the list and its snapshot as they slide (it stays still), and over the list
     * after (a forward slide brought the list to the front, over it: the footer was left hidden behind it);
     * under Now Playing as it slides in, and under its snapshot as it slides out */
    if (tr != TR_NP_IN) {
        lv_obj_move_foreground(S.foot);
        if (tr == TR_NP_OUT) lv_obj_move_foreground(S.ghost);
    }
    lv_obj_move_foreground(S.header);
    /* Now Playing on the whole screen: over the header, sliding up or down */
    if (tr == TR_NP_IN && np_whole()) lv_obj_move_foreground(S.np);
    if (tr == TR_NP_OUT && (int)S.ghost_buf->header.h == UI_H) lv_obj_move_foreground(S.ghost);
    hdr_place();                          /* (the list's header under it while it slides up) */

    slide_timing_start(tr);
    anim_transition(NULL, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, S.ghost);
    lv_anim_set_exec_cb(&a, anim_transition);
    lv_anim_set_values(&a, 0, 1024);
    lv_anim_set_duration(&a, (tr == TR_NP_IN || tr == TR_NP_OUT) ? DUR_SHEET : DUR_PUSH);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, transition_done);
    lv_anim_start(&a);
}

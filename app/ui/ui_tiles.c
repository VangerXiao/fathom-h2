/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* A screen of tiles, what Home's tiles (ui_home.c) and the albums' grid (ui_grid.c) share: the frame they are made
 * in, the selection and its slide, the mark of what plays, the screen moved a row of tiles at a time. */
#include "ui/ui_internal.h"

/* The grid's measures, from the layout's [list] tiles, rows, gap and margins */
void tf_measure(struct tile_frame *f, const layout_t *l)
{
    int w, h;
    layout_tile(l, &w, &h);
    f->cols = l->list.tiles;
    f->rows = l->list.rows;
    f->n = f->cols * f->rows;
    f->w = w;
    f->h = h;
    f->pitch_x = w + l->list.gap;
    f->pitch_y = (AREA_H - l->list.top - l->list.bottom) / f->rows;
    f->bottom = l->list.bottom;
    f->x0 = l->list.margin_l;
    f->y0 = l->list.top;
}

/* The tiles' box over the list, its ground ([screen] bg, bg_to) and picture, and in it the selection: the
 * tile's size, behind the tiles (made after this, by the caller), a picture ([selection] image, stretched once
 * with slice: sliced keeps it) or its fill or line, the theme's stepped corners, a line at its edge */
void tf_build(struct tile_frame *f, const layout_t *l, lay_sliced_t *sliced)
{
    const theme_t *t = T();
    int w = f->w, h = f->h;
    lv_obj_t *b = f->box = box(S.list, 0, 0, UI_W, AREA_H);
    fill(b, layout_rgb(l->bg, t));
    fill_to(b, l->bg_to.set, layout_rgb(l->bg_to, t), l->grad_h);   /* ([screen] bg_to) */
    const lv_image_dsc_t *back = lay_picture(l, l->image);
    if (back) {
        lv_obj_t *o = picture(b);
        lv_image_set_src(o, back);
    }
    int bar = sel_bar_of(l), line = sel_line(l);
    f->sel = box(b, f->x0, f->y0, w, h);
    f->sel_img = NULL;
    memset(f->notch, 0, sizeof f->notch);
    const lv_image_dsc_t *sel = lay_picture(l, l->list.sel_image);
    if (sel) {
        f->sel_img = picture(f->sel);
        if (l->list.sel_slice && lay_slice(sliced, sel, w, h, l->list.sel_slice) == 0) sel = &sliced->dsc;
        lv_image_set_src(f->sel_img, sel);
    } else {
        sel_style(f->sel, l, bar);                 /* (its fill, or a line round the tile, or under it) */
        for (int k = 0; k < 4 && t->corner == THEME_CORNER_STEPPED && !bar && !line; k++) {
            f->notch[k] = box(f->sel, k & 1 ? w - STEP : 0, k & 2 ? h - STEP : 0, STEP, STEP);
            fill(f->notch[k], layout_rgb(l->bg, t));
        }
    }
    if (l->list.sel_edge != LEDGE_NONE) {          /* a line at the tile's left or right edge */
        lv_obj_t *e = box(f->sel, l->list.sel_edge == LEDGE_RIGHT ? w - l->list.sel_edge_w : 0, 0, l->list.sel_edge_w, h);
        fill(e, layout_rgb(l->list.sel_edge_color, t));
    }
}

/* ...and, once the tiles are made (over them): what is playing, a dot in its tile's corner, or the layout's
 * picture there, and a line at its edge if the layout has one (as the rows' marks; mark = no: no dot nor
 * picture); the bar for where the selection is (as the lists' S.posbar). The box is left hidden. */
void tf_marks(struct tile_frame *f, const layout_t *l)
{
    lv_obj_t *b = f->box;
    f->dot = box(b, 0, 0, 8, 8);
    lv_obj_set_style_radius(f->dot, LV_RADIUS_CIRCLE, 0);
    show(f->dot, 0);
    f->mimg = picture(b);
    show(f->mimg, 0);
    f->medge = NULL;
    if (l->list.mark_edge) {
        f->medge = box(b, 0, 0, l->list.mark_edge_w, f->h);
        show(f->medge, 0);
    }
    f->bar = box(b, UI_W - POSBAR_W - 1, POSBAR_PAD, POSBAR_W, POSBAR_MIN);
    posbar_style(f->bar, l);
    show(f->bar, 0);
    show(b, 0);
}

/* The mark on the tile that plays (dot: which, -1 none; its colour is its caller's): the dot, or the layout's
 * picture (paused, the other if it has one), or none; and the line at the tile's edge */
void tf_mark_place(struct tile_frame *f, const layout_t *l, int dot)
{
    int marked = dot >= 0 && !l->list.no_mark;
    const lv_image_dsc_t *mi = marked && l->list.mark_image ? mark_picture(l) : NULL;
    show(f->dot, marked && !l->list.mark_image);
    show(f->mimg, mi != NULL);
    if (f->medge) show(f->medge, dot >= 0);
    if (dot >= 0) {
        int tx = f->x0 + dot % f->cols * f->pitch_x, ty = f->y0 + dot / f->cols * f->pitch_y;
        int x = tx + f->w - LAYOUT_TILE_PAD - 8, y = ty + LAYOUT_TILE_PAD;
        if (lv_obj_get_style_x(f->dot, 0) != x || lv_obj_get_style_y(f->dot, 0) != y) lv_obj_set_pos(f->dot, x, y);
        if (mi) {                                  /* (in the dot's corner) */
            if (lv_image_get_src(f->mimg) != mi) lv_image_set_src(f->mimg, mi);
            lv_obj_set_pos(f->mimg, tx + f->w - LAYOUT_TILE_PAD - (int)mi->header.w, y);
        }
        if (f->medge) lv_obj_set_pos(f->medge, l->list.mark_edge == LEDGE_RIGHT ? tx + f->w - l->list.mark_edge_w : tx, ty);
    }
}

/* The selection's slide at v of 1024: placed; the tile to colour as the selected one (the text turns as the
 * selection gets there) */
int tf_slide(struct tile_frame *f, int32_t v)
{
    int x = quantize(f->from_x + (f->to_x - f->from_x) * v / 1024, f->to_x);
    int y = quantize(f->from_y + (f->to_y - f->from_y) * v / 1024, f->to_y);
    lv_obj_set_pos(f->sel, x, y);
    return v >= 512 ? f->to_k : f->from_k;
}

/* A render's start: the selection kept within the list's n items; the screen moves a row of tiles at a time,
 * as far as it takes to show the selected one; the header's title. *new_level: another list than the last
 * drawn; *scrolled: the screen moved. The selected item's row of tiles. */
int tf_scroll(struct tile_frame *f, level_t *l, int n, int *new_level, int *scrolled)
{
    int cols = f->cols;
    if (l->sel >= n) l->sel = n ? n - 1 : 0;
    int row = l->sel / cols, top = l->top / cols;
    if (row < top) top = row;
    if (row >= top + f->rows) top = row - f->rows + 1;
    l->top = top * cols;
    char head[136];
    level_head(l, head, sizeof head);
    hdr_title(head);
    *new_level = S.depth != S.last_depth || l->kind != S.last_kind || l->parent != S.last_parent;
    *scrolled = l->top != f->first;
    f->first = l->top;
    return row;
}

/* The selection on the list's selected item (shown only with n > 0 items): there at once, or sliding there from
 * wherever it is (anim: the caller's own, which asks tf_slide), and the tiles coloured for it (color: the
 * caller's; was: the tile coloured as selected before this render's fill) */
void tf_select(struct tile_frame *f, const level_t *l, int n, render_mode_t mode, int new_level, int scrolled, int was,
               lv_anim_exec_xcb_t anim, void (*color)(int sel_k))
{
    int cols = f->cols;
    show(f->sel, n > 0);
    int k = l->sel - l->top;
    int tx = f->x0 + k % cols * f->pitch_x, ty = f->y0 + k / cols * f->pitch_y;
    int moving = lv_anim_get(f->sel, anim) != NULL;
    if (mode == R_SNAP || new_level || scrolled || (mode == R_CONTENT && k != f->to_k)) {
        lv_anim_delete(f->sel, anim);
        lv_obj_set_pos(f->sel, tx, ty);
        f->from_k = f->to_k = k;
        f->to_x = tx;
        f->to_y = ty;
        color(k);
    } else if (k != f->to_k) {                     /* the selection slides there from wherever it is */
        lv_anim_delete(f->sel, anim);
        f->from_x = lv_obj_get_style_x(f->sel, 0);
        f->from_y = lv_obj_get_style_y(f->sel, 0);
        f->from_k = was;
        f->to_x = tx;
        f->to_y = ty;
        f->to_k = k;
        anim_run(f->sel, anim, 0, 1024, DUR_SELECT);
    } else {
        color(moving ? was : k);                   /* (sliding: as the slide has them) */
    }
}

/* A render's end. More rows of tiles than a screen shows: a bar at the right, as a list's, for where the
 * selection is (row: its row of tiles; [scrollbar] show = no: none). The slide to a new list, and what was
 * drawn remembered for the next render. */
void tf_done(struct tile_frame *f, const level_t *l, const layout_t *look, int n, int row, render_mode_t mode, int new_level)
{
    int all = (n + f->cols - 1) / f->cols;
    int long_list = all > f->rows && !look->list.sb_hide;
    show(f->bar, long_list);
    if (long_list) posbar_place(f->bar, look, f->rows, all, row, f->bottom);
    if (mode == R_ANIMATE && new_level) start_transition(S.depth >= S.last_depth ? TR_FORWARD : TR_BACK);
    S.last_depth = S.depth;
    S.last_top = l->top;
    S.last_kind = l->kind;
    S.last_parent = l->parent;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The lists' rows: two sets kept, the other made ahead, each row filled, rows moved with what they show. */
#include "ui/ui_internal.h"
#include "pixel_icons.h"   /* (for its grid: a row has Pixel Pastel's icon only if it is as high) */

/* ---------- two sets of rows kept ----------
 * A theme with a Home of its own (Hifi system, Nocturne, Shell, Side B, Undertow) or a list's
 * own layout has rows of another shape there: every move between Home and a list made
 * every row again (35-150 ms on the H2 in a cassette theme, 2026-12-01). The set made last for
 * the other layout is kept, hidden (its rows' box and selection, every per-slot object
 * and value): going back to it shows it again. Two at most (~100 KB of objects); a
 * theme applied makes them afresh. */
#define RS_FIELDS(X) SLOT_FIELDS(X) X(cov_dsc) X(pill_notch) X(pill_cursor) X(pill_edge) X(pill_img) X(rows_box) X(pill)
struct row_set {
    const layout_t *look;     /* made for (NULL: none) */
    int theme_gen;
    int slots;
#define RS_FIELD(f) __typeof__(S.f) f;
    RS_FIELDS(RS_FIELD)
#undef RS_FIELD
};
static struct row_set g_kept;                    /* the other set, hidden */
static const layout_t *g_rows_look;              /* the set shown: made for */
static int g_rows_gen;
static int g_rows_slots;
int g_rows_reused;                        /* (tests: sets shown again, not made) */
int ui_test_rows_reused(void) { return g_rows_reused; }
static int g_rows_made;                          /* (tests: sets made) */
int ui_test_rows_made(void) { return g_rows_made; }

static void row_set_save(struct row_set *rs)
{
#define RS_SAVE(f) memcpy(&rs->f, &S.f, sizeof S.f);
    RS_FIELDS(RS_SAVE)
#undef RS_SAVE
    rs->look = g_rows_look;
    rs->theme_gen = g_rows_gen;
    rs->slots = g_rows_slots;
}

static void row_set_load(const struct row_set *rs)
{
#define RS_LOAD(f) memcpy(&S.f, &rs->f, sizeof S.f);
    RS_FIELDS(RS_LOAD)
#undef RS_LOAD
    g_rows_look = rs->look;
    g_rows_gen = rs->theme_gen;
    g_rows_slots = rs->slots;
}

static void row_set_drop(struct row_set *rs)
{
    if (rs->rows_box) lv_obj_delete(rs->rows_box);
    if (rs->pill) lv_obj_delete(rs->pill);
    memset(rs, 0, sizeof *rs);
}

/* What every set needs when it is shown: the list's colour or picture, the fonts, the
 * selection's place and style, the window, the rows' place (rows_build's end) */
static void rows_set_shown(void);
static void words_forget(void);

void rows_build(void)
{
    stop_list_anims();
    words_forget();                              /* (other objects in the slots now) */
    covers_free();                              /* (their pictures are the old rows') */
    if (g_kept.theme_gen != S.theme_gen) row_set_drop(&g_kept);   /* (another theme's) */
    int keep_current = g_rows_look && g_rows_look != g_look && g_rows_gen == S.theme_gen && S.rows_box;
    if (g_kept.look == g_look && g_kept.slots == SLOTS && keep_current) {
        /* the set made for this layout before: shown again, the one shown kept */
        struct row_set cur;
        row_set_save(&cur);
        int at = lv_obj_get_index(cur.pill);
        row_set_load(&g_kept);
        g_kept = cur;
        show(g_kept.rows_box, 0);
        show(g_kept.pill, 0);
        show(S.rows_box, 1);
        show(S.pill, 1);
        lv_obj_move_to_index(S.pill, at);       /* (the selection behind the rows, where the other was) */
        g_rows_reused++;
        rows_set_shown();
        return;
    }
    if (keep_current) {                          /* the set shown kept for later, a new one made */
        row_set_drop(&g_kept);
        row_set_save(&g_kept);
        int at = lv_obj_get_index(S.pill);
        show(S.rows_box, 0);
        show(S.pill, 0);
        S.pill = box(S.list, ROW_MARGIN, 0, ROW_W, ROW_H);
        lv_obj_move_to_index(S.pill, at);
        S.rows_box = box(S.rows_win, 0, -ROW_PITCH, UI_W, SLOTS * ROW_PITCH);
        memset(S.pill_notch, 0, sizeof S.pill_notch);
        S.pill_cursor = S.pill_edge = S.pill_img = NULL;
    } else {
        lv_obj_clean(S.pill);
        lv_obj_clean(S.rows_box);
    }
    /* (gone: a slot past this list's rows has none, and no pointer outlives its object) */
#define RS_CLEAR(f) memset(&S.f, 0, sizeof S.f);
    SLOT_OBJS(RS_CLEAR)
#undef RS_CLEAR
    rows_fonts_bg();
    /* the selection as a picture, in the pill's place */
    const lv_image_dsc_t *sel = lay_picture(g_look, g_look->list.sel_image);
    S.pill_img = NULL;
    if (sel) {
        S.pill_img = picture(S.pill);
        lv_image_set_src(S.pill_img, sel);
        lv_obj_set_pos(S.pill_img, 0, 0);
    }
    int pw = ROW_W;
    lv_obj_set_pos(S.pill, ROW_MARGIN, lv_obj_get_style_y(S.pill, 0));
    lv_obj_set_size(S.pill, pw, ROW_H);
    S.pill_notch[0] = box(S.pill, 0, 0, STEP, STEP);
    S.pill_notch[1] = box(S.pill, pw - STEP, 0, STEP, STEP);
    S.pill_notch[2] = box(S.pill, 0, ROW_H - STEP, STEP, STEP);
    S.pill_notch[3] = box(S.pill, pw - STEP, ROW_H - STEP, STEP, STEP);
    S.pill_cursor = label(S.pill);
    lv_label_set_text(S.pill_cursor, LV_SYMBOL_PLAY);
    lv_obj_align(S.pill_cursor, LV_ALIGN_LEFT_MID, 8, 0);
    S.pill_edge = box(S.pill, 0, 0, 1, ROW_H);
    show(S.pill_edge, 0);

    lv_obj_set_size(S.rows_box, UI_W, SLOTS * ROW_PITCH);
    for (int j = 0; j < SLOTS; j++) {
        /* the layout's boxes and pictures, in the row's cell and under what the row says */
        for (int k = 0; k < g_look->n && k < LAYOUT_MAX_DECOR; k++) {
            const layout_elem_t *e = &g_look->el[k];
            lv_obj_t *o = lay_deco_make(S.rows_box, g_look, e, UI_W, ROW_PITCH, j * ROW_PITCH, &S.deco_file[j][k]);
            if (off_when_selected(e)) {
                lv_obj_add_event_cb(o, deco_draw_cb, LV_EVENT_DRAW_MAIN | LV_EVENT_PREPROCESS, NULL);
                lv_obj_add_event_cb(o, deco_cover_cb, LV_EVENT_COVER_CHECK, NULL);
            }
            show(o, 0);
            S.row_deco[j][k] = o;
        }
        lv_obj_t *row = box(S.rows_box, ROW_MARGIN, j * ROW_PITCH, pw, ROW_H);
        S.row[j] = row;
        S.row_medge[j] = box(row, 0, 0, 1, ROW_H);
        show(S.row_medge[j], 0);
        S.row_dot[j] = box(row, 10, (ROW_H - 8) / 2, 8, 8);
        S.row_mimg[j] = picture(row);
        show(S.row_mimg[j], 0);
        /* (the three bars on one foot, the tallest's middle the row's: centred in it; they sat
         * 3 px low, on the text's baseline: the owner's ask) */
        S.row_eq[j][0] = box(row, 10, ROW_Y0 + 19, 3, 6);
        S.row_eq[j][1] = box(row, 14, ROW_Y0 + 13, 3, 12);
        S.row_eq[j][2] = box(row, 18, ROW_Y0 + 17, 3, 8);
        S.row_icon[j] = lv_label_create(row);
        lv_label_set_text(S.row_icon[j], "");   /* not LVGL's "Text": the icon font has only icons */
        lv_obj_remove_flag(S.row_icon[j], LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_width(S.row_icon[j], ICON_W);
        lv_obj_set_style_text_align(S.row_icon[j], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(S.row_icon[j], LV_ALIGN_LEFT_MID, 10, 0);
        show(S.row_icon[j], 0);
        int sh = ROW_H >= SWATCH_H + 4 ? SWATCH_H : ROW_H - 4;   /* (lower in a layout's low rows) */
        S.row_sw[j] = box(row, 10, (ROW_H - sh) / 2, SWATCH_W, sh);
        lv_obj_set_style_border_width(S.row_sw[j], 1, 0);
        lv_obj_set_style_border_opa(S.row_sw[j], LV_OPA_50, 0);
        S.row_sw_part[j][0] = box(S.row_sw[j], 3, sh * 3 / 20, SWATCH_W - 8, sh * 7 / 20 > 2 ? sh * 7 / 20 : 2);       /* the selection bar */
        S.row_sw_part[j][1] = box(S.row_sw[j], 3, sh - sh * 8 / 20, 14, sh * 3 / 20 > 1 ? sh * 3 / 20 : 1);     /* a line of text */
        S.row_sw_part[j][2] = box(S.row_sw[j], 20, sh - sh * 8 / 20, SWATCH_W - 25, sh * 3 / 20 > 1 ? sh * 3 / 20 : 1);   /* the accent */
        show(S.row_sw[j], 0);
        S.row_cov[j] = picture(row);
        lv_obj_set_pos(S.row_cov[j], 10, (ROW_H - cov_px()) / 2);
        image_dsc(&S.cov_dsc[j], LV_COLOR_FORMAT_RGB565, LIB_ART_SMALL, LIB_ART_SMALL, NULL, 0);   /* (its pixels: when a cover is shown) */
        S.cov_id[j] = -1;
        show(S.row_cov[j], 0);
        S.row_picon[j] = picture(row);
        lv_obj_align(S.row_picon[j], LV_ALIGN_LEFT_MID, 10, 0);
        lv_obj_set_style_image_recolor_opa(S.row_picon[j], LV_OPA_COVER, 0);
        show(S.row_picon[j], 0);
        S.row_mark[j] = picture(row);
        lv_obj_set_pos(S.row_mark[j], 0, (ROW_H - MARK_PX) / 2);
        lv_obj_set_style_image_recolor_opa(S.row_mark[j], LV_OPA_COVER, 0);
        show(S.row_mark[j], 0);
        S.row_lbl[j] = label(row);
        lv_obj_align(S.row_lbl[j], LV_ALIGN_LEFT_MID, 10, 0);
        S.row_meta[j] = label(row);
        lv_obj_set_width(S.row_meta[j], LV_SIZE_CONTENT);
        lv_obj_align(S.row_meta[j], LV_ALIGN_RIGHT_MID, -10, 0);
        S.row_line[j] = box(row, 10, 0, 10, ROW_H);   /* (cuts what it holds at its edges) */
        lv_obj_set_user_data(S.row_line[j], (void *)(intptr_t)j);
        S.row_lt[j] = label(S.row_line[j]);
        S.row_la[j] = label(S.row_line[j]);
        show(S.row_line[j], 0);
        S.row_wheel[j] = box(row, 0, 0, WHEEL_W, ROW_H);
        lv_obj_set_flex_flow(S.row_wheel[j], LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(S.row_wheel[j], LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(S.row_wheel[j], 2, 0);
        /* ([list] text_right: clear of it too; never past the row's edge: -9 and -10 put it 1 and 2 px over) */
        lv_obj_align(S.row_wheel[j], LV_ALIGN_RIGHT_MID, g_look->list.text_right > -8 ? -8 - g_look->list.text_right : 0, 0);
        for (int w = 0; w < 3; w++) {
            S.row_ch[j][w] = lv_label_create(S.row_wheel[j]);
            lv_obj_set_style_text_align(S.row_ch[j][w], LV_TEXT_ALIGN_CENTER, 0);
        }
        show(S.row_wheel[j], 0);
        if (g_look->list.number) {                 /* the row's number, right-aligned in a column of its own */
            S.row_num[j] = label(row);
            lv_label_set_long_mode(S.row_num[j], LV_LABEL_LONG_CLIP);
            lv_obj_set_style_text_align(S.row_num[j], LV_TEXT_ALIGN_RIGHT, 0);
            lv_obj_align(S.row_num[j], LV_ALIGN_LEFT_MID, 10, 0);
            show(S.row_num[j], 0);
        }
    }
    for (int r = 0; r < SLOTS; r++) marquee_calm(S.row_lbl[r]);
    g_rows_made++;
    g_rows_look = g_look;
    g_rows_gen = S.theme_gen;
    g_rows_slots = SLOTS;
    rows_set_shown();
}

/* ---------- the other set made ahead ----------
 * The first move from Home to a list (or back) in such a theme still made its
 * set: ~200 ms on the H2 (a cassette theme), the first time after a start or a theme. Once
 * nothing has been pressed for ROWS_AHEAD_MS, the set for the other layout (the
 * lists' from Home, Home's from a list) is made and kept hidden: made as a move
 * there would, then the shown one shown again, all between two frames. */
#define ROWS_AHEAD_MS 1500
static lv_timer_t *g_rows_ahead;
uint32_t g_last_key_ms;          /* (any key: ui_key) */
static int g_rows_made_ahead;           /* (tests) */
int ui_test_rows_made_ahead(void) { return g_rows_made_ahead; }
static int g_rows_ahead_slept;          /* the screen went off before they were made: made once it's back */

static void rows_ahead_fire(lv_timer_t *t)
{
    if (S.asleep) {                       /* (not every 500 ms while the screen is off) */
        lv_timer_pause(t);
        g_rows_ahead_slept = 1;
        return;
    }
    if (lv_tick_elaps(g_last_key_ms) < ROWS_AHEAD_MS || S.tr != TR_NONE || S.depth < 1) return;
    lv_timer_pause(t);
    const layout_t *was = g_look;
    const layout_t *other = was == look_of(L_HOME) ? look_of(L_ALBUMS) : look_of(L_HOME);
    if (other == was || (g_kept.look == other && g_kept.theme_gen == S.theme_gen)) return;
    long t0 = capture_check() ? (long)clock_us() : 0;
    look_set(other);
    rows_build();                         /* (the shown set kept, one made for the other) */
    look_set(was);
    rows_build();                         /* (...and the shown one shown again: the new one kept) */
    render(R_SNAP);
    g_rows_made_ahead++;
    if (t0) fprintf(stderr, "rows: made ahead for another layout in %ld us\n", (long)clock_us() - t0);
}

/* (after a theme is applied: its Home and its lists have rows of their own shape) */
void rows_ahead_arm(void)
{
    if (look_of(L_HOME) == look_of(L_ALBUMS)) {
        if (g_rows_ahead) lv_timer_pause(g_rows_ahead);
        return;
    }
    if (!g_rows_ahead) g_rows_ahead = lv_timer_create(rows_ahead_fire, 500, NULL);
    if (g_rows_ahead) { lv_timer_reset(g_rows_ahead); lv_timer_resume(g_rows_ahead); }
}

/* The screen back on: the other set made ahead, if the screen went off before it was */
void rows_ahead_awake(void)
{
    if (!g_rows_ahead_slept) return;
    g_rows_ahead_slept = 0;
    rows_ahead_arm();
}

static void rows_set_shown(void)
{
    rows_fonts_bg();                             /* (a set shown again: its layout's; cheap) */
    lv_obj_set_pos(S.pill, ROW_MARGIN, 0);
    lv_obj_set_size(S.pill, ROW_W, ROW_H);
    S.colored_slot = -1;
    S.pill_y = S.pill_target = S.rows_off = 0;
    memset(&S.fill_sig, 0, sizeof S.fill_sig);
    rows_style();
    rows_win_place(S.stack[S.depth > 0 ? S.depth - 1 : 0].kind);
    rows_box_place();
    /* Laid out now, a line high each: a label cuts a long text with "..." only
     * if it has its height by the time the text is set (a label just made has
     * none yet, and wrapped the text onto two lines instead) */
    lv_obj_update_layout(S.rows_box);
}

/* ---------- album rows: title and artist on one line ----------
 * The title, then the album artist in the smaller muted font, on one
 * baseline, in a box that cuts them at the row's end ("..." on whichever
 * is cut; an artist with no room left goes). On the selected row, once the
 * marquee starts, the two scroll together as one line, as a long title does. */

#define LINE_GAP 8   /* between the title and the artist */

static int line_width(int j) { return lv_obj_get_style_width(S.row_line[j], 0) - lv_obj_get_style_pad_left(S.row_line[j], 0); }

/* A list layout's "detail = below": what follows a row's name on a line of
 * its own under it, in rows high enough for both lines */
int two_lines(void)
{
    return g_look->list.detail_below &&
           ROW_H >= lv_font_get_line_height(ROW_FONT) + lv_font_get_line_height(ROW_VFONT);
}

static void set_width_if(lv_obj_t *o, int w)
{
    if (lv_obj_get_style_width(o, 0) != w) lv_obj_set_width(o, w);
}

void set_x_if(lv_obj_t *o, int x)
{
    if (lv_obj_get_style_x(o, 0) != x) lv_obj_set_x(o, x);
}

/* Both at rest: as much as fits, from the start. */
static void line_layout(int j)
{
    int bw = line_width(j), tw = S.line_tw[j], aw = S.line_aw[j];
    int min_a = lv_font_get_line_height(ROW_VFONT) * 2;   /* less room than this: no artist */
    set_x_if(S.row_lt[j], 0);
    if (two_lines()) {                                       /* one under the other, each cut at the row's end */
        set_width_if(S.row_lt[j], tw < bw ? tw : bw);
        set_width_if(S.row_la[j], aw < bw ? aw : bw);
        show(S.row_la[j], aw > 0);
        set_x_if(S.row_la[j], 0);
        return;
    }
    if (tw + LINE_GAP + aw <= bw) {                          /* both in full */
        set_width_if(S.row_lt[j], tw);
        set_width_if(S.row_la[j], aw);
        show(S.row_la[j], aw > 0);
    } else if (tw + LINE_GAP + min_a > bw) {                 /* the title alone, cut */
        set_width_if(S.row_lt[j], tw < bw ? tw : bw);
        show(S.row_la[j], 0);
    } else {                                                 /* the title, the artist cut */
        set_width_if(S.row_lt[j], tw);
        set_width_if(S.row_la[j], bw - tw - LINE_GAP);
        show(S.row_la[j], 1);
    }
    set_x_if(S.row_la[j], tw + LINE_GAP);
}

/* A scroll in steps of 2 px, at the same speed (as LVGL's own label scroll,
 * patches/lvgl): each step is a whole frame sent to the panel */
static int32_t scroll_path(const lv_anim_t *a)
{
    if (a->act_time >= a->duration) return a->end_value;
    int32_t v = lv_anim_path_linear(a);
    return a->start_value + (v - a->start_value) / 2 * 2;
}

/* A one-line row's title and what follows it, placed for the title's font f: on one baseline (or
 * one under the other, "detail = below") in the row's middle, as rows_style does for the list's */
static void line_place(int j, const lv_font_t *f)
{
    int lt = lv_font_get_line_height(f), la = lv_font_get_line_height(ROW_VFONT);
    lv_obj_set_height(S.row_lt[j], lt);
    if (two_lines()) {
        int yt = (ROW_H - lt - la) / 2;
        lv_obj_set_y(S.row_lt[j], yt);
        lv_obj_set_y(S.row_la[j], yt + lt);
    } else {
        int yt = (ROW_H - lt) / 2, base = yt + lt - f->base_line;
        lv_obj_set_y(S.row_lt[j], yt);
        lv_obj_set_y(S.row_la[j], base - (la - ROW_VFONT->base_line));
    }
}

static int g_words_again;   /* row_sel_look's fill: the words its slot was filled with may do (slot_words) */

/* [selection] bold, size and indent: the selected row's name in its own font, its words moved right
 * (inside the room they have, so a name cut with "..." is cut sooner, not pushed past its
 * value); the others as the list has them. Changed only where they differ. */
void row_sel_look(int j, int sel)
{
    int pad = sel ? g_look->list.sel_indent : 0;
    const lv_font_t *f = sel && g_row_bfont ? g_row_bfont : ROW_FONT;
    int again = 0;
    /* (a row of one name: its room laid out again too, in the font it now draws: fill_slot keeps a
     * narrower room the name fitted, measured in the other font, and a bold name was cut in it) */
    if (lv_obj_get_style_pad_left(S.row_lbl[j], 0) != pad) { lv_obj_set_style_pad_left(S.row_lbl[j], pad, 0); again = 1; }
    if (lv_obj_get_style_text_font(S.row_lbl[j], 0) != f) { lv_obj_set_style_text_font(S.row_lbl[j], f, 0); again = 1; }
    if (lv_obj_get_style_pad_left(S.row_line[j], 0) != pad) { lv_obj_set_style_pad_left(S.row_line[j], pad, 0); again = 1; }
    if (lv_obj_get_style_text_font(S.row_lt[j], 0) != f) {
        lv_obj_set_style_text_font(S.row_lt[j], f, 0);
        line_place(j, f);                         /* (another size: placed again in the row) */
        again = 1;
    }
    if (again && S.slot_shown[j] && S.depth > 0) {
        /* (laid out again from the row's words: the label's own text may be cut short with "..."
         * already, and measured so it would shrink each time) */
        const level_t *l = &S.stack[S.depth - 1];
        int n = list_count(l);
        struct page_ctx c;
        page_ctx_of(l, n, &c);
        g_words_again = 1;                      /* (its words as the fill read them: no read again) */
        fill_slot(l, n, j, &c);
        g_words_again = 0;
    }
}

void line_scroll_cb(void *var, int32_t v)
{
    int j = (int)(intptr_t)lv_obj_get_user_data(var);
    lv_obj_set_x(S.row_lt[j], -v);
    lv_obj_set_x(S.row_la[j], S.line_tw[j] + LINE_GAP - v);
}

/* Its passes done: at rest, as before it scrolled (LVGL has taken the animation off its list) */
static void line_scroll_done(lv_anim_t *a)
{
    line_layout((int)(intptr_t)lv_obj_get_user_data(a->var));
}

/* The selected row's line scrolls (on) or rests (off). */
void line_scroll(int j, int on)
{
    int bw = line_width(j), all = S.line_tw[j] + LINE_GAP + S.line_aw[j];
    int running = lv_anim_get(S.row_line[j], line_scroll_cb) != NULL;
    if (on && S.line_aw[j] > 0 && all > bw && !two_lines()) {   /* (on two lines: cut, each) */
        if (running) return;
        set_width_if(S.row_lt[j], S.line_tw[j]);    /* in full: the box cuts them */
        set_width_if(S.row_la[j], S.line_aw[j]);
        show(S.row_la[j], 1);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, S.row_line[j]);
        lv_anim_set_exec_cb(&a, line_scroll_cb);
        lv_anim_set_path_cb(&a, scroll_path);
        lv_anim_set_values(&a, 0, all - bw);
        lv_anim_set_duration(&a, lv_anim_speed_clamped(40, 300, 10000));   /* (a label's own speed) */
        lv_anim_set_playback_duration(&a, a.duration);
        lv_anim_set_playback_delay(&a, MARQUEE_REST_MS);
        lv_anim_set_repeat_delay(&a, MARQUEE_REST_MS);
        lv_anim_set_repeat_count(&a, MARQUEE_PASSES);
        lv_anim_set_completed_cb(&a, line_scroll_done);
        lv_anim_start(&a);
        return;
    }
    if (running) lv_anim_delete(S.row_line[j], line_scroll_cb);
    line_layout(j);
}

/* How wide a row's text is, as last measured: measuring lays the text out
 * glyph by glyph, each glyph's kerning against the next looked up in the
 * font, and the rows asked it of every row at each turn of the wheel (an
 * album's title and artist, a row's value), though a step of the wheel moves
 * the rows by one and brings one new. The last TW_KEPT kept, by font and
 * text, the oldest going first. Only texts of characters below U+2000: a
 * language pack draws none of those (fonts.c), so what packs there are
 * changes nothing kept; the fonts' own go only when a theme is applied
 * (ui_theme_applied), when this is emptied (text_w_forget). */
#define TW_KEPT 32
static struct { const lv_font_t *font; int w, len; char s[124]; } g_tw[TW_KEPT];
static int g_tw_next;

void text_w_forget(void)
{
    memset(g_tw, 0, sizeof g_tw);
    g_tw_next = 0;
}

int text_w_kept(const char *s, const lv_font_t *font)
{
    size_t n = 0;
    for (; s[n]; n++)
        if ((unsigned char)s[n] >= 0xE2 || n + 1 >= sizeof g_tw[0].s) return text_w(s, font);   /* (U+2000 and up; too long) */
    for (int k = 0; k < TW_KEPT; k++)
        if (g_tw[k].font == font && g_tw[k].len == (int)n && !memcmp(g_tw[k].s, s, n)) return g_tw[k].w;
    int w = text_w(s, font);
    g_tw[g_tw_next].font = font;
    g_tw[g_tw_next].w = w;
    g_tw[g_tw_next].len = (int)n;
    memcpy(g_tw[g_tw_next].s, s, n);
    g_tw_next = (g_tw_next + 1) % TW_KEPT;
    return w;
}

/* The copy set_text() keeps: whether a label already says s. */
int text_is(lv_obj_t *l, const char *s)
{
    const char *had = lv_obj_get_user_data(l);
    return had && !strcmp(had, s);
}

/* A row's words (list_item), translated where they are the UI's own (translate: a
 * list of them, ui_text_list; Home's tiles). Only when there is a translation:
 * copying a string onto itself is undefined, and the H2's C library leaves it empty. */
void row_words(const level_t *l, int i, char *main, size_t mn, char *meta, size_t tn, int *playing, int translate)
{
    list_item(l, i, main, mn, meta, tn, playing);
    if (!translate) return;
    const char *tm = tr(main), *tt = tr(meta);
    if (tm != main) snprintf(main, mn, "%s", tm);
    if (tt != meta) snprintf(meta, tn, "%s", tt);
}

/* A row's picture, in the column after its number: Albums' (and with Covers in
 * lists, Songs') album cover, read into the slot's pixels when the row shows another
 * one (none: a plain square), or Podcasts' and Radio's show's or station's (thumbs).
 * *x moves past it. 1 if the row is one of theirs with no picture: an icon in its
 * place (slot_icon). */
static int slot_picture(const level_t *l, int i, int j, int thumbs, int cover, int *x)
{
    int64_t id = -1;
    if (thumbs) {
        id = thumb_key(l, i);
    } else if (cover) {
        int64_t tid = l->kind == L_QUEUE ? (S.player ? player_order_at(S.player, i) : -1)   /* (the queue: the player's) */
                    : l->items.ids[i];
        id = is_album_list(l->kind) ? tid : tid >= 0 ? library_track_album(S.lib, tid) : -1;
    }
    int blank = thumbs;                        /* a row of theirs with no picture: an icon in its place, below */
    if (cover || (thumbs && id >= 0)) {
        /* the wheel spinning: a cover not read yet a plain square for now, asked of the reader */
        if (cover && g_spinning && id >= 0 && S.cov_id[j] != id && !cover_cached(id)) {
            if (S.cov_id[j] != COV_LATER_OF(id) && !slot_preview(j, id)) slot_cover_show(j, -1, NULL, 1);   /* (its preview, or a plain square) */
            S.cov_id[j] = COV_LATER_OF(id);
            rd_request(id);
            covers_later_arm();
        } else if (S.cov_id[j] != id) {
            slot_cover_show(j, id, cover_px(id), cover);
        }
        if (thumbs) blank = !S.cov_has[j];
    }
    show(S.row_cov[j], cover || (thumbs && !blank));
    if (cover || (thumbs && !blank)) {
        set_x_if(S.row_cov[j], *x);
        *x += S.cov_size + ICON_GAP;
    }
    return blank;
}

/* Settings > Interface > Theme: a little picture of each theme's colours; the theme
 * editor's Colours: each colour of the theme being made. *x moves past it. */
static void slot_swatch(const level_t *l, int i, int j, int *x)
{
    int swatch = (l->kind == L_THEMES && i < S.n_themes) || l->kind == L_THEME_COLOURS;
    show(S.row_sw[j], swatch);
    if (!swatch) return;
    if (l->kind == L_THEME_COLOURS) {          /* a colour of the theme being made */
        uint32_t c = the_get(i);
        fill(S.row_sw[j], c);
        set_border_color(S.row_sw[j], T()->text_muted);
        set_radius(S.row_sw[j], T()->corner == THEME_CORNER_ROUND ? 4 : 0);
        for (int q = 0; q < 3; q++) fill(S.row_sw_part[j][q], c);
    } else {                                   /* the theme's colours, in miniature */
        const theme_t *th = &S.themes[i];
        fill(S.row_sw[j], th->bg);
        set_border_color(S.row_sw[j], T()->text_muted);
        set_radius(S.row_sw[j], th->corner == THEME_CORNER_ROUND ? 4 : 0);
        fill(S.row_sw_part[j][0], th->select_bg);
        set_radius(S.row_sw_part[j][0], th->corner == THEME_CORNER_ROUND ? 2 : 0);
        fill(S.row_sw_part[j][1], th->text);
        fill(S.row_sw_part[j][2], th->signal);
    }
    set_x_if(S.row_sw[j], *x);
    *x += SWATCH_W + ICON_GAP;
}

int g_rows_full;   /* (tests: every row filled at every step, as before rows_move) */
int g_rows_moved;  /* (tests: how many fills moved the rows rather than filling them all) */
void ui_test_rows_full(int on) { g_rows_full = on; memset(&S.fill_sig, 0, sizeof S.fill_sig); words_forget(); }
int ui_test_rows_moved(void) { return g_rows_moved; }

/* Each slot's state, as text: what rows_move must carry with a row (tests compare
 * it with every row filled again) */
static const char *lbl_text(lv_obj_t *o)       /* (hidden: what it says doesn't show) */
{
    if (!o) return "-";
    for (lv_obj_t *p = o; p && p != S.rows_box; p = lv_obj_get_parent(p))
        if (lv_obj_has_flag(p, LV_OBJ_FLAG_HIDDEN)) return "~";
    return lv_label_get_text(o);
}
void ui_test_rows_dump(char *out, size_t cap)
{
    size_t k = 0;
    out[0] = '\0';
    for (int j = 0; j < SLOTS && k + 1 < cap; j++) {
        if (!S.slot_shown[j]) { k += (size_t)snprintf(out + k, cap - k, "%d:-\n", j); continue; }
        k += (size_t)snprintf(out + k, cap - k, "%d: y%d cov%lld/%d/%d play%d acc%d mark%d line%d/%d/%d [%s|%s|%s|%s] deco",
                              j, (int)lv_obj_get_style_y(S.row[j], 0), (long long)S.cov_id[j], S.cov_has[j],
                              lv_obj_has_flag(S.row_cov[j], LV_OBJ_FLAG_HIDDEN), S.slot_playing[j], S.slot_accent[j],
                              S.slot_mark[j], S.line_on[j], S.line_tw[j], S.line_aw[j], lbl_text(S.row_lbl[j]),
                              lbl_text(S.row_meta[j]), lbl_text(S.row_lt[j]), lbl_text(S.row_la[j]));
        for (int e = 0; e < g_look->n && e < LAYOUT_MAX_DECOR && k + 1 < cap; e++)
            k += (size_t)snprintf(out + k, cap - k, " %d@%d", S.deco_file[j][e],
                                  S.row_deco[j][e] ? (int)lv_obj_get_style_y(S.row_deco[j][e], 0) - j * ROW_PITCH : -1);
        if (k + 1 < cap) k += (size_t)snprintf(out + k, cap - k, " u%d\n", (int)(intptr_t)lv_obj_get_user_data(S.row_line[j]));
        if (k >= cap) k = cap - 1;
    }
}

/* The icon of the row on show that says `text`: *cp its glyph's code point and *ink whether
 * the icon font has a drawing for it (0, 0: none shown), *pic its picture (a pixel theme's;
 * NULL: none shown). 0: no such row (tests) */
int ui_test_row_icon(const char *text, uint32_t *cp, int *ink, const void **pic)
{
    for (int j = 0; j < SLOTS; j++) {
        if (!S.slot_shown[j] || strcmp(lbl_text(S.row_lbl[j]), text)) continue;
        *cp = 0;
        *ink = 0;
        *pic = NULL;
        if (S.row_icon[j] && strcmp(lbl_text(S.row_icon[j]), "~")) {
            const unsigned char *u = (const unsigned char *)lv_label_get_text(S.row_icon[j]);
            lv_font_glyph_dsc_t g;
            *cp = u[0] < 0x80 ? u[0] : u[0] < 0xe0 ? (uint32_t)(u[0] & 0x1f) << 6 | (u[1] & 0x3f)
                : u[0] < 0xf0 ? (uint32_t)(u[0] & 0x0f) << 12 | (uint32_t)(u[1] & 0x3f) << 6 | (u[2] & 0x3f)
                : (uint32_t)(u[0] & 0x07) << 18 | (uint32_t)(u[1] & 0x3f) << 12 | (uint32_t)(u[2] & 0x3f) << 6 | (u[3] & 0x3f);
            *ink = lv_font_get_glyph_dsc(lv_obj_get_style_text_font(S.row_icon[j], 0), &g, *cp, 0) && g.box_w > 0;
        }
        if (S.row_picon[j] && !lv_obj_has_flag(S.row_picon[j], LV_OBJ_FLAG_HIDDEN)) *pic = lv_image_get_src(S.row_picon[j]);
        return 1;
    }
    return 0;
}

int ui_test_row_opa(const char *text)
{
    for (int j = 0; j < SLOTS; j++)
        if (S.slot_shown[j] && !strcmp(lbl_text(S.row_lbl[j]), text)) return lv_obj_get_style_opa(S.row[j], 0);
    return -1;
}

int ui_test_row_ink(const char *text, uint32_t *rgb)
{
    for (int j = 0; j < SLOTS; j++) {
        if (!S.slot_shown[j]) continue;
        lv_obj_t *o = !strcmp(lbl_text(S.row_lbl[j]), text) ? S.row_lbl[j] : !strcmp(lbl_text(S.row_lt[j]), text) ? S.row_lt[j] : NULL;
        if (o) {
            *rgb = lv_color_to_u32(lv_obj_get_style_text_color(o, 0)) & 0xffffff;
            return 1;
        }
    }
    return 0;
}

/* The ground of the row's k-th box (a list layout's own, in each row): 1 and its colour in
 * *rgb, 0 see-through or hidden, -1 no such row or box (tests) */
int ui_test_row_deco_bg(const char *text, int k, uint32_t *rgb)
{
    if (k < 0 || k >= LAYOUT_MAX_DECOR) return -1;
    for (int j = 0; j < SLOTS; j++) {
        if (!S.slot_shown[j]) continue;
        if (strcmp(lbl_text(S.row_lbl[j]), text) && strcmp(lbl_text(S.row_lt[j]), text)) continue;
        lv_obj_t *o = S.row_deco[j][k];
        if (!o) return -1;
        if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) || lv_obj_get_style_bg_opa(o, 0) == LV_OPA_TRANSP) return 0;
        *rgb = lv_color_to_u32(lv_obj_get_style_bg_color(o, 0)) & 0xffffff;
        return 1;
    }
    return -1;
}

void page_ctx_of(const level_t *l, int n, struct page_ctx *c)
{
    memset(c, 0, sizeof *c);
    if (arrow_page(l, n)) c->arrow_w = text_w(" \xE2\x80\xBA", ROW_VFONT);   /* the arrow's column on this page (0: none) */
    /* (the same for every row: asked of the settings once a draw, not once a row) */
    c->page_thumbs = thumbs_in(l->kind);
    c->page_covers = covers_in(l->kind);
    c->artists_on = album_artists_on();
    c->num_w = num_col(l, n);                      /* the rows' numbers' column (0: none) */
}

/* ---------- the words each slot was filled with ----------
 * [selection] bold (Side A, Side B, Nocturne, Hifi system): at each turn of the wheel the
 * row that leaves the pill and the one that comes under it change font and are laid out
 * again (row_sel_look), and that was a fill: each one's words read from the library again,
 * two reads a step. Their words as they were read are kept with their slot (turned with the
 * rows by rows_move) and taken again while the rows show the same fill of the same list
 * (fill_sig but for top and sel: what rows_move goes by to keep a row's words). */
static struct kept_words {
    int i, playing;                /* (i: -1, nothing kept) */
    size_t title_len;
    struct fill_sig sig;
    char main[256], meta[128];
} g_kw[SLOTS_MAX];
static unsigned char g_kw_of[SLOTS_MAX];          /* slot -> its entry in g_kw */
const struct fill_sig *g_words_sig;              /* the fill render_list is making (NULL: none) */
static unsigned g_words_kept_n;                  /* (tests: how many fills took kept words) */
unsigned ui_test_words_kept(void) { return g_words_kept_n; }

static void words_forget(void)
{
    for (int j = 0; j < SLOTS_MAX; j++) { g_kw_of[j] = (unsigned char)j; g_kw[j].i = -1; }
}

/* The Queue's songs heard already: how see-through their row is. Half, off the highlight. Under a
 * highlight that is a fill the words are the selection's own colour on that fill, and half of those can
 * be hard to read (dark on mint: 2.7 to 1 where the greyed rows around it have 4.9; the owner's word,
 * 2026-12-13): there the least that reads as well as those rows do, and no more than four fifths, so it
 * still looks heard. A highlight that is a line leaves the words on the list's own background: half.
 * One that is a picture can't be measured: between the two. */
static float lum_of(uint32_t c)
{
    float l = 0;
    static const float w[3] = {0.2126f, 0.7152f, 0.0722f};
    for (int k = 0; k < 3; k++) {
        float f = (float)((c >> (16 - 8 * k)) & 0xff) / 255.0f;
        l += w[k] * (f <= 0.03928f ? f / 12.92f : powf((f + 0.055f) / 1.055f, 2.4f));
    }
    return l;
}

static float contrast_of(uint32_t a, uint32_t b)
{
    float la = lum_of(a), lb = lum_of(b);
    return la > lb ? (la + 0.05f) / (lb + 0.05f) : (lb + 0.05f) / (la + 0.05f);
}

static uint32_t mix_rgb(uint32_t fg, uint32_t bg, int opa)
{
    uint32_t c = 0;
    for (int k = 0; k < 3; k++) {
        int f = (int)((fg >> (8 * k)) & 0xff), b = (int)((bg >> (8 * k)) & 0xff);
        c |= (uint32_t)((f * opa + b * (255 - opa) + 127) / 255) << (8 * k);
    }
    return c;
}

static lv_opa_t heard_opa(int selected)
{
    if (!selected || sel_line(g_look)) return LV_OPA_50;
    if (S.pill_img) return LV_OPA_60;
    const theme_t *t = T();
    uint32_t ink = layout_rgb(g_look->list.color, t) & 0xffffff, bg = layout_rgb(g_look->bg, t) & 0xffffff;
    uint32_t on = layout_rgb(g_look->list.selected_color, t) & 0xffffff, fillc = layout_rgb(g_look->list.sel_bg, t) & 0xffffff;
    static uint32_t k_ink, k_bg, k_on, k_fill;      /* (worked out once for a look's colours) */
    static lv_opa_t k_opa;
    if (k_opa && ink == k_ink && bg == k_bg && on == k_on && fillc == k_fill) return k_opa;
    float want = contrast_of(mix_rgb(ink, bg, LV_OPA_50), bg);
    int opa = LV_OPA_50;
    while (opa < LV_OPA_80 && contrast_of(mix_rgb(on, fillc, opa), fillc) < want) opa += 5;
    if (opa > LV_OPA_80) opa = LV_OPA_80;
    k_ink = ink; k_bg = bg; k_on = on; k_fill = fillc; k_opa = (lv_opa_t)opa;
    return k_opa;
}


static void slot_words(const level_t *l, int i, int j, char *main, size_t mn, char *meta, size_t tn, int *playing)
{
    struct kept_words *k = &g_kw[g_kw_of[j]];
    if (g_words_again && k->i == i && library_backed(l->kind) && S.fill_sig.l == l &&
        sig_equal(&k->sig, &S.fill_sig, 1)) {
        snprintf(main, mn, "%s", k->main);
        snprintf(meta, tn, "%s", k->meta);
        *playing = k->playing;
        g_row_title_len = k->title_len;
        g_words_kept_n++;
        return;
    }
    row_words(l, i, main, mn, meta, tn, playing, ui_text_list(l->kind));
    k->i = -1;
    /* (kept only from render_list's fills of the library's lists: their rows say only what the
     * library says, and the fill's sig is what they were read under) */
    if (!g_words_sig || !library_backed(l->kind) || strlen(main) >= sizeof k->main || strlen(meta) >= sizeof k->meta) return;
    memcpy(k->main, main, strlen(main) + 1);
    memcpy(k->meta, meta, strlen(meta) + 1);
    k->playing = *playing;
    k->title_len = g_row_title_len;
    k->sig = *g_words_sig;
    k->i = i;
}

/* Slot j's row: what row l->top + j - 1 of the list says, its picture, its marks */
void fill_slot(const level_t *l, int n, int j, const struct page_ctx *c)
{
    int arrow_w = c->arrow_w, page_thumbs = c->page_thumbs, page_covers = c->page_covers, artists_on = c->artists_on, num_w = c->num_w;
    int i = l->top + j - 1;
    int visible = i >= 0 && i < n;
    S.slot_playing[j] = 0;
    S.slot_accent[j] = visible && l->kind == L_HOME && (S.home[i] == H_UPDATE || S.home[i] == H_PACKS);
    S.slot_mark[j] = visible && l->kind == L_POD_SHOW && i < S.pod_ne && S.pod_on_card[i];
    S.slot_opens[j] = (unsigned char)(visible && row_opens_more(l, i));
    show(S.row[j], visible);
    S.slot_shown[j] = (unsigned char)visible;
    show(S.row_mark[j], 0);
    if (!visible) return;
    /* Home screen items: the item being moved stands out, the others dimmed */
    lv_opa_t opa = S.moving && l->kind == L_HOME_EDIT && i != l->sel ? LV_OPA_50 : LV_OPA_COVER;
    /* the Queue: the songs heard already greyed, above the one playing (under the highlight
     * too: the owner's word, 2026-12-12) */
    if (l->kind == L_QUEUE && i < queue_first_next() - 1) opa = heard_opa(i == l->sel);
    if (lv_obj_get_style_opa(S.row[j], 0) != opa) lv_obj_set_style_opa(S.row[j], opa, 0);
    char main[256], meta[128];
    int playing;
    long tw = g_scroll.on ? (long)clock_us() : 0;
    slot_words(l, i, j, main, sizeof main, meta, sizeof meta, &playing);
    size_t title_len = g_row_title_len;      /* (a song by one of several artists: its artist after the title) */
    if (title_len >= strlen(main) || strncmp(main + title_len, " \xC2\xB7 ", 4)) title_len = 0;
    if (tw) g_scroll.words_us += (long)clock_us() - tw;
    S.slot_playing[j] = playing;
    int opens = row_opens(l, i);
    if (opens) {                               /* "Studio Mint >", or the arrow alone */
        size_t k = strlen(meta);
        snprintf(meta + k, sizeof meta - k, "%s\xE2\x80\xBA", k ? " " : "");
    }
    int meta_in = arrow_w && !opens ? arrow_w : 0;   /* a value on a page with arrows: clear of their column */

    int x = S.text_x0;
    /* the row's number first, right-aligned in its column (an album's songs: the album's order) */
    if (S.row_num[j]) show(S.row_num[j], num_w > 0);
    if (num_w) {
        char nb[12];
        snprintf(nb, sizeof nb, "%d", i + 1);
        set_text(S.row_num[j], nb);
        set_pos_width(S.row_num[j], x, 0, num_w);
        x += num_w + NUM_GAP;
    }
    /* then its picture, its icon (or the playing mark), a theme's colours */
    int thumbs = page_thumbs && covers_take();                  /* Podcasts, Radio: the show's or station's picture in that column */
    int cover = !thumbs && page_covers && S.lib && covers_take();   /* Albums: the album's cover (none: a plain square) */
    long tp = g_scroll.on ? (long)clock_us() : 0;
    int blank = slot_picture(l, i, j, thumbs, cover, &x);
    if (tp) g_scroll.pics_us += (long)clock_us() - tp;
    slot_icon(l, i, j, playing, blank, &x);
    slot_swatch(l, i, j, &x);
    /* ([list] plain_left: a row with nothing before its words, in a list whose pictures stand at the row's edge) */
    if (x == S.text_x0 && g_look->list.plain_left != LAYOUT_TEXT_LEFT_STD) x = g_look->list.plain_left;

    int typing = is_typing_row(l, i), live = typing && typing_on(&S.stack[S.depth - 1]);
    show(S.row_wheel[j], live);
    if (typing && !live) {                     /* left for the results: what was typed, as it is */
        snprintf(main, sizeof main, "%s", S.entry);
        meta[0] = '\0';
    }
    if (live) {
        char wheel[3][WHEEL_CAP];
        entry_row(l->kind, main, sizeof main, wheel);
        for (int w = 0; w < 3; w++) {
            set_text(S.row_ch[j][w], wheel[w]);
            /* a letter in a fixed-width cell, so the row doesn't shift as the wheel turns */
            int word = strlen(wheel[1]) > 1;   /* Results, Done, space: alone, small */
            const lv_font_t *f = wheel_font(w == 1 && !word);
            if (lv_obj_get_style_text_font(S.row_ch[j][w], 0) != f) lv_obj_set_style_text_font(S.row_ch[j][w], f, 0);
            int cw = word ? (w == 1 ? LV_SIZE_CONTENT : 0) : lv_font_get_line_height(f) * 3 / 4;
            if (lv_obj_get_style_width(S.row_ch[j][w], 0) != cw) lv_obj_set_width(S.row_ch[j][w], cw);
        }
        meta[0] = '\0';
    }
    /* room for the meta: only what it takes. (A column 70 px wide was
     * kept on every row, whatever the meta: a name was cut short beside a
     * count of one digit, a setting's name beside "Off".) */
    int meta_w = 0;
    lv_point_t sz = {0, 0};
    if (S.slot_mark[j] && !typing && meta[0]) {   /* on the card: "⤓ · 40 min left" (it read as the download's time) */
        char was[sizeof meta];
        snprintf(was, sizeof was, "%s", meta);
        snprintf(meta, sizeof meta, "\xC2\xB7 %s", was);
    }
    if (meta[0] && !typing) {
        sz.x = text_w_kept(meta, ROW_VFONT);
        if (sz.x + 18 + meta_in > meta_w) meta_w = sz.x + 18 + meta_in;
    }
    int tr = g_look->list.text_right;          /* ([list] text_right: the row's words and value end that much sooner) */
    if (lv_obj_get_style_translate_x(S.row_meta[j], 0) != -meta_in - tr) lv_obj_set_style_translate_x(S.row_meta[j], -meta_in - tr, 0);
    if (S.slot_mark[j] && !typing) {          /* on the card: the mark, just before the meta */
        int mx = ROW_W - 10 - tr - (meta[0] ? sz.x + MARK_GAP : 0) - MARK_PX;
        if (lv_image_get_src(S.row_mark[j]) != on_card_mark()) lv_image_set_src(S.row_mark[j], on_card_mark());
        set_x_if(S.row_mark[j], mx);
        show(S.row_mark[j], 1);
        if (meta[0]) { if (sz.x + 18 + MARK_PX + MARK_GAP > meta_w) meta_w = sz.x + 18 + MARK_PX + MARK_GAP; }
        else meta_w = MARK_PX + 18;
    }
    if (meta_w) meta_w += tr;
    int line = !typing && library_backed(l->kind) && library_row_shows_artist(lview(l)) &&
               artists_on;
    /* Search: an album found is drawn as in Albums; a song has its artist
     * after its title the same way, and keeps its length at the right */
    char by[160] = "";
    const char *after = meta;                  /* what follows the title on the line */
    int keep_meta = 0;
    if (l->kind == L_SEARCH && i > 0 && !typing) {
        int64_t rid;
        int kind = search_kind(i - 1, &rid);
        lib_track_t st;
        if (kind == 1) line = meta[0] && artists_on;
        else if (kind == 2 && S.lib && rid >= 0 && library_track(S.lib, rid, &st) == 0 && st.artist[0]) {
            snprintf(by, sizeof by, "%s", st.artist);
            after = by;
            keep_meta = meta[0] != '\0';
            line = 1;
        }
    }
    /* a list of songs by several artists (a playlist, the queue, favourites ...): the
     * same, the artist after the title in the smaller size and the artist's colour */
    if (title_len && !typing) {
        snprintf(by, sizeof by, "%s", main + title_len + 4);
        main[title_len] = '\0';
        after = by;
        keep_meta = meta[0] != '\0';
        line = 1;
    }
    int is_artist = line;                      /* (an album's artist or a song's, so far: not Home's song, nor About's value) */
    /* Home: the song (station, episode) that's on after "Now playing" */
    if (l->kind == L_HOME && S.home[i] == H_NOWPLAYING && S.now.active && S.now.track.title[0]) {
        snprintf(by, sizeof by, "%s", S.now.track.title);
        after = by;
        line = 1;
    }
    /* About: a value that leaves the row's name no room (a wide font:
     * Pixel Pastel showed "Ve..." beside a version, "..." beside the
     * clock). The name in full and the value after it on one line, cut
     * at its end; the selected row scrolls, as an album's does. */
    if (!line && !typing && l->kind == L_ABOUT && meta[0] && !S.slot_mark[j]) {
        if (text_w_kept(main, ROW_FONT) > ROW_W - x - (meta_w ? meta_w : 10 + tr)) line = 1;
    }
    S.line_on[j] = line;
    S.la_artist[j] = is_artist;
    show(S.row_line[j], line);
    show(S.row_lbl[j], !line);
    show(S.row_meta[j], !line || keep_meta);
    if (line) {   /* an album: its title and artist on one line */
        int lw = ROW_W - x - (keep_meta ? meta_w : 10 + tr);
        int same = text_is(S.row_lt[j], main) && text_is(S.row_la[j], after) &&
                   lv_obj_get_style_x(S.row_line[j], 0) == x && lv_obj_get_style_width(S.row_line[j], 0) == lw;   /* (its box's, as set
                                             below: line_width is the room inside an indent, never lw with one) */
        if (keep_meta) set_text(S.row_meta[j], meta);
        if (!same || !lv_anim_get(S.row_line[j], line_scroll_cb)) {   /* (a scrolling one left to scroll) */
            S.line_tw[j] = text_w_kept(main, lv_obj_get_style_text_font(S.row_lt[j], 0));   /* (the selected row's may be bold) */
            S.line_aw[j] = after[0] ? text_w_kept(after, ROW_VFONT) : 0;
            set_pos_width(S.row_line[j], x, 0, lw);
            set_text(S.row_lt[j], main);
            set_text(S.row_la[j], after);
            lv_anim_delete(S.row_line[j], line_scroll_cb);
            line_layout(j);
        }
        return;
    }
    lv_anim_delete(S.row_line[j], line_scroll_cb);   /* (one that scrolled, now hidden) */
    /* The name's room: changed only where its text needs it. A label's width set
     * lays its text out at once and again when the screen is laid out (LVGL), as
     * well as for the text itself: every row of Songs, its room changing with the
     * width of its length, laid its title out three times at each turn of the
     * wheel. A text narrower than the room it has and the room it would have is
     * drawn the same in either (left-aligned, on one line), and keeps its room. */
    int lw = ROW_W - x - (typing ? WHEEL_W + 10 + tr : meta[0] ? meta_w : 10 + tr), had = lv_obj_get_style_width(S.row_lbl[j], 0);
    /* (measured as the label draws it: the selected row's may be bold, bigger or indented, [selection]) */
    if (had != lw && had > 0 &&
        text_w_kept(main, lv_obj_get_style_text_font(S.row_lbl[j], 0)) + lv_obj_get_style_pad_left(S.row_lbl[j], 0) < LV_MIN(had, lw))
        lw = had;
    set_pos_width(S.row_lbl[j], x, 0, lw);
    set_text(S.row_lbl[j], main);
    set_text(S.row_meta[j], meta);
}

/* ---------- rows moved with what they show ----------
 * A turn of the wheel that scrolls a list moves every row by one and brings
 * one new: the rows were all filled again (each one's words from the library,
 * its picture, its labels laid out), 25-34 ms a step on the H2 with 50,000
 * songs, more than a fast spin's 30 ms between steps (2026-11-30). Now the
 * rows still shown keep what they show: their objects change places (every
 * per-slot array turned by the same count, each row moved to its new place)
 * and only the slots that come in are filled. Only where nothing else about
 * the list changed (fill_sig the same but for top and sel), in the library's
 * lists, whose rows say only what the library says (their words, the playing
 * mark: fill_sig has the song and the library's generation). */
static void rot_slots(void *arr, size_t elem, int d)
{
    unsigned char tmp[SLOTS_MAX * sizeof(lv_obj_t *) * LAYOUT_MAX_DECOR];   /* (the largest: a slot's decorations) */
    unsigned char *a = arr;
    int n = SLOTS;
    for (int j = 0; j < n; j++) memcpy(tmp + (size_t)j * elem, a + (size_t)(((j + d) % n + n) % n) * elem, elem);
    memcpy(a, tmp, (size_t)n * elem);
}

int rows_move(int d)
{
    int n = SLOTS, ad = d < 0 ? -d : d;
    if (d == 0 || ad >= n) return 0;
#define FITS(f) _Static_assert(sizeof S.f[0] <= sizeof(lv_obj_t *) * LAYOUT_MAX_DECOR && \
                           sizeof S.f / sizeof S.f[0] == SLOTS_MAX, "rot_slots' room");
    SLOT_FIELDS(FITS)
#undef FITS
    /* the covers' pixels go with their rows (each image shows its own slot's: &S.cov_dsc[j], cov_slot(j)) */
    if (g_cov) {
        size_t sb = g_cov->slot_bytes;
        unsigned char *t = malloc((size_t)ad * sb);
        if (!t) return 0;
        if (d > 0) {                               /* up: slot j takes slot j + d's */
            memcpy(t, g_cov->slot, (size_t)ad * sb);
            memmove(g_cov->slot, g_cov->slot + (size_t)ad * sb, (size_t)(n - ad) * sb);
            memcpy(g_cov->slot + (size_t)(n - ad) * sb, t, (size_t)ad * sb);
        } else {
            memcpy(t, g_cov->slot + (size_t)(n - ad) * sb, (size_t)ad * sb);
            memmove(g_cov->slot + (size_t)ad * sb, g_cov->slot, (size_t)(n - ad) * sb);
            memcpy(g_cov->slot, t, (size_t)ad * sb);
        }
        free(t);
    }
#define ROT(f) rot_slots(S.f, sizeof S.f[0], d);
    SLOT_FIELDS(ROT)
#undef ROT
    rot_slots(g_kw_of, sizeof g_kw_of[0], d);      /* (the words each row was filled with go with it) */
    for (int j = 0; j < n; j++) {
        int from = ((j + d) % n + n) % n, dy = (j - from) * ROW_PITCH;
        lv_obj_set_y(S.row[j], j * ROW_PITCH);
        for (int k = 0; k < g_look->n && k < LAYOUT_MAX_DECOR; k++)
            if (S.row_deco[j][k]) lv_obj_set_y(S.row_deco[j][k], lv_obj_get_style_y(S.row_deco[j][k], 0) + dy);
        lv_obj_set_user_data(S.row_line[j], (void *)(intptr_t)j);   /* (line_scroll_cb's slot) */
        if (g_cov && S.row_cov[j]) {
            lv_image_cache_drop(&S.cov_dsc[j]);
            if (lv_image_get_src(S.row_cov[j]) != &S.cov_dsc[j] && S.cov_dsc[j].data) lv_image_set_src(S.row_cov[j], &S.cov_dsc[j]);
        }
    }
    return 1;
}

void fill_slots(const level_t *l, int n)
{
    struct page_ctx c;
    page_ctx_of(l, n, &c);
    for (int j = 0; j < SLOTS; j++) fill_slot(l, n, j, &c);
    S.colored_slot = -1;  /* force recolouring: contents changed */
}

/* ---------- the rows' and the selection's look ---------- */

#define LOOK_RGB(what) layout_rgb(g_look->list.what, T())

/* The typing row's letters: the wheel's own large (the title's size), those
 * beside it small; in rows too low for those, the row's own sizes */
const lv_font_t *wheel_font(int big)
{
    const lv_font_t *f = big ? S.f->title : S.f->meta;
    /* (in rows as high as Fathom's own they are what they always were: a pixel font's line is higher than its letters) */
    return ROW_H >= 38 || lv_font_get_line_height(f) <= ROW_H ? f : big ? ROW_FONT : ROW_VFONT;
}

/* The bar that shows where the selection is in a long list (a list's or a tiled
 * Home's), as its layout's [scrollbar] says */
void posbar_style(lv_obj_t *o, const layout_t *l)
{
    fill(o, layout_rgb(l->list.sb_color, T()));
    lv_obj_set_style_bg_opa(o, (lv_opa_t)(l->list.sb_opacity * 255 / 100), 0);
    lv_obj_set_style_radius(o, lay_radius(l->list.sb_radius), 0);
    if (l->list.sb_across) {                    /* (across: its top and thickness fixed, its left and length placed) */
        lv_obj_set_y(o, l->list.sb_y);
        lv_obj_set_height(o, l->list.sb_w);
        return;
    }
    lv_obj_set_x(o, pane_posbar_x(l));          /* (left of Home's pane, when it is at the right) */
    lv_obj_set_width(o, l->list.sb_w);
}

/* ...and where it is: as long as the part that shows (shown of all, rows of a list
 * or of tiles), as far down as the selection's (at, of all), in the room down to
 * the list's foot (bottom: a footer's room); across, along its track, as long as
 * its thumb or the part that shows. Moved only when it changes: an idle list isn't
 * redrawn. */
void posbar_place(lv_obj_t *o, const layout_t *l, int shown, int all, int at, int bottom)
{
    if (l->list.sb_across) {
        int len = l->list.sb_len, w = l->list.sb_thumb ? l->list.sb_thumb : len * shown / all;
        if (w < POSBAR_MIN && w < len) w = len < POSBAR_MIN ? len : POSBAR_MIN;
        int x = l->list.sb_x + (int)((int64_t)(len - w) * at / (all - 1));
        if (x != lv_obj_get_style_x(o, 0)) lv_obj_set_x(o, x);
        if (w != lv_obj_get_style_width(o, 0)) lv_obj_set_width(o, w);
        return;
    }
    int track = AREA_H - bottom - 2 * POSBAR_PAD, h = track * shown / all;
    if (h < POSBAR_MIN) h = POSBAR_MIN;
    int y = POSBAR_PAD + (int)((int64_t)(track - h) * at / (all - 1));
    if (y != lv_obj_get_style_y(o, 0)) lv_obj_set_y(o, y);
    if (h != lv_obj_get_style_height(o, 0)) lv_obj_set_height(o, h);
}

lay_sliced_t g_sel_sliced, g_tile_sliced;   /* [selection] slice: its picture stretched to the selection's size */

/* A layout's selection (a list's or a tiled Home's): from edge to edge (a bar), or
 * inside the margins (a pill) */
int sel_bar_of(const layout_t *l)
{
    return l->list.sel_style == LSEL_BAR || (l->list.sel_style == LSEL_THEME && T()->selection_bar);
}

static int sel_bar(void) { return sel_bar_of(g_look); }

/* ...its corners: the layout's, or the theme's (square on a bar) */
int sel_radius(const layout_t *l, int bar)
{
    const theme_t *t = T();
    int sr = l->list.sel_radius;
    return sr == LAYOUT_RADIUS_THEME ? (t->corner == THEME_CORNER_ROUND && !bar ? t->radius : 0) : lay_radius(sr);
}

/* ...a line, not a fill: round it (outline), or under it (underline), in the selection's colour */
int sel_line(const layout_t *l)
{
    return l->list.sel_style == LSEL_OUTLINE || l->list.sel_style == LSEL_UNDERLINE || l->list.sel_style == LSEL_LINES ||
           l->list.sel_style == LSEL_NONE;   /* (none: no fill and no line) */
}

void sel_line_style(lv_obj_t *o, const layout_t *l)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(o, C(layout_rgb(l->list.sel_bg, T())), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(o, l->list.sel_style == LSEL_OUTLINE ? LV_BORDER_SIDE_FULL
                                    : l->list.sel_style == LSEL_LINES ? LV_BORDER_SIDE_TOP | LV_BORDER_SIDE_BOTTOM
                                    : l->list.sel_style == LSEL_NONE ? LV_BORDER_SIDE_NONE : LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_post(o, true, 0);   /* (over what the row says, inside its edge) */
}

/* A selection that is no picture (the rows', a tile's): its fill ([selection] bg, bg_to) and corners, and
 * its line where it is one (round it, or under it). A tile's is made new each time; the rows' is styled
 * again as lists change, and takes a line's width off itself (rows_style). */
void sel_style(lv_obj_t *sel, const layout_t *l, int bar)
{
    const theme_t *t = T();
    int line = sel_line(l);
    fill(sel, layout_rgb(l->list.sel_bg, t));
    fill_to(sel, l->list.sel_bg_to.set && !line, layout_rgb(l->list.sel_bg_to, t), l->list.sel_grad_h);   /* ([selection] bg_to) */
    lv_obj_set_style_radius(sel, sel_radius(l, bar), 0);
    if (line) {
        lv_obj_set_style_border_width(sel, l->list.sel_line, 0);
        sel_line_style(sel, l);
    }
}

/* The rows' and the selection's look, from the theme and the list's layout: after they are made (rows_build) */

void rows_style(void)
{
    const theme_t *t = T();
    /* the selection: a pill inside the margins, or a bar edge to edge (square) */
    int bar = sel_bar(), bx = 0, pw = bar ? UI_W : ROW_W;
    if (bar) pane_bar_span(g_look, &bx, &pw);   /* (Home's [pane]: the bar beside it, not under it) */
    lv_obj_set_x(S.pill, bar ? bx : ROW_MARGIN);
    lv_obj_set_width(S.pill, pw);
    lv_obj_set_x(S.pill_notch[1], pw - STEP);
    lv_obj_set_x(S.pill_notch[3], pw - STEP);
    int line = sel_line(g_look);
    sel_style(S.pill, g_look, bar);
    if (!line || S.pill_img) lv_obj_set_style_border_width(S.pill, 0, 0);   /* (no line; none round a picture) */
    if (S.pill_img) {
        lv_obj_set_style_bg_opa(S.pill, LV_OPA_TRANSP, 0);   /* (the selection is a picture) */
        const lv_image_dsc_t *src = lay_picture(g_look, g_look->list.sel_image);
        if (g_look->list.sel_slice && lay_slice(&g_sel_sliced, src, pw, ROW_H, g_look->list.sel_slice) == 0)
            lv_image_set_src(S.pill_img, &g_sel_sliced.dsc);   /* (stretched to the selection, once) */
    }
    for (int k = 0; k < 4; k++) {
        fill(S.pill_notch[k], layout_rgb(g_look->bg, t));
        show(S.pill_notch[k], t->corner == THEME_CORNER_STEPPED && !bar && !S.pill_img && !line);
    }
    /* a line at the selection's edge, and at the playing row's */
    int ew = g_look->list.sel_edge_w;
    lv_obj_set_size(S.pill_edge, ew, ROW_H);
    lv_obj_set_x(S.pill_edge, g_look->list.sel_edge == LEDGE_RIGHT ? pw - ew : 0);
    fill(S.pill_edge, LOOK_RGB(sel_edge_color));
    show(S.pill_edge, g_look->list.sel_edge != LEDGE_NONE);
    int mw = g_look->list.mark_edge_w;
    for (int r = 0; r < SLOTS; r++) {
        lv_obj_set_size(S.row_medge[r], mw, ROW_H);
        lv_obj_set_x(S.row_medge[r], g_look->list.mark_edge == LEDGE_RIGHT ? ROW_W - mw : 0);
    }
    show(S.pill_cursor, t->cursor_arrow);
    style_label(S.pill_cursor, &lv_font_montserrat_14, LOOK_RGB(selected_color));
    posbar_style(S.posbar, g_look);
    S.text_x0 = g_look->list.text_left != LAYOUT_TEXT_LEFT_STD ? g_look->list.text_left : t->cursor_arrow ? 24 : 10;

    for (int r = 0; r < SLOTS; r++) {
        lv_obj_set_style_radius(S.row_dot[r], LV_RADIUS_CIRCLE, 0);
        fill(S.row_dot[r], LOOK_RGB(mark_color));
        style_label(S.row_lbl[r], ROW_FONT, LOOK_RGB(color));
        style_label(S.row_meta[r], ROW_VFONT, LOOK_RGB(value_color));
        style_label(S.row_lt[r], ROW_FONT, LOOK_RGB(color));
        style_label(S.row_la[r], ROW_VFONT, LOOK_RGB(value_color));
        /* one line each (cut with "...", never wrapped), on one baseline */
        int lt = lv_font_get_line_height(ROW_FONT), la = lv_font_get_line_height(ROW_VFONT);
        int yt = (ROW_H - lt) / 2, base = yt + lt - ROW_FONT->base_line;
        lv_obj_set_height(S.row_lt[r], lt);
        lv_obj_set_height(S.row_la[r], la);
        if (two_lines()) {                 /* "detail = below": the two lines together in the row's middle */
            yt = (ROW_H - lt - la) / 2;
            lv_obj_set_y(S.row_lt[r], yt);
            lv_obj_set_y(S.row_la[r], yt + lt);
        } else {
            lv_obj_set_y(S.row_lt[r], yt);
            lv_obj_set_y(S.row_la[r], base - (la - ROW_VFONT->base_line));
        }
        S.line_on[r] = 0;          /* (laid out again with the new fonts) */
        style_label(S.row_icon[r], S.f->icon ? S.f->icon : ROW_FONT, LOOK_RGB(icon_color));
        if (S.row_num[r]) style_label(S.row_num[r], ROW_VFONT, LOOK_RGB(value_color));
        for (int w = 0; w < 3; w++) style_label(S.row_ch[r][w], w == 1 ? wheel_font(1) : wheel_font(0), LOOK_RGB(value_color));
    }
    S.colored_slot = -1;
}

/* The rows and the selection's parts, made for the list's measures now (S.geo):
 * when a theme is applied, and when a list with other measures than the last
 * one's is shown (a theme's Home with rows of its own). What the old rows held
 * goes with them. */

/* A row's box or picture that is not on the selected row (when = !selected: a
 * line between rows, a stripe) is not drawn inside the selection either. The
 * selection is drawn behind the rows, so while it slid between rows, or the
 * rows slid under it, a neighbour's line showed through it. Such a box is drawn
 * a part at a time, in the parts of it outside the selection (up to four). */
int off_when_selected(const layout_elem_t *e)
{
    for (int i = 0; i < e->n_when; i++)
        if (e->when[i].flag == LF_selected && e->when[i].neg) return 1;
    return 0;
}

/* r = where a and b overlap; 0 if they don't (LVGL's own is private) */
static int area_and(lv_area_t *r, const lv_area_t *a, const lv_area_t *b)
{
    lv_area_t o = {LV_MAX(a->x1, b->x1), LV_MAX(a->y1, b->y1), LV_MIN(a->x2, b->x2), LV_MIN(a->y2, b->y2)};
    if (o.x1 > o.x2 || o.y1 > o.y2) return 0;
    *r = o;
    return 1;
}

/* The selection's area where it covers the object o, 0 if it covers none of it */
static int pill_over(lv_obj_t *o, lv_area_t *p)
{
    if (lv_obj_has_flag(S.pill, LV_OBJ_FLAG_HIDDEN)) return 0;
    lv_area_t a;
    lv_obj_get_coords(S.pill, p);
    lv_obj_get_coords(o, &a);
    return area_and(&a, &a, p);
}

void deco_cover_cb(lv_event_t *e)
{
    lv_area_t p;
    if (pill_over(lv_event_get_current_target_obj(e), &p))
        lv_event_set_cover_res(e, LV_COVER_RES_NOT_COVER);   /* (the selection behind it shows) */
}

void deco_draw_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target_obj(e);
    lv_area_t p, a;
    if (!pill_over(o, &p)) return;                 /* drawn as any box */
    lv_obj_get_coords(o, &a);
    lv_area_t part[4];
    int n = 0;
    if (a.y1 < p.y1) part[n++] = (lv_area_t){a.x1, a.y1, a.x2, p.y1 - 1};            /* above it */
    if (a.y2 > p.y2) part[n++] = (lv_area_t){a.x1, p.y2 + 1, a.x2, a.y2};            /* below it */
    int32_t y1 = LV_MAX(a.y1, p.y1), y2 = LV_MIN(a.y2, p.y2);
    if (a.x1 < p.x1) part[n++] = (lv_area_t){a.x1, y1, p.x1 - 1, y2};                /* beside it */
    if (a.x2 > p.x2) part[n++] = (lv_area_t){p.x2 + 1, y1, a.x2, y2};
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t clip = layer->_clip_area;
    for (int i = 0; i < n; i++)
        if (area_and(&layer->_clip_area, &clip, &part[i])) lv_obj_event_base(NULL, e);
    layer->_clip_area = clip;
    lv_event_stop_processing(e);                   /* (drawn: not again whole) */
}

/* The rows' fonts, and behind the list its colour or a picture of the theme's, for g_look */
void rows_fonts_bg(void)
{
    g_row_font = lay_font(g_look->list.font, g_look->list.font_px, g_look->list.face);
    g_row_vfont = lay_font(g_look->list.value_font, g_look->list.value_font_px, g_look->list.face);
    /* [selection] bold and size: the selected row's name in the font's heavier cut, at its own size
     * (none to be had: as the others) */
    g_row_bfont = NULL;
    if ((g_look->list.sel_bold || g_look->list.sel_size) && S.hooks.font_px) {
        int role = g_look->list.font, px = role == LFONT_PX ? g_look->list.font_px : role < 5 ? S.f->px[role] : S.f->value_px;
        if (g_look->list.sel_size) px = g_look->list.sel_size;
        g_row_bfont = px ? S.hooks.font_px(T(), px, g_look->list.sel_bold ? LFACE_BOLD : g_look->list.face) : NULL;
    }
    fill(S.list, layout_rgb(g_look->bg, T()));
    fill_to(S.list, g_look->bg_to.set, layout_rgb(g_look->bg_to, T()), g_look->grad_h);   /* ([screen] bg_to) */
    const lv_image_dsc_t *back = lay_picture(g_look, g_look->image);
    if (back) lv_image_set_src(S.list_bg, back);
    show(S.list_bg, back != NULL);
}

/* The layout's own playing mark ([list] mark_image): its picture now, which paused is the other one if the
 * layout has one (mark_paused). Where that one can't be had, the playing one all the same, on rows as on
 * tiles (a row kept the picture it had: none, in a list first shown while paused). */
const lv_image_dsc_t *mark_picture(const layout_t *l)
{
    if (!S.now.playing && l->list.mark_paused) {
        const lv_image_dsc_t *mi = lay_picture(l, l->list.mark_paused);
        if (mi) return mi;
    }
    return lay_picture(l, l->list.mark_image);
}

/* Colour every row; `sel_slot` is the row the pill is over (text flips as the pill arrives). */
void color_slots(int sel_slot)
{
    /* the states every screen has, for the layout's boxes, pictures and colours (and the
     * playing mark's picture while paused: a pause of the player's own, at the queue's end,
     * the headphones out, had the rows' colours kept and the playing picture with them) */
    layout_flags_t common = g_look->n || g_look->list.n_state || g_look->list.mark_paused ? states_now() : 0;
    /* (coloured again when the selection moved, or a state the rows may follow changed: playing, charging ...) */
    if (sel_slot == S.colored_slot && common == S.colored_common) return;
    S.colored_common = common;
    const theme_t *t = T();
    uint32_t ink = LOOK_RGB(color), val = LOOK_RGB(value_color), ico = LOOK_RGB(icon_color), mark = LOOK_RGB(mark_color),
             on = LOOK_RGB(selected_color), art = LOOK_RGB(artist_color);
    /* (the artist after a name: artist_color, unless the layout said value_color and not it: then that, in its states) */
    int art_own = g_look->list.artist_said || !g_look->list.value_said;
    for (int j = 0; j < SLOTS; j++) {
        int sel = j == sel_slot, acc = S.slot_accent[j];
        layout_flags_t flags = item_flags(common, sel, S.slot_playing[j], (S.stack[S.depth - 1].top + j - 1) & 1, S.slot_opens[j]);
        if (g_look->list.n_state) {                  /* the list's colours in this row's states ("color.current = signal") */
            ink = layout_rgb(layout_list_color(g_look, LLC_COLOR, flags), t);
            val = layout_rgb(layout_list_color(g_look, LLC_VALUE, flags), t);
            ico = layout_rgb(layout_list_color(g_look, LLC_ICON, flags), t);
            mark = layout_rgb(layout_list_color(g_look, LLC_MARK, flags), t);
        }
        row_sel_look(j, sel);                        /* ([selection] bold and indent) */
        set_text_color(S.row_lbl[j], C(sel ? on : acc ? t->signal : ink));
        set_text_color(S.row_meta[j], C(sel ? on : acc ? t->signal : val));
        /* (a key's name in a row, "Play: 7 days": the accent, but on the highlighted row the row's
         * own colour: the highlight is the accent) */
        lv_label_set_mark_plain(S.row_lbl[j], sel);
        lv_label_set_mark_plain(S.row_meta[j], sel);
        set_text_color(S.row_lt[j], C(sel ? on : ink));
        set_text_color(S.row_la[j], C(sel ? on : S.la_artist[j] && art_own ? art : val));
        if (S.row_num[j]) set_text_color(S.row_num[j], C(sel ? on : val));
        set_text_color(S.row_icon[j], C(sel ? on : acc ? t->signal : ico));
        lv_color_t ic = C(sel ? on : acc ? t->signal : ico);
        if (!lv_color_eq(lv_obj_get_style_image_recolor(S.row_picon[j], 0), ic))
            lv_obj_set_style_image_recolor(S.row_picon[j], ic, 0);
        if (!lv_color_eq(lv_obj_get_style_image_recolor(S.row_mark[j], 0), ic))
            lv_obj_set_style_image_recolor(S.row_mark[j], ic, 0);
        for (int w = 0; w < 3; w++) set_text_color(S.row_ch[j][w], C(sel ? on : w == 1 ? ink : val));
        for (int k = 0; k < 3; k++) fill(S.row_eq[j][k], sel ? on : mark);
        /* the playing dot: on the selection too, in its text colour (hidden there, Home's
         * "Now playing" row was left with neither its icon nor the dot) */
        fill(S.row_dot[j], sel ? on : mark);
        show(S.row_dot[j], S.slot_playing[j] && !g_look->list.no_mark && !t->playing_equalizer && !g_look->list.mark_image);
        /* the layout's own playing mark: its picture (paused, the other if it has one), a line at the row's edge */
        if (g_look->list.mark_image) {
            const lv_image_dsc_t *mi = mark_picture(g_look);
            if (mi && lv_image_get_src(S.row_mimg[j]) != mi) lv_image_set_src(S.row_mimg[j], mi);
        }
        if (g_look->list.mark_edge) {
            fill(S.row_medge[j], sel ? on : mark);
            show(S.row_medge[j], S.slot_playing[j]);
        }
        /* the layout's boxes and pictures in this row: shown in their states */
        for (int k = 0; k < g_look->n && k < LAYOUT_MAX_DECOR; k++)
            lay_deco_apply(S.row_deco[j][k], g_look, &g_look->el[k], flags, &S.deco_file[j][k], S.slot_shown[j]);
    }
    S.colored_slot = sel_slot;
}

/* ...a row's: one that fits it (LAYOUT_ICON_IMAGE_W_MAX across, the row's height down), or NULL */
static const lv_image_dsc_t *row_icon_picture(int pic)
{
    const lv_image_dsc_t *d = g_look->list.no_icons ? NULL : icon_picture(g_look, pic);
    return d && (int)d->header.w <= LAYOUT_ICON_IMAGE_W_MAX && (int)d->header.h <= ROW_H ? d : NULL;
}

/* The rows' icons' column: ICON_W, or as wide as the layout's widest picture that fits a row (the names
 * in line, whichever icons have pictures). Worked out once for a layout. */
static int icon_col(void)
{
    static const layout_t *look;
    static int gen = -1, w = ICON_W;
    if (look == g_look && gen == S.theme_gen) return w;
    look = g_look;
    gen = S.theme_gen;
    w = ICON_W;
    for (int k = 0; k < PIXEL_ICON_N; k++) {
        const lv_image_dsc_t *d = row_icon_picture(k);
        if (d && (int)d->header.w > w) w = (int)d->header.w;
    }
    return w;
}

static void recolor_opa_if(lv_obj_t *o, lv_opa_t opa)
{
    if (lv_obj_get_style_image_recolor_opa(o, 0) != opa) lv_obj_set_style_image_recolor_opa(o, opa, 0);
}

/* A row's icon column: Home's items (and Settings > Interface > Home screen items)
 * an icon each, Playlists' smart ones and yours, Search's kinds of result, a show or
 * station without a picture (blank); the playing mark in its place on the row that
 * plays (the equalizer, the dot, the layout's picture), centred in the icons' column.
 * *x moves past it. */
void slot_icon(const level_t *l, int i, int j, int playing, int blank, int *x)
{
    /* the playing mark ([list] mark = no: none, the row's colour in its current state tells it) */
    int marked = playing && !g_look->list.no_mark;
    const lv_image_dsc_t *mimg = marked ? lay_picture(g_look, g_look->list.mark_image) : NULL;   /* (the layout's picture for it) */
    int eq = marked && T()->playing_equalizer && !mimg;
    int hid = l->kind == L_HOME ? S.home[i] : l->kind == L_HOME_EDIT ? S.home_order[i] : -1;
    if (hid == H_PACKS) hid = H_UPDATE;        /* (the offer of packs: the update's icon) */
    uint32_t cp = hid < 0 ? 0 : home_icon_cp(hid);
    int pic = hid;
    if (l->kind == L_PLAYLISTS && i < l->items.n) {      /* Playlists: smart ones apart from yours */
        int smart = l->items.ids[i] < 0;
        cp = smart ? SMART_ICON : HOME_ICON[H_PLAYLISTS];
        pic = smart ? PIXEL_SMART : H_PLAYLISTS;
    }
    if (l->kind == L_SEARCH) {                 /* Search: Home's icon for what each result is, and its own on the typing row */
        int64_t rid;
        int kind = i > 0 ? search_kind(i - 1, &rid) : -1;
        pic = i == 0 ? H_SEARCH : kind == 0 ? H_ARTISTS : kind == 1 ? H_ALBUMS : H_SONGS;
        cp = HOME_ICON[pic];
    }
    if (l->kind == L_HOME_EDIT && S.moving && i == l->sel) { cp = MOVE_ICON; pic = PIXEL_MOVE; }   /* (being moved: arrows up and down) */
    if (blank) {                               /* Podcasts, Radio: a row without a picture: Search's icon to find some, else the list's own */
        pic = i == 0 ? H_SEARCH : l->kind == L_RADIO ? H_RADIO : H_PODCASTS;
        cp = HOME_ICON[pic];
    }
    /* the layout's own picture for it ([icon_images]), where it fits the row: in place of Fathom's */
    const lv_image_dsc_t *own = row_icon_picture(pic);
    /* (an icon only in a row as high as it is: a layout's low rows go without) */
    /* ([list] icons = no: rows of text alone) */
    int pix = !own && pic >= 0 && !g_look->list.no_icons && T()->icons_pixel && PIXEL_ICON_GRID * PIXEL_ICON_SCALE <= ROW_H;
    int glyph = !own && pic >= 0 && !g_look->list.no_icons && !T()->icons_pixel && S.f->icon && (ROW_H >= 38 || lv_font_get_line_height(S.f->icon) <= ROW_H + 4);
    int col = pix || glyph || blank || own;   /* (a picture's place kept, icon or not: the names in line) */
    int colw = blank ? S.cov_size : icon_col();   /* (the pictures' column: the icon in its middle) */
    for (int k = 0; k < 3; k++) {          /* three bars, 11 px across */
        show(S.row_eq[j][k], eq);
        lv_obj_set_x(S.row_eq[j][k], *x + (col ? (colw - 11) / 2 : 0) + k * 4);
    }
    lv_obj_set_x(S.row_dot[j], *x + (col ? (colw - 8) / 2 : 0));
    show(S.row_mimg[j], mimg != NULL);
    if (mimg) {
        int iw = (int)mimg->header.w, ih = (int)mimg->header.h;
        lv_obj_set_pos(S.row_mimg[j], *x + (col ? (colw - iw) / 2 : 0), (ROW_H - ih) / 2);
    }
    show(S.row_icon[j], glyph && !marked);
    show(S.row_picon[j], (pix || own) && !marked);
    if (own && !marked) {                      /* (tint = no: as it is; yes: in the icons' colour, color_slots) */
        if (lv_image_get_src(S.row_picon[j]) != own) lv_image_set_src(S.row_picon[j], own);
        recolor_opa_if(S.row_picon[j], g_look->icon_tint ? LV_OPA_COVER : LV_OPA_TRANSP);
        set_x_if(S.row_picon[j], *x + (colw - (int)own->header.w) / 2);
    }
    if (glyph && !marked) {
        char u[5];
        utf8_of(cp, u);
        set_text(S.row_icon[j], u);
        set_x_if(S.row_icon[j], *x + (colw - ICON_W) / 2);
    }
    if (pix && !marked) {
        const lv_image_dsc_t *img = pixel_icon(pic);
        if (lv_image_get_src(S.row_picon[j]) != img) lv_image_set_src(S.row_picon[j], img);
        recolor_opa_if(S.row_picon[j], LV_OPA_COVER);
        set_x_if(S.row_picon[j], *x + (colw - PIXEL_ICON_GRID * PIXEL_ICON_SCALE) / 2);
    }
    if (col) *x += colw + ICON_GAP;
    else if (mimg) *x += (int)mimg->header.w + 6;
    else if (eq) *x += 18;
    else if (marked) *x += 14;
    /* a list to pick one from (themes, EQs): the mark's room on every row,
     * so the one marked doesn't stand in from the others */
    else if ((l->kind == L_THEMES || l->kind == L_EQ) && !g_look->list.no_mark) {
        const lv_image_dsc_t *mp = lay_picture(g_look, g_look->list.mark_image);
        *x += mp ? (int)mp->header.w + 6 : T()->playing_equalizer ? 18 : 14;
    }
}

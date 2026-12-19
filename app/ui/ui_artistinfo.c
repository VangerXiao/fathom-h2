/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Artist info: who an artist is, looked up online (net/artistinfo.h) from an
 * artist's menu: their picture across the top, fading into the screen, their
 * name over it, then what Wikipedia says and where it's all from. The wheel
 * scrolls it.
 *
 * Album info, from an album's menu or a song's, is the same screen: the
 * album's own cover as the library has it (no picture is fetched), its title
 * and who it's by beside it, what it is and its year, then the article, its
 * genres and label, and where it's all from.
 *
 * <Menu> on the screen: Look up again (what's kept on the card isn't read:
 * asked afresh), and when it shows somebody, Not the right artist (album):
 * that one is passed over from then on, and the next of the name looked
 * for (net/artistinfo.h).
 *
 * Asked for with Wi-Fi off, or not connected yet: the screen opens all the
 * same, at once (after "Turn on Wi-Fi", when it was off: WT_AI,
 * ai_then_run), says it's waiting for Wi-Fi, and makes the lookup itself
 * once it has connected (ai_poll). At first the lookup was kept and the
 * screen opened only then: for the seconds between, the list it was asked
 * from was shown again, with nothing to say a page was coming (the owner,
 * 2026-12-15: "it's not clear that it will load"). */
#include "ui/ui_internal.h"
#include "library/keys.h"   /* key_is_various */

#define AI_PIC_FADE 32                     /* the picture's row its fade starts at */
#define AI_PAD      12
#define AI_STEP     26                     /* a turn of the wheel, in pixels */
#define AL_COVER_Y  10                     /* an album's cover: from the top, and from its title beside it */
#define AL_COVER_GAP 10

static ai_req_t g_req;                     /* the lookup shown (asked again as it is when it failed) */
static ai_info_t g_info;                   /* its answer, while it's on the screen */
static int g_progress = -1;                /* what the screen says it's at, while it looks */
static int64_t g_album;                    /* the album it's about (0: an artist's) */
static int g_how;                          /* how it was asked (AI_*): the way it's asked again when it failed */
/* The screen waits for Wi-Fi before it asks (1, since g_wait_at), or has
 * given that up (2); 0: asked, and ai_state says where it is */
static int g_wait;
static uint32_t g_wait_at;
static int g_on_its_way;                   /* ("Turn on Wi-Fi" was just chosen: it's waited for, not asked for again) */
enum { AI_ST_WAIT = -4, AI_ST_NO_WIFI = -5 };   /* the screen's own states, beside ai_state's */
/* What "Turn on Wi-Fi?" was asked for (WT_AI): 1 an artist's page, 2 an
 * album's (id), 3 the page that's open, asked again (how) */
static struct {
    int what, credited, how;
    int64_t id;
} g_then;

/* The picture's shape: an artist's across the screen, an album's cover as the library keeps it */
static void ai_px_shape(int album)
{
    int w = album ? LIB_ART_LARGE : UI_W, h = album ? LIB_ART_LARGE : AI_PIC_H;
    lv_image_cache_drop(&S.ai_dsc);
    image_dsc(&S.ai_dsc, LV_COLOR_FORMAT_RGB565, w, h, S.ai_px, (size_t)w * h * sizeof *S.ai_px);
}

static int ai_px_make(void)
{
    if (!S.ai_px) S.ai_px = malloc((size_t)UI_W * AI_PIC_H * sizeof *S.ai_px);
    S.ai_dsc.data = (const uint8_t *)S.ai_px;
    return S.ai_px ? 0 : -1;
}

/* The screen put away: the lookup dropped, the picture's pixels and the
 * text's copies given back */
void artist_info_free(void)
{
    ai_close();
    if (S.ai_px) {
        lv_image_cache_drop(&S.ai_dsc);
        show(S.ai_img, 0);
        free(S.ai_px);
        S.ai_px = NULL;
        S.ai_dsc.data = NULL;
    }
    for (int i = 0; i < AI_PARAS; i++) set_text(S.ai_para[i], "");
    set_text(S.ai_more, "");
    set_text(S.ai_credit, "");
    S.ai_drawn = -9;
    g_album = 0;
    g_wait = 0;
}

/* Where the screen is: ai_state's, or waiting for Wi-Fi, or that given up */
static int page_state(void)
{
    return g_wait == 1 ? AI_ST_WAIT : g_wait == 2 ? AI_ST_NO_WIFI : ai_state();
}

/* The network, for a lookup that isn't kept on the card (net_or_wait) */
static int ai_net(const char *need) { return net_or_wait(WT_AI, need, g_on_its_way); }

static void ai_wait(void)
{
    g_wait = 1;
    g_wait_at = lv_tick_get();
}

/* "Group · Lisbon, Portugal · since 1998": what there is of it */
static void facts_line(const ai_info_t *in, char *out, size_t cap)
{
    static const char *const KIND[] = {"Person", "Group", "Orchestra", "Choir"};
    char years[48] = "";
    const char *kind = "";
    for (size_t i = 0; i < sizeof KIND / sizeof *KIND; i++)
        if (!strcmp(in->kind, KIND[i])) kind = tr(KIND[i]);
    if (in->begin[0] && in->end[0]) snprintf(years, sizeof years, "%s\xe2\x80\x93%s", in->begin, in->end);   /* 1926–1991 */
    else if (in->begin[0]) tr_fill(years, sizeof years, !strcmp(in->kind, "Person") ? "born %s" : "since %s", in->begin, NULL);
    else if (in->end[0]) tr_fill(years, sizeof years, "until %s", in->end, NULL);
    const char *part[] = {kind, in->area, years};
    size_t o = 0;
    out[0] = '\0';
    for (int i = 0; i < 3; i++) {
        if (!part[i][0]) continue;
        int w = snprintf(out + o, cap - o, "%s%s", o ? " \xc2\xb7 " : "", part[i]);
        if (w < 0 || (size_t)w >= cap - o) { out[o] = '\0'; break; }
        o += (size_t)w;
    }
}

/* An album's: who it's by (as the answer credits them, else as the library
 * does), what it is and its year: "Nirvana · Studio album · 1991"; beside
 * its cover, where a line is a few words wide, each on a line of its own */
static void album_facts(const ai_info_t *in, int lines, char *out, size_t cap)
{
    char by[160];
    snprintf(by, sizeof by, "%s", in->by[0] ? in->by : g_req.name);
    if (by[0] >= 'a' && by[0] <= 'z') by[0] = (char)(by[0] - 'a' + 'A');      /* (Wikidata's "various artists") */
    const char *part[] = {by, in->kind[0] ? tr(in->kind) : "", in->begin};
    size_t o = 0;
    out[0] = '\0';
    for (int i = 0; i < 3; i++) {
        if (!part[i][0]) continue;
        int w = snprintf(out + o, cap - o, "%s%s", !o ? "" : lines ? "\n" : " \xc2\xb7 ", part[i]);
        if (w < 0 || (size_t)w >= cap - o) { out[o] = '\0'; break; }
        o += (size_t)w;
    }
}

/* The top of an album's: its cover at the left, its title and facts beside
 * it; without a cover, the title at the top. The row the text starts at. */
static int lay_out_album_top(const ai_info_t *in, int pic)
{
    char line[400];
    int x = pic ? AI_PAD + LIB_ART_LARGE + AL_COVER_GAP : AI_PAD, w = UI_W - AI_PAD - x;
    int y = pic ? AL_COVER_Y : 8;
    show(S.ai_img, pic);
    lv_obj_set_pos(S.ai_img, AI_PAD, AL_COVER_Y);
    /* (its title as the library has it: the one the listener knows it by) */
    lv_label_set_long_mode(S.ai_name, LV_LABEL_LONG_WRAP);    /* (beside the cover it's a few words wide: on as many lines as it needs) */
    lv_obj_set_width(S.ai_name, w);
    set_text(S.ai_name, g_req.album);
    lv_obj_set_pos(S.ai_name, x, y);
    lv_obj_update_layout(S.ai_name);
    y += lv_obj_get_height(S.ai_name) + 4;
    album_facts(in, pic, line, sizeof line);
    lv_obj_set_width(S.ai_facts, w);
    set_text(S.ai_facts, line);
    show(S.ai_facts, line[0] != 0);
    if (line[0]) {
        lv_obj_set_pos(S.ai_facts, x, y);
        lv_obj_update_layout(S.ai_facts);
        y += lv_obj_get_height(S.ai_facts);
    }
    if (pic && y < AL_COVER_Y + LIB_ART_LARGE) y = AL_COVER_Y + LIB_ART_LARGE;
    return y + (pic ? 12 : 8);
}

/* The answer's texts into their labels, each under the last: the body's
 * height, and how far it scrolls */
static void lay_out(const ai_info_t *in, int pic)
{
    char line[400];
    int w = UI_W - 2 * AI_PAD, y;
    if (g_album) y = lay_out_album_top(in, pic);
    else {
        show(S.ai_img, pic);
        lv_obj_set_pos(S.ai_img, 0, 0);
        lv_label_set_long_mode(S.ai_name, LV_LABEL_LONG_DOT);
        lv_obj_set_width(S.ai_name, w);
        set_text(S.ai_name, in->name);
        lv_obj_update_layout(S.ai_name);
        int name_h = lv_obj_get_height(S.ai_name);
        /* the name over the picture's end, where it has faded; without one, at the top */
        y = pic ? AI_PIC_H - name_h + 6 : 8;
        lv_obj_set_pos(S.ai_name, AI_PAD, y);
        y += name_h + 2;
        facts_line(in, line, sizeof line);
        lv_obj_set_width(S.ai_facts, w);
        set_text(S.ai_facts, line);
        show(S.ai_facts, line[0] != 0);
        if (line[0]) {
            lv_obj_set_pos(S.ai_facts, AI_PAD, y);
            lv_obj_update_layout(S.ai_facts);
            y += lv_obj_get_height(S.ai_facts);
        }
        y += 8;
    }
    /* the article, a label a paragraph (the ones off the screen aren't laid
     * out line by line at every turn of the wheel); past AI_PARAS, the rest
     * in the last. Without an article: the few words that tell it from others, if any. */
    const char *p = in->text[0] ? in->text : in->about;
    for (int i = 0; i < AI_PARAS; i++) {
        const char *end = i < AI_PARAS - 1 ? strchr(p, '\n') : NULL;
        size_t n = end ? (size_t)(end - p) : strlen(p);
        char *one = n ? malloc(n + 1) : NULL;
        if (one) { memcpy(one, p, n); one[n] = '\0'; }
        set_text(S.ai_para[i], one ? one : "");
        free(one);
        show(S.ai_para[i], one != NULL);
        if (one) {
            lv_obj_set_pos(S.ai_para[i], AI_PAD, y);
            lv_obj_update_layout(S.ai_para[i]);
            y += lv_obj_get_height(S.ai_para[i]) + 8;
        }
        p += n;
        if (*p == '\n') p++;
    }
    /* genres, and what's here by them (an album's: its label, and its songs here) */
    char more[400] = "", albums[64] = "";
    size_t o = 0;
    if (in->genres[0]) {
        tr_fill(line, sizeof line, "Genres: %s", in->genres, NULL);
        o += (size_t)snprintf(more + o, sizeof more - o, "%s", line);
    }
    if (g_album && in->label[0] && o < sizeof more - 120) {
        tr_fill(line, sizeof line, "Label: %s", in->label, NULL);
        o += (size_t)snprintf(more + o, sizeof more - o, "%s%s", o ? "\n" : "", line);
    }
    int n_here = 0;
    if (g_album && S.lib) {
        lib_list_t songs;
        memset(&songs, 0, sizeof songs);
        if (library_list(S.lib, LIB_ALBUM_TRACKS, g_album, &songs) >= 0) { n_here = songs.n; library_list_free(&songs); }
    } else if (S.lib) {
        int own = 0, credited = 0;
        library_artist_counts(S.lib, S.ai_artist, &own, &credited);
        n_here = S.ai_credited ? credited : own;
    }
    if (n_here > 0 && o < sizeof more - 80) {
        tr_num(albums, sizeof albums, g_album ? (n_here == 1 ? "On this player: %s song" : "On this player: %s songs")
                                              : n_here == 1 ? "On this player: %s album" : "On this player: %s albums", n_here);
        snprintf(more + o, sizeof more - o, "%s%s", o ? "\n" : "", albums);
    }
    set_text(S.ai_more, more);
    show(S.ai_more, more[0] != 0);
    if (more[0]) {
        lv_obj_set_pos(S.ai_more, AI_PAD, y + 2);
        lv_obj_update_layout(S.ai_more);
        y += lv_obj_get_height(S.ai_more) + 12;
    }
    /* where it's from: the article's and the picture's credits (theirs by
     * their licences), and whose the facts are. A licence's name starts its line: in
     * the middle of one it was cut at its dot ("CC BY-SA 4." and "0" below) */
    char credit[900] = "";
    o = 0;
    if (in->text[0]) {
        tr_fill(line, sizeof line, "Text: Wikipedia, \xe2\x80\x9c%s\xe2\x80\x9d", in->title, NULL);
        o += (size_t)snprintf(credit + o, sizeof credit - o, "%s\nCC BY-SA 4.0\n", line);
    } else {
        /* (one that couldn't be asked isn't kept: the next time asks again) */
        o += (size_t)snprintf(credit + o, sizeof credit - o, "%s\n",
                              in->partial ? tr("Wikipedia didn't answer: open this again later")
                                          : tr("No Wikipedia article found"));
    }
    if (pic && !g_album && o < sizeof credit - 420) {       /* (an album's cover is the library's own) */
        if (in->credit[0]) {
            tr_fill(line, sizeof line, "Picture: %s", in->credit, NULL);
            o += (size_t)snprintf(credit + o, sizeof credit - o, "%s\n", line);
        }
        tr_fill(line, sizeof line, in->credit[0] ? "%s, via Wikimedia Commons" : "Picture: %s, via Wikimedia Commons",
                in->licence[0] ? in->licence : "Wikipedia", NULL);
        o += (size_t)snprintf(credit + o, sizeof credit - o, "%s\n", line);
    }
    if (o < sizeof credit - 120) {
        o += (size_t)snprintf(credit + o, sizeof credit - o, "%s",
                              !strcmp(in->facts, "wikidata") ? tr("Facts: Wikidata") : tr("Facts: MusicBrainz"));
        if (in->fetched[0]) {
            tr_fill(line, sizeof line, "Looked up %s", in->fetched, NULL);
            snprintf(credit + o, sizeof credit - o, "\n%s", line);
        }
    }
    set_text(S.ai_credit, credit);
    lv_obj_set_pos(S.ai_credit, AI_PAD, y);
    lv_obj_set_width(S.ai_credit, w);
    lv_obj_update_layout(S.ai_credit);
    y += lv_obj_get_height(S.ai_credit) + 12;
    lv_obj_set_height(S.ai_body, y > AREA_H ? y : AREA_H);
    S.ai_max = y > AREA_H ? y - AREA_H : 0;
}

void render_ai(void)
{
    int st = page_state();
    char head[136];
    snprintf(head, sizeof head, "\xe2\x80\xb9 %s", S.stack[S.depth - 1].title);   /* "‹ Artist" */
    hdr_title(head);
    if (st != S.ai_drawn) {
        S.ai_drawn = st;
        S.ai_scroll = 0;
        if (st == 1 && ai_get(&g_info) == 0) {
            int pic = g_album ? S.lib && ai_px_make() == 0 && library_art(S.lib, g_album, LIB_ART_LARGE, S.ai_px) == 0
                              : g_info.has_picture && ai_px_make() == 0 && ai_picture(S.ai_px) == 1;
            ai_px_shape(g_album != 0);
            if (pic) {
                lv_image_cache_drop(&S.ai_dsc);
                lv_image_set_src(S.ai_img, &S.ai_dsc);
                lv_obj_invalidate(S.ai_img);
            }
            lay_out(&g_info, pic);
        }
        const char *status = st == 0 ? tr("Looking\xE2\x80\xA6") : st == -2 || st == AI_ST_NO_WIFI ? tr("Couldn't look it up")
                           : st == -3 ? tr("Nothing found") : st == AI_ST_WAIT ? tr("Waiting for Wi-Fi") : "";
        set_text(S.ai_status, status);
        /* (nobody else: after "Not the right artist"; <Menu> > Look up again starts over) */
        int others = st == -3 && ai_skipped() > 0;
        if (st != 0) set_text(S.ai_note, st == -2 ? tr("No network, or no answer")
                                       : st == AI_ST_WAIT ? tr("Looked up once it has connected")
                                       : st == AI_ST_NO_WIFI ? tr("Couldn't connect: Settings > Wi-Fi")
                                       : others ? (g_album ? tr("No other album of this name was found") : tr("Nobody else of this name was found"))
                                       : st == -3 ? (g_album ? tr("No album of this name was found") : tr("No artist of this name was found")) : "");
        set_text(S.ai_hint, st == -2 || st == AI_ST_NO_WIFI ? tr_keys("<Play> tries again") : others ? tr_keys("<Menu>: look up again")
                          : st == -3 ? tr_keys("<Back>: done") : "");
        show(S.ai_body, st == 1);
        show(S.ai_status, st != 1);
        show(S.ai_note, st != 1);
        show(S.ai_hint, st != 1);
    }
    /* while it looks: what it's at. A first lookup is five or six answers,
     * and when it's MusicBrainz that must say who it is (Wikidata didn't),
     * MusicBrainz turns away many of its searches (busy: said from the third
     * time, net/artistinfo.c): 10 to 25 s on the H2 then, which a bare
     * "Looking..." left unexplained */
    if (st == 0) {
        int again = 0, stage = ai_progress(&again);
        g_progress = stage * 2 + again;
        set_text(S.ai_note, again ? (stage == 4 ? tr("MusicBrainz is busy: asking again") : tr("No answer yet: asking again"))
                          : stage == 1 ? (g_album ? tr("Asking Wikidata about this album") : tr("Asking Wikidata who this is"))
                          : stage == 4 ? (g_album ? tr("Asking MusicBrainz about this album") : tr("Asking MusicBrainz who this is"))
                          : stage == 2 ? tr("Reading Wikipedia")
                          : stage == 3 ? tr("Getting the picture") : "");
    }
    if (S.ai_scroll > S.ai_max) S.ai_scroll = S.ai_max;
    if (lv_obj_get_y(S.ai_body) != -S.ai_scroll) lv_obj_set_y(S.ai_body, -S.ai_scroll);
}

/* An artist's menu > Artist info */
void artist_info_open(int64_t artist, int credited)
{
    ai_req_t r;
    lib_list_t albums;
    memset(&r, 0, sizeof r);
    if (!S.lib || library_artist_name(S.lib, artist, r.name, sizeof r.name) || !r.name[0]) {
        ui_toast("It has no name to look for", 2500);
        return;
    }
    /* an album of theirs, to tell them from others of the name: one they're
     * the album artist of, else one they're credited on */
    for (int v = 0; v < 2 && !r.album[0]; v++) {
        memset(&albums, 0, sizeof albums);
        if (library_list(S.lib, v ? LIB_CREDIT_ALBUMS : LIB_ARTIST_ALBUMS, artist, &albums) < 0) continue;
        for (int i = 0; i < albums.n && !r.album[0]; i++) library_album_name(S.lib, albums.ids[i], r.album, sizeof r.album);
        library_list_free(&albums);
    }
    r.w = UI_W;
    r.h = AI_PIC_H;
    r.fade_from = AI_PIC_FADE;
    r.bg = T()->bg;
    if (stack_full()) return;
    /* (what's kept on the card needs no network) */
    int net = 1;
    if (!ai_kept(r.name)) {
        g_then.what = 1;
        g_then.id = artist;
        g_then.credited = credited;
        if (!(net = ai_net("Artist info needs Wi-Fi"))) return;
        g_then.what = 0;
    }
    if (net == 1 && ai_ask(&r, AI_KEPT)) { ui_toast("Can't look artists up here", 2000); return; }
    g_wait = 0;
    if (net == 2) ai_wait();
    g_req = r;
    g_how = AI_KEPT;
    g_album = 0;
    S.ai_artist = artist;
    S.ai_credited = credited;
    S.ai_drawn = -9;
    S.ai_scroll = S.ai_max = 0;
    if (!push(L_ARTIST_INFO, r.name, 0)) { ai_close(); g_wait = 0; }
}

/* An album's menu, or a song's > Album info: the same screen, about the album */
void album_info_open(int64_t album)
{
    ai_req_t r;
    lib_album_t a;
    memset(&r, 0, sizeof r);
    if (!S.lib || library_album_info(S.lib, album, &a) || !a.title[0]) {
        ui_toast("It has no name to look for", 2500);
        return;
    }
    r.is_album = 1;
    snprintf(r.album, sizeof r.album, "%s", a.title);
    /* (one by various artists is looked for by its title alone) */
    if (a.artist[0] && !key_is_various(a.artist)) snprintf(r.name, sizeof r.name, "%s", a.artist);
    if (stack_full()) return;
    int net = 1;
    if (!ai_album_kept(r.name, r.album)) {
        g_then.what = 2;
        g_then.id = album;
        if (!(net = ai_net("Album info needs Wi-Fi"))) return;
        g_then.what = 0;
    }
    if (net == 1 && ai_ask(&r, AI_KEPT)) { ui_toast("Can't look albums up here", 2000); return; }
    g_wait = 0;
    if (net == 2) ai_wait();
    g_req = r;
    g_how = AI_KEPT;
    g_album = album;
    S.ai_artist = 0;
    S.ai_credited = 0;
    S.ai_drawn = -9;
    S.ai_scroll = S.ai_max = 0;
    if (!push(L_ARTIST_INFO, r.album, 0)) { ai_close(); g_album = 0; g_wait = 0; }
}

/* The screen's lookup made again: afresh (AI_AGAIN), or passing over the one shown (AI_NOT_THIS) */
static void ai_again(int how)
{
    int net;
    g_then.what = 3;
    g_then.how = how;
    if (!(net = ai_net(g_album ? "Album info needs Wi-Fi" : "Artist info needs Wi-Fi"))) return;
    g_then.what = 0;
    if (net == 1 && ai_ask(&g_req, how)) return;
    g_wait = 0;
    if (net == 2) ai_wait();          /* (asked, how, once Wi-Fi has connected: ai_poll) */
    g_how = how;
    S.ai_drawn = -9;
    S.ai_scroll = S.ai_max = 0;
}

/* The screen's menu. What it offers: 0 nothing (it's looking), 1 Look up
 * again, 2 that and Not the right one (somebody is shown); *album: which it's about */
int artist_info_menu(int *album)
{
    int st = page_state();
    if (album) *album = g_album != 0;
    return st == 1 ? 2 : st == -2 || st == -3 || st == AI_ST_NO_WIFI ? 1 : 0;
}

void artist_info_again(int not_this) { ai_again(not_this ? AI_NOT_THIS : AI_AGAIN); }

/* "Turn on Wi-Fi" was chosen, for what was asked here: the screen at once,
 * waiting for Wi-Fi (the question is put away: what it was asked over is on
 * top again). From Now Playing: opened over it, and <Back> goes back to it. */
void ai_then_run(void)
{
    int what = g_then.what, np = S.now_playing_view, depth = S.depth;
    g_then.what = 0;
    g_on_its_way = 1;
    if (what == 3) {                              /* (the page's own Look up again) */
        if (!np && S.stack[S.depth - 1].kind == L_ARTIST_INFO) ai_again(g_then.how);
    } else if (what == 1 || what == 2) {
        S.now_playing_view = 0;
        if (what == 1) artist_info_open(g_then.id, g_then.credited);
        else album_info_open(g_then.id);
        if (np && S.depth > depth) S.stack[S.depth - 1].back_to_np = 1;
        else if (np) S.now_playing_view = 1;
    }
    g_on_its_way = 0;
}

/* Its keys: the wheel scrolls; Play asks again when it couldn't be looked up. 1: taken */
int artist_info_key(ui_key_t k)
{
    switch (k) {
    case UI_KEY_UP: S.ai_scroll = S.ai_scroll > AI_STEP ? S.ai_scroll - AI_STEP : 0; return 1;
    case UI_KEY_DOWN: S.ai_scroll = S.ai_scroll + AI_STEP < S.ai_max ? S.ai_scroll + AI_STEP : S.ai_max; return 1;
    case UI_KEY_OK:
        if (g_wait == 2) ai_again(g_how);          /* (Wi-Fi waited for again, or asked for) */
        else if (!g_wait && ai_state() == -2) ai_ask(&g_req, g_how);
        return 1;
    default: return 0;
    }
}

/* Every 100 ms: the lookup's answer when it comes. 1 while waiting. */
int ai_poll(void)
{
    level_t *l = &S.stack[S.depth - 1];
    if (l->kind != L_ARTIST_INFO) return 0;
    /* waiting for Wi-Fi: asked as soon as the network can be used; given up after a while, and said */
    if (g_wait == 1) {
        char why[96];
        if (!S.hooks.radio_ready || S.hooks.radio_ready(why, sizeof why) == 0) g_wait = ai_ask(&g_req, g_how) ? 2 : 0;
        else if (lv_tick_elaps(g_wait_at) >= NET_WAIT_MS) g_wait = 2;
    }
    if (g_wait) {
        if (page_state() != S.ai_drawn && !S.now_playing_view) render(R_CONTENT);
        return g_wait == 1;
    }
    int st = ai_state(), again = 0, progress = ai_progress(&again) * 2;
    progress += again;
    if ((st != S.ai_drawn || (st == 0 && progress != g_progress)) && !S.now_playing_view) render(R_CONTENT);
    return st == 0;
}

/* (the checks: what the screen says) */
const char *ui_test_ai_note(void) { return lv_label_get_text(S.ai_note); }

const char *ui_test_ai(int *state, int *max_scroll, int *picture)
{
    if (state) *state = S.ai_drawn;
    if (max_scroll) *max_scroll = S.ai_max;
    if (picture) *picture = S.ai_px != NULL && !lv_obj_has_flag(S.ai_img, LV_OBJ_FLAG_HIDDEN);
    return S.ai_drawn == 1 ? lv_label_get_text(S.ai_credit) : lv_label_get_text(S.ai_status);
}

int ui_test_ai_scroll(void) { return S.ai_scroll; }

const char *ui_test_ai_text(int which)
{
    return lv_label_get_text(which == 0 ? S.ai_name : which == 1 ? S.ai_facts : S.ai_more);
}

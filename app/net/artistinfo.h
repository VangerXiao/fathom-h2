/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * About an artist, looked up online when asked (Artist info, in an artist's
 * menu, a song's, an album's): who it is (the kind, where and when, its
 * genres), and what Wikipedia says, with its picture.
 *
 * Wikidata first (since 2026-12-15): its search for the name among the
 * entries that have a MusicBrainz artist id (so: musical artists), those
 * whose name or other name is that very name. One: that is who. Several
 * (there are three Nirvanas): the one Wikidata has an album of that title
 * by, the album being one of theirs from the library; or the first of them
 * when the album is by a band whose name begins with theirs. Then the entry's own
 * facts, the names of the places and genres it points to, and its article
 * in Wikipedia: the opening paragraphs and the leading picture (free ones
 * only: Wikipedia's own default), whose author and licence are asked for
 * too, to be shown with it. Five or six answers, none of them
 * MusicBrainz's.
 *
 * MusicBrainz is the way when Wikidata's isn't: it knows nobody of that
 * name (small acts; a name that is several together), several and none by
 * the album, or it didn't answer. As before then: an album of theirs from
 * the library is looked up and the artist taken from it; without one, or
 * when MusicBrainz doesn't know the album, the artist of that very name it
 * ranks first. A name that is several together ("Ana Brisa con Farol
 * Quartet") is the first of them: the first the album credits, or the one
 * named before the word that joins them when the album credits that one,
 * or when it's two words or more (one word alone is anybody's). The album
 * also says which artist a short name is: the library's "Brahms", on an
 * album MusicBrainz credits to Johannes Brahms. MusicBrainz has no text and
 * no pictures: it names the artist's Wikidata entry, which names the
 * article.
 *
 * Why Wikidata first: MusicBrainz turns away a share of all searches to
 * lighten its load (HTTP 503, "x-ratelimit-who: search-shed": 21 of 36 on
 * 2026-12-15, every one of the owner's lookups on the H2), each of its
 * answers waits for its turn (cf_mb_begin: once every 1.1 s, shared with
 * the cover finder), and its "busy" is asked again up to eight times: a
 * first lookup took 9 to 14 s on the H2, where an answer from Wikidata or
 * Wikipedia takes 0.6 s. Wikidata's query service (SPARQL) would give the
 * facts in one answer, but 2 of 8 questions got "502 Bad Gateway" that day:
 * it isn't used. A whole entry is what's read instead: 20 KB for most, 400
 * KB for the most written about (ANSWER_MAX).
 *
 * What's sent, and only when asked for: the artist's name to Wikidata; an
 * album's title too when several have the name; both to MusicBrainz when
 * it's asked; and Fathom's name, as they all ask. What comes back is kept
 * on the card (the folder given to ai_start: a text file and the picture
 * as fetched), so the next time needs no network.
 *
 * An album the same way (Album info, in an album's menu, a song's): Wikidata's
 * search for its title and its artist's name together among the entries that
 * have a MusicBrainz release group id (albums, EPs, singles), those called
 * exactly so (edition notes apart: "(Remastered)"), an album before a single
 * of its name; the entry says what it is, who it's by, when it came out, on
 * what label, its genres, and names its article; one that names somebody
 * else as who it's by is passed over. No picture is fetched: the screen has
 * the album's own cover. When Wikidata doesn't say (no such title with that
 * name: classical albums, titles written another way), MusicBrainz: its
 * album search, the album's own answer by id for its genres and its Wikidata
 * entry, then the article. An album by various artists is looked for by its
 * title alone, and taken only when one album is called so.
 *
 * One worker thread; one lookup at a time, the last one asked.
 *
 * What's kept is what was answered whole: when a part couldn't be asked (the
 * network went, Wikipedia didn't answer), what there is is shown and nothing
 * is kept, so the next time asks again.
 *
 * The wrong one of a name ("Not the right artist", "Not the right album" in
 * the screen's menu): the one shown is passed over from then on, by its
 * Wikidata entry and its MusicBrainz id, both kept with the answer (ai_skip_t,
 * the "not=" lines of its file), and the lookup is made again: the next of
 * the name Wikidata has, then MusicBrainz's. The answer it was goes from the
 * card as it's said (a file of the ones it isn't alone: the lookup is made
 * whenever it's next asked, if this one doesn't end). When there is nobody
 * else, that is what's kept ("none=1"), and said without asking again;
 * "Look up again" from there starts over, with nobody passed over.
 */
#ifndef FATHOM_ARTISTINFO_H
#define FATHOM_ARTISTINFO_H

#include <stddef.h>
#include <stdint.h>

#include "net/http.h"

#define AI_TEXT_MAX 6000

typedef struct {
    int  album;               /* 1: an album's (name its title, kind "Studio album", begin its year; by and label below) */
    char name[160];           /* as Wikidata writes it in English, or MusicBrainz */
    char kind[24];            /* "Person", "Group", "Orchestra"... ("": not said) */
    char about[96];           /* a few words to tell it from others ("American rock band", "US jazz trumpeter") */
    char area[64];            /* where it began, or where it is from */
    char begin[8], end[8];    /* years ("": not said) */
    char genres[128];         /* the three most named, "jazz, hard bop, fado" */
    char mbid[40];
    char qid[24];             /* its Wikidata entry ("": none known; none in what was kept before 0.29) */
    char lang[8];             /* the Wikipedia the text is from ("en"; "": no text) */
    char title[200];          /* the article's */
    char credit[160];         /* the picture's author, as its page names them ("": not said) */
    char licence[48];         /* ...and its licence, "CC BY-SA 2.0" ("": not said) */
    char fetched[12];         /* the day it was looked up, 2026-12-14 ("": the clock wasn't set) */
    char facts[12];           /* where the facts are from: "wikidata"; "" is MusicBrainz (as all were at first) */
    char by[160];             /* an album's: who it's by, as they're credited ("": not said) */
    char label[64];           /* ...and its record label ("": not said) */
    int  has_picture;
    int  partial;             /* a part of it couldn't be asked (shown as it is, not kept) */
    char text[AI_TEXT_MAX];   /* the article's opening, paragraphs apart by \n ("": none) */
} ai_info_t;

/* A lookup: the artist's name, an album of theirs (may be ""), and the
 * picture wanted: w x h (RGB565), fading into bg (0xRRGGBB) from row
 * fade_from down to its last. is_album: the album itself is what's looked
 * up, by that artist ("" when it's by various or nobody named); no picture. */
typedef struct {
    char name[256], album[256];
    int is_album;
    int w, h, fade_from;
    uint32_t bg;
} ai_req_t;

/* The ones it isn't, as the owner said of what was shown: Wikidata entries
 * ("Q123") and MusicBrainz ids. Full, the oldest makes way. */
#define AI_SKIP_MAX 12
typedef struct { int n; char id[AI_SKIP_MAX][40]; } ai_skip_t;
int  ai_skip_has(const ai_skip_t *skip, const char *id);   /* (skip NULL, id "": 0) */
void ai_skip_add(ai_skip_t *skip, const char *id);         /* ("" or there already: nothing) */

/* ---------- the parts that don't need the network (tests) ---------- */

/* Wikidata's way. A search's address: the artists called name (by NULL), or
 * the albums called name by the artist whose entry is by ("Q11649"). */
void ai_wd_find_url(const char *name, const char *by, char *out, size_t cap);
void ai_wd_entity_url(const char *qid, char *out, size_t cap);
/* One found: its entry, and Wikidata's few words about it */
typedef struct { char qid[24], about[96]; } ai_cand_t;
/* A search's answer: those whose name, or one of whose other names, is name
 * (title: compared as album titles are, edition notes apart), the ones
 * Wikidata ranks first into out (up to max). How many there are in all. */
int  ai_wd_matches(const char *json, size_t len, const char *name, int title, ai_cand_t *out, int max);
/* ...and those not called name whose name, or other name, begins with it,
 * a word ending there ("Bob Marley & The Wailers" for "Bob Marley": the
 * band an artist's albums are under). Only for a name of two words or more
 * (0 otherwise: "Queen" isn't Queen Latifah's band). */
int  ai_wd_near(const char *json, size_t len, const char *name, ai_cand_t *out, int max);
/* What an entry points to, whose names are asked for next: where it began
 * (and a second place, for when the first is a hospital), its country, its
 * genres, what it is ("symphony orchestra") */
typedef struct { char place[24], place2[24], land[24], genre[3][24], kind[3][24]; } ai_wd_refs_t;
/* An entry's answer into info (name, years, mbid; kind "Person" for a
 * human), what it points to into refs, its article's title in English
 * Wikipedia into title ("" without one). 0, -1. */
int  ai_wd_parse_entity(const char *json, size_t len, const char *qid, ai_info_t *info, ai_wd_refs_t *refs,
                        char *title, size_t tcap);
/* The address that asks refs' names; how many it asks for (0: none, no address) */
int  ai_wd_labels_url(const ai_wd_refs_t *refs, char *out, size_t cap);
/* ...and their answer into info: area, genres, and the kind of one that
 * isn't a person (Orchestra, Choir, else Group). json may be NULL (the
 * names couldn't be asked): the kind alone, as far as it's known. */
void ai_wd_apply_labels(const char *json, size_t len, const ai_wd_refs_t *refs, ai_info_t *info);

/* An album, Wikidata's way. The search's address: title, with artist's name when it has one ("": by title alone). */
void ai_wd_album_url(const char *title, const char *artist, char *out, size_t cap);
/* Its answer: those called title (as ai_wd_matches, edition notes apart), an
 * album before a single or a song of its name, up to max. How many in all. */
int  ai_wd_albums(const char *json, size_t len, const char *title, ai_cand_t *out, int max);
/* ...and those not called so whose name is the title with a subtitle after
 * it ("Legend – The Best of Bob Marley and The Wailers" for "Legend"): taken
 * only when they say they're the artist's, or, for an album by nobody named,
 * when it's the only one. */
int  ai_wd_albums_under(const char *json, size_t len, const char *title, ai_cand_t *out, int max);
/* What an album's entry points to: who it's by, its label, genres, what it is ("studio album", "album") */
typedef struct { char by[2][24], label[24], genre[3][24], kind[3][24]; } ai_wd_album_refs_t;
/* An entry's answer (ai_wd_entity_url's) into info (album 1, name, begin its
 * first year, mbid its release group's), refs, and its article's title. 0, -1. */
int  ai_wd_parse_album(const char *json, size_t len, const char *qid, ai_info_t *info, ai_wd_album_refs_t *refs,
                       char *title, size_t tcap);
int  ai_wd_album_labels_url(const ai_wd_album_refs_t *refs, char *out, size_t cap);
/* The names into info (by, label, genres, kind). 2: it says it's artist's
 * album; 1: it doesn't say whose (or artist is ""); 0: it names who it's by
 * and artist isn't one of them. json may be NULL (the names couldn't be
 * asked): 1. */
int  ai_wd_apply_album_labels(const char *json, size_t len, const ai_wd_album_refs_t *refs, ai_info_t *info, const char *artist);
/* Whether by is artist: the same name, or one's words within the other's
 * ("Bob Marley" and "Bob Marley & The Wailers") */
int  ai_by_matches(const char *by, const char *artist);
/* An album, MusicBrainz's way: the album in an album search's answer
 * (ai_album_url's) by that artist ("": anyone's), its facts into info (name,
 * by, kind, begin) and its id into rgid (40 bytes); the address of its own
 * answer, and that answer's genres into info and Wikidata entry into qid. */
int  ai_pick_album(const char *json, size_t len, const char *artist, const char *album, ai_info_t *info, char *rgid);
/* ...passing over the albums in skip (NULL: none) */
int  ai_pick_album_not(const char *json, size_t len, const char *artist, const char *album, const ai_skip_t *skip,
                       ai_info_t *info, char *rgid);
void ai_rg_url(const char *rgid, char *out, size_t cap);
int  ai_parse_rg(const char *json, size_t len, ai_info_t *info, char *qid);

/* MusicBrainz's way. */
void ai_album_url(const char *name, const char *album, char *out, size_t cap);
void ai_search_url(const char *name, char *out, size_t cap);
void ai_artist_url(const char *mbid, char *out, size_t cap);
void ai_wikidata_url(const char *qid, char *out, size_t cap);
void ai_wiki_url(const char *lang, const char *title, char *out, size_t cap);
void ai_credit_url(const char *lang, const char *file, char *out, size_t cap);
/* The artist called name in an album search's answer (of the album of that
 * title: credited by that name; or the first of several it names together;
 * or one whose name has its words), or in an artist search's (of that very
 * name, or with it among its other names): its id into mbid (40 bytes).
 * 0, -1 (none). */
int  ai_pick_from_albums(const char *json, size_t len, const char *name, const char *album, char *mbid);
int  ai_pick_from_artists(const char *json, size_t len, const char *name, char *mbid);
/* ...passing over the artists in skip (NULL: none) */
int  ai_pick_from_albums_not(const char *json, size_t len, const char *name, const char *album, const ai_skip_t *skip,
                             char *mbid);
int  ai_pick_from_artists_not(const char *json, size_t len, const char *name, const ai_skip_t *skip, char *mbid);
/* The first of several named together ("Ana Brisa con Farol Quartet", "A & B",
 * "A feat. B"): what comes before the first word that joins two names. 0;
 * -1 when the name has no such word (or nothing before it). */
int  ai_lead_name(const char *name, char *out, size_t cap);
/* An artist's own answer into info (name, kind, about, area, years, genres,
 * mbid) and its Wikidata entry into qid (24 bytes, "" if it names none). 0, -1. */
int  ai_parse_artist(const char *json, size_t len, ai_info_t *info, char *qid);
/* Wikidata's answer: the article's title in lang's Wikipedia. 0, -1 (none). */
int  ai_parse_sitelink(const char *json, size_t len, const char *lang, char *title, size_t cap);
/* Wikipedia's answer: the opening text (its paragraphs a line break apart, a
 * pronunciation in phonetic letters taken out of its first brackets), the
 * picture's address and its file's name ("" for an article without one).
 * 0, -1 (no such article). */
int  ai_parse_wiki(const char *json, size_t len, char *text, size_t tcap, char *image, size_t icap,
                   char *file, size_t fcap);
/* (apart for the tests: an opening's pronunciation in phonetic letters taken out) */
void ai_drop_pronunciation(char *text);
/* The picture's author (as text, its page's links and tags dropped) and its
 * licence's short name. 0; -1 when the answer has neither. */
int  ai_parse_credit(const char *json, size_t len, char *who, size_t wcap, char *licence, size_t lcap);
/* What's kept for an artist: its file's name in dir (ext "txt" or "jpg");
 * for an album by that artist ("": various, or none), album its title. */
void ai_cache_path(const char *dir, const char *name, const char *ext, char *out, size_t cap);
void ai_album_cache_path(const char *dir, const char *artist, const char *album, char *out, size_t cap);
int  ai_save(const char *path, const ai_info_t *info);
int  ai_load(const char *path, ai_info_t *info);
/* ...with the ones it isn't. Saved with info NULL, no answer: nobody else
 * was found (nobody_else), or it isn't looked up yet. Loaded: 0 an answer,
 * 1 nobody else, 2 only the ones it isn't (to be looked up), -1 nothing
 * kept; skip is filled in each case (emptied for -1). */
int  ai_save_not(const char *path, const ai_info_t *info, const ai_skip_t *skip, int nobody_else);
int  ai_load_not(const char *path, ai_info_t *info, ai_skip_t *skip);

/* ---------- the worker ---------- */

/* Fetching and downloading: http_get_public and http_download_public_cap
 * (2 MB, for a picture asked 320 pixels wide) unless replaced (the simulator
 * and the tests read saved files). */
void ai_set_fetch(http_get_fn fn);
void ai_set_download(http_download_fn fn);
void ai_set_retry_ms(int ms);    /* (the tests: between tries, whatever the try; 0: as they are) */

/* Start the worker; what's found is kept in dir. 0, -1. */
int  ai_start(const char *dir);
void ai_stop_ask(void);
int  ai_stop_wait(int ms);     /* 1: it's back; 0: it isn't, and is left to end with the player */

/* Whether an artist's info is on the card already (no network needed); an album's. */
int  ai_kept(const char *name);
int  ai_album_kept(const char *artist, const char *album);
/* Look an artist up: a new lookup (the last one's dropped). how: AI_KEPT
 * what's kept, when there is something; AI_AGAIN fetched afresh, whatever
 * is kept (the ones passed over stay so; from "nobody else", they're
 * forgotten: from the start); AI_NOT_THIS the answer it has now (ai_get's;
 * without one, the one kept) is passed over from now on, and the lookup
 * made again. 0, -1 (not started). */
enum { AI_KEPT, AI_AGAIN, AI_NOT_THIS };
int  ai_ask(const ai_req_t *req, int how);
/* How many are passed over in the lookup asked (its answer, or its -3: "nobody else") */
int  ai_skipped(void);
/* 1 done, 0 looking, -1 none asked, -2 it failed (no network, no answer),
 * -3 neither Wikidata nor MusicBrainz knows an artist of that name (an album
 * of that title by them). */
int  ai_state(void);
/* While it's looking (state 0), where it is: 1 asking Wikidata who it is,
 * 4 asking MusicBrainz (Wikidata didn't say), 2 reading Wikipedia, 3 getting
 * the picture; 0 otherwise (read from the card, say). *again (may be NULL): 1 while what it asked last gave no
 * answer and is being asked again (MusicBrainz: from the third time it says
 * it's busy; the first two are a search's usual course there). */
int  ai_progress(int *again);
/* The lookup's answer (state 1): 0, -1. Its picture's pixels into px (req's
 * w x h of them), once: 1 copied; 0 there's none, or it was given already. */
int  ai_get(ai_info_t *info);
int  ai_picture(uint16_t *px);
/* Done with it: the answer and its picture dropped. */
void ai_close(void);

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* A song's waveform (audio/wave.h), its store (player/wavestore.h) and the
 * worker that finds it for the song playing (player/waver.h): the levels
 * follow how loud the song is along its length, whatever its length and
 * however its samples are handed over; a store keeps what it is given, tells
 * a changed file from the one measured, grows without losing a song and takes
 * a damaged file for none; the worker answers from the store, measures only a
 * song that has stayed a moment, and drops one that was passed over. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <utime.h>

#include "audio/decoder.h"
#include "audio/wave.h"
#include "library/cue.h"
#include "player/waver.h"
#include "player/wavestore.h"
#include "test_flac.h"
#include "test_util.h"

static char g_dir[512];

/* ---------- the levels ---------- */

/* frames of a tone at amp (of full scale) added n at a time */
static void add_tone(wave_acc_t *a, long frames, double amp, long step, int channels)
{
    static int32_t buf[4096 * 2];
    for (long at = 0; at < frames;) {
        long n = frames - at < step ? frames - at : step;
        for (long i = 0; i < n; i++)
            for (int c = 0; c < channels; c++)
                buf[i * channels + c] = (int32_t)(sin((double)(at + i) * 0.05) * amp * 2147483647.0);
        wave_acc_add(a, buf, n, channels);
        at += n;
    }
}

static void levels(void)
{
    wave_acc_t a;
    uint8_t b[WAVE_BINS], c[WAVE_BINS];
    wave_acc_init(&a);
    CHECK(wave_acc_levels(&a, b) == -1);                    /* nothing added */

    /* a loud half then one a quarter as loud: 255s, then 64s; the same whatever the pieces it comes in */
    for (int k = 0; k < 3; k++) {
        static const long step[] = {4096, 1, 777};
        wave_acc_init(&a);
        add_tone(&a, 200000, 0.8, step[k], 2);
        add_tone(&a, 200000, 0.2, step[k], 2);
        CHECK(wave_acc_levels(&a, k ? c : b) == 0);
        if (k) CHECK(!memcmp(b, c, WAVE_BINS));
    }
    CHECKF(b[0] >= 250 && b[WAVE_BINS / 2 - 2] >= 250, "loud half: %d %d", b[0], b[WAVE_BINS / 2 - 2]);
    CHECKF(abs(b[WAVE_BINS / 2 + 2] - 64) <= 3 && abs(b[WAVE_BINS - 1] - 64) <= 3, "quiet half: %d %d",
           b[WAVE_BINS / 2 + 2], b[WAVE_BINS - 1]);

    /* silence in the middle third */
    wave_acc_init(&a);
    add_tone(&a, 30000, 0.5, 4096, 2);
    add_tone(&a, 30000, 0.0, 4096, 2);
    add_tone(&a, 30000, 0.5, 4096, 2);
    CHECK(wave_acc_levels(&a, b) == 0);
    CHECK(b[10] >= 250 && b[WAVE_BINS / 2] == 0 && b[WAVE_BINS - 10] >= 250);

    /* a song shorter than its bins, one of a frame, and one all silence */
    wave_acc_init(&a);
    add_tone(&a, 50, 0.5, 50, 2);
    CHECK(wave_acc_levels(&a, b) == 0);
    wave_acc_init(&a);
    add_tone(&a, 1, 0.5, 1, 2);
    CHECK(wave_acc_levels(&a, b) == 0);
    wave_acc_init(&a);
    add_tone(&a, 5000, 0.0, 4096, 2);
    CHECK(wave_acc_levels(&a, b) == 0 && b[0] == 0 && b[WAVE_BINS - 1] == 0);

    /* long enough to fold many times (an hour and a half at 192 kHz in frames, without the samples'
     * work: the same block added), and its shape still there: loud, then a sixteenth as loud */
    wave_acc_init(&a);
    static int32_t loud[4096 * 2], quiet[4096 * 2];
    for (int i = 0; i < 4096 * 2; i++) { loud[i] = 0x60000000; quiet[i] = 0x06000000; }
    for (int i = 0; i < 30000; i++) wave_acc_add(&a, loud, 4096, 2);
    for (int i = 0; i < 30000; i++) wave_acc_add(&a, quiet, 4096, 2);
    CHECK(wave_acc_levels(&a, b) == 0);
    CHECKF(b[3] == 255 && b[60] == 255 && abs(b[70] - 16) <= 1 && abs(b[127] - 16) <= 1, "folded: %d %d %d %d", b[3], b[60], b[70], b[127]);

    /* one channel as loud as two */
    wave_acc_init(&a);
    add_tone(&a, 40000, 0.5, 4096, 1);
    add_tone(&a, 40000, 0.25, 4096, 1);
    CHECK(wave_acc_levels(&a, b) == 0 && b[5] >= 250 && abs(b[120] - 128) <= 3);

    /* fewer bars than bins: each the loudest of its bins; more: its bin's */
    uint8_t bins[WAVE_BINS], out[255];
    for (int i = 0; i < WAVE_BINS; i++) bins[i] = (uint8_t)i;
    wave_resample(bins, out, 64);
    CHECK(out[0] == 1 && out[63] == 127);
    wave_resample(bins, out, WAVE_BINS);
    CHECK(!memcmp(out, bins, WAVE_BINS));
    wave_resample(bins, out, 255);
    CHECK(out[0] == 0 && out[254] == 127 && out[128] == 64);
    wave_resample(bins, out, 1);
    CHECK(out[0] == 127);
}

/* ---------- a file's ---------- */

static unsigned g_loud_until;
static void fill_steps(FLAC__int32 *pcm, unsigned at, unsigned n)
{
    for (unsigned i = 0; i < n; i++) {
        double amp = at + i < g_loud_until ? 0.9 : 0.3;
        pcm[2 * i] = pcm[2 * i + 1] = (FLAC__int32)(sin((double)(at + i) * 0.07) * amp * 32767.0);
    }
}

static const char *song(const char *name, unsigned frames, unsigned loud_until)
{
    static char path[4][600];
    static int k;
    char *p = path[k++ % 4];
    snprintf(p, 600, "%s/%s.flac", g_dir, name);
    g_loud_until = loud_until;
    CHECK(t_write_flac(p, &(t_flac_t){.frames = frames, .fill = fill_steps}) == 0);
    return p;
}

static void file(void)
{
    const char *p = song("steps", 44100 * 4, 44100);        /* a loud second, then three at a third */
    uint8_t b[WAVE_BINS];
    wave_cost_t cost;
    CHECK(wave_measure_cost(p, b, NULL, &cost) == 0);
    CHECK(cost.frames == 44100 * 4 && cost.total == 44100 * 4 && cost.rate == 44100);
    CHECKF(b[0] >= 250 && b[30] >= 250 && abs(b[34] - 85) <= 3 && abs(b[127] - 85) <= 3, "file: %d %d %d %d", b[0], b[30], b[34], b[127]);
    volatile int stop = 1;
    CHECK(wave_measure(p, b, &stop) == 1);                   /* stopped */
    CHECK(wave_measure("/nonexistent/x.flac", b, NULL) == -1);
    CHECK(wave_measure("http://example.invalid/stream", b, NULL) == -1);
    CHECK(wave_measure(NULL, b, NULL) == -1);
}

/* ---------- the store ---------- */

static void bins_of(uint8_t b[WAVE_BINS], int seed)
{
    for (int i = 0; i < WAVE_BINS; i++) b[i] = (uint8_t)(seed * 31 + i * 7);
}

static void store(void)
{
    char st[600];
    snprintf(st, sizeof st, "%s/waves.bin", g_dir);
    uint8_t in[WAVE_BINS], out[WAVE_BINS];
    wave_id_t id = {12345, 7};
    CHECK(wavestore_get(st, &id, out) == 1);                 /* no store yet */
    CHECK(wavestore_slots(st) == -1);
    bins_of(in, 1);
    CHECK(wavestore_put(st, &id, in) == 0);
    CHECK(wavestore_get(st, &id, out) == 0 && !memcmp(in, out, WAVE_BINS));
    CHECK(wavestore_get(st, &(wave_id_t){12345, 8}, out) == 1);   /* the file changed since */
    CHECK(wavestore_get(st, &(wave_id_t){12346, 7}, out) == 1);   /* another song */
    bins_of(in, 2);                                          /* measured again: over the old one */
    CHECK(wavestore_put(st, &(wave_id_t){12345, 8}, in) == 0);
    CHECK(wavestore_get(st, &(wave_id_t){12345, 8}, out) == 0 && !memcmp(in, out, WAVE_BINS));
    CHECK(wavestore_get(st, &id, out) == 1);

    /* a small store filled far past its first size: it grows, and every song is still there */
    remove(st);
    wavestore_test_first_slots(8);
    enum { N = 3000 };
    for (int i = 1; i <= N; i++) {
        bins_of(in, i);
        CHECKF(wavestore_put(st, &(wave_id_t){(uint64_t)i * 2654435761u + 1, (uint32_t)i}, in) == 0, "put %d", i);
    }
    int missing = 0;
    for (int i = 1; i <= N; i++) {
        bins_of(in, i);
        if (wavestore_get(st, &(wave_id_t){(uint64_t)i * 2654435761u + 1, (uint32_t)i}, out) || memcmp(in, out, WAVE_BINS)) missing++;
    }
    CHECKF(missing == 0, "%d of %d lost as the store grew", missing, N);
    long slots = wavestore_slots(st);
    CHECKF(slots >= N && slots <= 16 * N, "slots %ld", slots);
    char tmp[620];
    snprintf(tmp, sizeof tmp, "%s.tmp", st);
    CHECK(!t_exists(tmp));                                   /* nothing left beside it */
    wavestore_test_first_slots(0);

    /* a store as full as it gets where a song belongs: the song is kept all the same, over
     * another, and the store is no bigger than twice what it was (a store of two slots, so
     * every song belongs in the same ones) */
    char tiny[600];
    snprintf(tiny, sizeof tiny, "%s/tiny.bin", g_dir);
    wavestore_test_first_slots(2);
    for (int i = 1; i <= 200; i++) {
        bins_of(in, i);
        CHECKF(wavestore_put(tiny, &(wave_id_t){(uint64_t)i * 977 + 3, 1}, in) == 0, "put %d in a full store", i);
        CHECK(wavestore_get(tiny, &(wave_id_t){(uint64_t)i * 977 + 3, 1}, out) == 0 && !memcmp(in, out, WAVE_BINS));
    }
    slots = wavestore_slots(tiny);
    CHECKF(slots >= 32 && slots <= 512, "a store of 200 songs: %ld slots", slots);
    wavestore_test_first_slots(0);

    /* a slot half written (its sum wrong) is not kept, and can be written again */
    remove(st);
    bins_of(in, 3);
    CHECK(wavestore_put(st, &id, in) == 0);
    long size = t_file_size(st);
    FILE *f = fopen(st, "r+b");
    CHECK(f != NULL);
    if (f) {
        /* (the one slot written: found by its key) */
        unsigned char *all = malloc((size_t)size);
        CHECK(fread(all, 1, (size_t)size, f) == (size_t)size);
        long at = -1;
        for (long i = 16; i + 8 <= size; i += 144) if (!memcmp(all + i, &id.key, 8)) at = i;
        CHECK(at > 0);
        fseek(f, at + 40, SEEK_SET);
        fputc(all[at + 40] ^ 0xFF, f);
        fclose(f);
        free(all);
    }
    CHECK(wavestore_get(st, &id, out) == 1);
    CHECK(wavestore_put(st, &id, in) == 0);
    CHECK(wavestore_get(st, &id, out) == 0 && !memcmp(in, out, WAVE_BINS));
    CHECK(t_file_size(st) == size);

    /* a file that isn't a store: read as none, and replaced by one at the first song kept */
    CHECK(t_write_text(st, "not a store of waveforms\n") == 0);
    CHECK(wavestore_get(st, &id, out) == -1);
    CHECK(wavestore_put(st, &id, in) == 0);
    CHECK(wavestore_get(st, &id, out) == 0);
    /* one cut short */
    CHECK(truncate(st, 5000) == 0);
    CHECK(wavestore_get(st, &id, out) == -1);
    CHECK(wavestore_put(st, &id, in) == 0 && wavestore_get(st, &id, out) == 0);

    /* a song's identity: its path, and its file's size and date */
    const char *p = song("ident", 4410, 0);
    wave_id_t a, b;
    CHECK(wave_id(p, &a) == 0 && wave_id(p, &b) == 0 && a.key == b.key && a.check == b.check && a.key != 0);
    struct utimbuf ut = {1700000000, 1700000000};
    CHECK(utime(p, &ut) == 0 && wave_id(p, &b) == 0 && a.key == b.key && a.check != b.check);
    char part[700];
    cue_part_path(part, sizeof part, p, 2, 1000, 2000);        /* a CUE track: its own key, its file's size and date */
    wave_id_t c;
    CHECK(wave_id(part, &c) == 0 && c.key != b.key && c.check == b.check);
    CHECK(wave_id("/nonexistent/x.flac", &a) == -1);
    CHECK(wave_id(g_dir, &a) == -1);                          /* a folder */
}

/* ---------- the worker ---------- */

/* the worker's answer for what it was told to want, waited for up to ms: 1 and bins, or 0 */
static int answer_within(waver_t *w, uint8_t bins[WAVE_BINS], int ms)
{
    for (int t = 0; t < ms; t += 5) {
        if (waver_get(w, bins, NULL)) return 1;
        t_sleep_ms(5);
    }
    return waver_get(w, bins, NULL);
}

/* the worker's count of songs measured, once it is n or ms have gone by */
static unsigned measured_within(waver_t *w, unsigned n, int ms)
{
    waver_stats_t s;
    for (int t = 0; t < ms; t += 5) {
        waver_stats(w, &s);
        if (s.measured >= n) break;
        t_sleep_ms(5);
    }
    waver_stats(w, &s);
    return s.measured;
}

/* The song to come is measured behind the one playing, and known the moment it starts */
static void ahead(waver_t *w)
{
    char x[600], y[600], z[600];
    snprintf(x, sizeof x, "%s", song("x", 44100, 22050));
    snprintf(y, sizeof y, "%s", song("y", 44100 * 2, 30000));
    snprintf(z, sizeof z, "%s", song("z", 44100, 0));
    uint8_t direct[WAVE_BINS], got[WAVE_BINS];
    waver_stats_t s0, s;
    waver_stats(w, &s0);
    waver_set_wait(w, 0);
    waver_want(w, x, y);
    CHECK(answer_within(w, got, 3000));
    CHECK(wave_measure(x, direct, NULL) == 0 && !memcmp(got, direct, WAVE_BINS));
    measured_within(w, s0.measured + 2, 3000);                /* ...and then the next one's */
    waver_stats(w, &s);
    CHECKF(s.measured == s0.measured + 2 && s.ahead == s0.ahead + 1, "ahead: measured %u ahead %u", s.measured - s0.measured, s.ahead - s0.ahead);
    CHECK(waver_get(w, got, NULL) && !memcmp(got, direct, WAVE_BINS));   /* (the playing song's answer stays its own) */
    /* it starts: answered at once, with no look at the store and no measuring */
    unsigned seq = waver_seq(w);
    waver_want(w, y, z);
    CHECK(waver_get(w, got, NULL) && waver_seq(w) != seq);
    CHECK(wave_measure(y, direct, NULL) == 0 && !memcmp(got, direct, WAVE_BINS));
    /* the one after it, half measured when it starts in its turn: its measuring goes on, not dropped */
    measured_within(w, s.measured + 1, 3000);                 /* (z's, first) */
    waver_stats(w, &s0);
    decoder_test_open_delay(200);
    char v[600];
    snprintf(v, sizeof v, "%s", song("v", 44100, 100));
    waver_want(w, y, v);
    t_sleep_ms(80);
    waver_want(w, v, NULL);
    decoder_test_open_delay(0);
    CHECK(answer_within(w, got, 3000));
    waver_stats(w, &s);
    CHECKF(s.stopped == s0.stopped && s.measured == s0.measured + 1, "carried on: stopped %u measured %u", s.stopped - s0.stopped, s.measured - s0.measured);
    /* back to the one before, the one that was playing now the one to come, and then it again:
     * known all along (each song's levels stay with it, whichever was found last) */
    waver_want(w, y, v);
    CHECK(answer_within(w, got, 3000));
    CHECK(!memcmp(got, direct, WAVE_BINS));                   /* (y's, from the store) */
    seq = waver_seq(w);
    waver_want(w, v, NULL);
    CHECK(waver_get(w, got, NULL) && waver_seq(w) != seq);
    CHECK(wave_measure(v, direct, NULL) == 0 && !memcmp(got, direct, WAVE_BINS));
    /* the same song again after itself (repeat one): measured once */
    char r[600];
    snprintf(r, sizeof r, "%s", song("r", 44100, 0));
    waver_stats(w, &s0);
    waver_want(w, r, r);
    CHECK(answer_within(w, got, 3000));
    t_sleep_ms(60);
    waver_stats(w, &s);
    CHECK(s.measured == s0.measured + 1);
    /* a next song that is gone before it is reached: dropped while it is opened, the playing one's answer kept */
    decoder_test_open_delay(200);
    char q[600];
    snprintf(q, sizeof q, "%s", song("q", 44100, 0));
    waver_want(w, r, q);
    t_sleep_ms(80);
    waver_want(w, r, NULL);
    decoder_test_open_delay(0);
    t_sleep_ms(250);
    waver_stats(w, &s0);
    CHECK(s0.stopped == s.stopped + 1 && s0.measured == s.measured && waver_get(w, got, NULL));
    waver_want(w, NULL, NULL);
}

/* A playing song long enough for one is answered with a preview first, then with its whole: only that is kept */
static void preview(waver_t *w)
{
    char p[600];
    snprintf(p, sizeof p, "%s", song("long", 44100 * 3, 44100));
    uint8_t whole[WAVE_BINS], quick[WAVE_BINS], got[WAVE_BINS];
    CHECK(wave_measure(p, whole, NULL) == 0);
    wave_cost_t cost;
    CHECK(wave_first(p, quick, NULL, &cost) == 0 && !memcmp(quick, whole, WAVE_BINS) && cost.frames == 44100 * 3);   /* as built: three seconds are no song for one */
    wave_set_preview(512, 1);                                 /* (a test's: a preview of any song, 512 frames a bin) */
    CHECK(wave_first(p, quick, NULL, &cost) == WAVE_PREVIEW);
    CHECKF(cost.frames == 512 * WAVE_BINS && cost.total == 44100 * 3, "preview: %llu frames", (unsigned long long)cost.frames);
    int most = 0, where = 0;
    for (int i = 0; i < WAVE_BINS; i++)
        if (abs(quick[i] - whole[i]) > most && i != 42 && i != 43) { most = abs(quick[i] - whole[i]); where = i; }   /* (the step is in bin 42, and in a block of the whole's that reaches into 43) */
    CHECKF(most <= 12, "a preview %d off in bin %d (%d, whole %d)", most, where, quick[where], whole[where]);
    volatile int stop = 1;
    CHECK(wave_first(p, quick, &stop, NULL) == 1);
    CHECK(wave_first("/nonexistent/x.flac", quick, NULL, NULL) == -1);

    waver_stats_t s0, s;
    waver_stats(w, &s0);
    waver_set_wait(w, 0);
    unsigned seq = waver_seq(w);
    waver_want(w, p, NULL);
    measured_within(w, s0.measured + 1, 3000);
    waver_stats(w, &s);
    CHECKF(s.previews == s0.previews + 1 && s.measured == s0.measured + 1, "preview: %u shown, %u measured", s.previews - s0.previews, s.measured - s0.measured);
    CHECK(waver_get(w, got, NULL) && !memcmp(got, whole, WAVE_BINS));
    CHECK(waver_seq(w) - seq >= 2);                           /* (gone with the song before; the preview, where there was time; the whole) */
    /* the song to come gets no preview: nobody is looking */
    char n[600];
    snprintf(n, sizeof n, "%s", song("long2", 44100 * 3, 0));
    waver_stats(w, &s0);
    waver_want(w, p, n);
    measured_within(w, s0.measured + 1, 3000);
    waver_stats(w, &s);
    CHECK(s.previews == s0.previews && s.ahead == s0.ahead + 1);
    wave_set_preview(0, 0);
    waver_want(w, NULL, NULL);
}

/* While songs are passed over, the song to come is measured before the one playing */
static void skipping(waver_t *w)
{
    char a[600], b[600], c[600];
    snprintf(a, sizeof a, "%s", song("s1", 44100, 0));
    snprintf(b, sizeof b, "%s", song("s2", 44100, 0));
    snprintf(c, sizeof c, "%s", song("s3", 44100, 0));
    uint8_t got[WAVE_BINS];
    waver_stats_t s0, s;
    waver_want(w, NULL, NULL);
    waver_set_skip(w, 10000);
    waver_set_wait(w, 0);
    waver_stats(w, &s0);
    /* a song after none: not one passed over */
    waver_want(w, a, NULL);
    CHECK(answer_within(w, got, 3000));
    /* left at once for another, with one to come: that one first (the playing one still unanswered
     * when it is done: its file takes a while to open), then the playing one all the same */
    decoder_test_open_delay(120);
    waver_want(w, b, c);
    CHECK(measured_within(w, s0.measured + 2, 3000) == s0.measured + 2);
    waver_stats(w, &s);
    CHECKF(s.ahead == s0.ahead + 1 && !waver_get(w, got, NULL), "passed over: %u ahead of %u", s.ahead - s0.ahead, s.measured - s0.measured);
    CHECK(answer_within(w, got, 3000));
    decoder_test_open_delay(0);
    waver_stats(w, &s);
    CHECKF(s.songs == s0.songs + 2 && s.answered == s0.answered + 2, "%u songs, %u answered", s.songs - s0.songs, s.answered - s0.answered);
    /* the song to come reached: known as it starts */
    unsigned ms = s.answer_ms;
    waver_want(w, c, NULL);
    waver_stats(w, &s);
    CHECK(waver_get(w, got, NULL) && s.answered == s0.answered + 3 && s.answer_ms - ms <= 1);
    waver_set_skip(w, 0);
    waver_want(w, NULL, NULL);
}

static void worker(void)
{
    char st[600];
    snprintf(st, sizeof st, "%s/worker.bin", g_dir);
    remove(st);
    const char *a = song("a", 44100 * 2, 44100), *b = song("b", 44100 * 2, 0), *c = song("c", 44100, 22050);
    uint8_t direct[WAVE_BINS], got[WAVE_BINS];
    CHECK(wave_measure(a, direct, NULL) == 0);

    waver_t *w = waver_new(st);
    CHECK(w != NULL);
    waver_set_wait(w, 30);
    waver_set_skip(w, 0);                                     /* (songs changed this fast are not taken for passed over: skipping() has that) */
    unsigned seq0 = waver_seq(w);
    CHECK(!waver_get(w, got, NULL));
    /* until waveforms are shown, nothing is looked up or measured */
    waver_want(w, a, NULL);
    CHECK(!answer_within(w, got, 150));
    waver_stats_t s;
    waver_stats(w, &s);
    CHECK(s.measured == 0 && s.found == 0 && waver_seq(w) == seq0);
    waver_use(w, 1);
    waver_want(w, a, NULL);
    CHECK(answer_within(w, got, 3000) && !memcmp(got, direct, WAVE_BINS));
    CHECK(waver_seq(w) != seq0);
    waver_stats(w, &s);
    CHECK(s.measured == 1 && s.found == 0 && s.last.frames == 44100 * 2 && s.ahead == 0 && s.previews == 0);
    waver_want(w, a, NULL);                                         /* the same again: nothing changes */
    waver_stats(w, &s);
    CHECK(waver_get(w, got, NULL) && s.measured == 1);
    /* another song: the answer is gone at once, then is the new song's */
    seq0 = waver_seq(w);
    waver_want(w, b, NULL);
    CHECK(waver_seq(w) != seq0);
    CHECK(answer_within(w, got, 3000));
    CHECK(wave_measure(b, direct, NULL) == 0 && !memcmp(got, direct, WAVE_BINS));
    /* back to the first: from the store, not measured again */
    waver_want(w, a, NULL);
    CHECK(answer_within(w, got, 3000));
    waver_stats(w, &s);
    CHECKF(s.measured == 2 && s.found == 1, "measured %u found %u", s.measured, s.found);
    /* nothing, a stream, no such file: no answer, nothing measured */
    waver_want(w, NULL, NULL);
    CHECK(!waver_get(w, got, NULL));
    waver_want(w, "https://example.invalid/radio", NULL);
    CHECK(!answer_within(w, got, 100));
    waver_want(w, "/nonexistent/song.flac", NULL);
    CHECK(!answer_within(w, got, 100));
    waver_stats(w, &s);
    CHECK(s.measured == 2 && s.failed == 0);
    waver_free(w);

    /* a new worker on the same store: both songs known without measuring */
    w = waver_new(st);
    waver_use(w, 1);
    waver_set_wait(w, 30);
    waver_set_skip(w, 0);
    waver_want(w, b, NULL);
    CHECK(answer_within(w, got, 3000));
    waver_stats(w, &s);
    CHECK(s.found == 1 && s.measured == 0);

    /* songs passed over before the wait is up are never opened */
    waver_set_wait(w, 300);
    for (int i = 0; i < 20; i++) {
        waver_want(w, i & 1 ? a : c, NULL);
        t_sleep_ms(10);
    }
    waver_want(w, NULL, NULL);
    t_sleep_ms(50);
    waver_stats(w, &s);
    CHECKF(s.measured == 0 && s.stopped == 0, "passed over: measured %u stopped %u", s.measured, s.stopped);

    /* one passed over while it is being measured (its file slow to open) is dropped, and the
     * next is measured */
    waver_set_wait(w, 0);
    char d[600];
    snprintf(d, sizeof d, "%s", song("d", 44100, 0));   /* (written first: on the H2's card it takes
                                                          * longer than c's measuring, and c was done
                                                          * before d was asked for) */
    decoder_test_open_delay(600);
    waver_want(w, c, NULL);
    t_sleep_ms(200);
    decoder_test_open_delay(0);
    waver_want(w, d, NULL);
    CHECK(answer_within(w, got, 3000));
    CHECK(wave_measure(d, direct, NULL) == 0 && !memcmp(got, direct, WAVE_BINS));
    waver_stats(w, &s);
    CHECKF(s.stopped == 1 && s.measured == 1, "dropped: stopped %u measured %u", s.stopped, s.measured);

    /* no new one (memory short): one under way goes on to its end, the next waits until it may */
    {
        char m1[600], m2[600];
        snprintf(m1, sizeof m1, "%s", song("m1", 44100, 0));
        snprintf(m2, sizeof m2, "%s", song("m2", 44100, 0));
        waver_stats(w, &s);
        unsigned had = s.measured, dropped = s.stopped;
        decoder_test_open_delay(150);
        waver_want(w, m1, m2);
        t_sleep_ms(60);
        waver_allow(w, WAVER_NO_NEW);
        decoder_test_open_delay(0);
        CHECK(answer_within(w, got, 3000));
        t_sleep_ms(150);
        waver_stats(w, &s);
        CHECKF(s.measured == had + 1 && s.stopped == dropped, "no new one: measured %u stopped %u", s.measured - had, s.stopped - dropped);
        waver_allow(w, WAVER_ALL);
        CHECK(measured_within(w, had + 2, 3000) == had + 2);
        waver_want(w, NULL, NULL);
    }
    /* not allowed: looked up, not measured; allowed again: measured */
    waver_stats(w, &s);
    unsigned before = s.measured;
    waver_allow(w, 0);
    waver_want(w, c, NULL);
    CHECK(!answer_within(w, got, 200));
    waver_want(w, a, NULL);                                         /* (kept: answered all the same) */
    CHECK(answer_within(w, got, 3000));
    waver_want(w, c, NULL);
    waver_allow(w, 1);
    CHECK(answer_within(w, got, 3000));
    waver_stats(w, &s);
    CHECK(s.measured == before + 1);

    ahead(w);
    preview(w);
    skipping(w);

    /* no longer shown (another theme): the answer goes, one under way stops, nothing more is measured */
    char f[600], g[600];
    snprintf(f, sizeof f, "%s", song("f", 44100, 0));
    snprintf(g, sizeof g, "%s", song("g", 44100, 0));
    waver_want(w, f, NULL);
    CHECK(answer_within(w, got, 3000));
    seq0 = waver_seq(w);
    waver_use(w, 0);
    CHECK(!waver_get(w, got, NULL) && waver_seq(w) != seq0);
    waver_stats(w, &s);
    unsigned was = s.measured + s.found;
    waver_want(w, g, NULL);
    CHECK(!answer_within(w, got, 150));
    waver_stats(w, &s);
    CHECK(s.measured + s.found == was);
    waver_use(w, 1);                                          /* shown again: the song told at the next tick is measured */
    waver_want(w, g, NULL);
    CHECK(answer_within(w, got, 3000));

    /* freed while it measures */
    decoder_test_open_delay(200);
    waver_want(w, song("e", 44100, 0), NULL);
    t_sleep_ms(50);
    waver_free(w);
    decoder_test_open_delay(0);
    waver_free(NULL);
    waver_want(NULL, a, NULL);
    CHECK(!waver_get(NULL, got, NULL));
}

int main(void)
{
    CHECK(t_mkdtemp(g_dir, sizeof g_dir, "wave") != NULL);
    levels();
    file();
    store();
    worker();
    t_rm_rf(g_dir);
    return t_result();
}

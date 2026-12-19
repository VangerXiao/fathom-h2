/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * tailcheck: on the H2, what its DAC is fed when playback stops by itself or
 * is paused: silence, or what the ring held from a second ago (heard as a
 * crackle). An instrument for what the ear would check, since out_alsa.c lays
 * silence only two periods ahead of the audio's end (2026-12-13) and no longer
 * over the whole ring.
 *
 * The DAC is opened as out_alsa.c opens it for a file (25 ms periods, about a
 * second of them, the same software parameters), but memory-mapped, so the
 * ring can be read back. Each try: the whole ring filled with a "stale" value,
 * then a random length of "audio" (another value, both about -84 dBFS: run it
 * with the volume at 0 all the same) played through it, ended in one of the
 * ways below. Once stopped, the kernel's own record says how far the DAC read
 * past the audio's end (hw_ptr - appl_ptr), and the ring how much silence lay
 * there. The margin is the silence left unread: 0 or less, stale audio went
 * out.
 *
 *   tailcheck MODE [RATE [BITS [TRIES]]]
 *     MODE  drain   the end of the last song: DRAIN, as out_alsa.c's a_drain
 *           xrun    nothing more written (the player held up): it stops itself
 *           pause   a pause as the engine and a_flush_soft make it: all but a
 *                   period taken back, 8 ms written after it, the PAUSE ioctl
 *                   once that has played and 10 ms more (the H2's DAC has no
 *                   PAUSE: a_pause drops what is queued there instead, and the
 *                   place is read at that moment)
 *     RATE  44100 (default)   BITS 16 (default) or 24   TRIES 20 (default)
 *   TAILCHECK_SILENCE=all: as before 2026-12-13 (silence_size = boundary).
 *   TAILCHECK_PERIOD=FRAMES: another period (a stream's are longer).
 *
 * Nothing is asked of the kernel between the end and the stop (a status or
 * delay ioctl updates the pointer and lays silence itself: it would measure
 * its own help). Run with the player stopped.
 *
 * Built for the H2 (static, musl):
 *   mipsel-buildroot-linux-musl-gcc -O2 -static -I app -o tailcheck tools/alsa-tail/tailcheck.c
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <sound/asound.h>

#include "audio/alsa_hw.h"

#define DAC "/dev/snd/pcmC0D0p"
#define DAC_STATUS "/proc/asound/card0/pcm0p/sub0/status"
#define RING_BYTES (448 * 1024)         /* out_alsa.c: OWN_DAC_BYTES */

typedef struct {
    int fd;
    unsigned rate, fb, sb;              /* (bytes a frame, bytes a sample) */
    unsigned period, buffer;
    uint8_t *ring;
    unsigned long appl;                 /* frames written since the last prepare */
} dac_t;

static void ms_sleep(unsigned ms)
{
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
    while (nanosleep(&t, &t) && errno == EINTR) { }
}

static int dac_open(dac_t *d, unsigned rate, int bits)
{
    d->fd = open(DAC, O_RDWR | O_CLOEXEC);
    if (d->fd < 0) { fprintf(stderr, "open %s: %s\n", DAC, strerror(errno)); return -1; }
    int fmts[2] = {bits == 16 ? SNDRV_PCM_FORMAT_S16_LE : SNDRV_PCM_FORMAT_S32_LE,
                   bits == 16 ? SNDRV_PCM_FORMAT_S16_LE : SNDRV_PCM_FORMAT_S24_LE};
    struct snd_pcm_hw_params hp;
    int ok = 0, format = 0;
    for (int k = 0; k < 2 && !ok; k++) {
        d->sb = fmts[k] == SNDRV_PCM_FORMAT_S16_LE ? 2 : 4;
        d->fb = d->sb * 2;
        const char *env = getenv("TAILCHECK_PERIOD");
        unsigned period = env && atoi(env) > 0 ? (unsigned)atoi(env) : ((rate / 40) + 31) & ~31u;
        unsigned cap = RING_BYTES / d->fb;
        unsigned periods = (rate < cap ? rate : cap) / period;   /* (a second, or what the DMA memory holds) */
        if (periods < 8) periods = 8;
        hp_any(&hp);
        hp_mask_set(&hp, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_MMAP_INTERLEAVED);
        hp_mask_set(&hp, SNDRV_PCM_HW_PARAM_FORMAT, (unsigned)fmts[k]);
        hp_mask_set(&hp, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
        hp_int_set(&hp, SNDRV_PCM_HW_PARAM_CHANNELS, 2);
        hp_int_set(&hp, SNDRV_PCM_HW_PARAM_RATE, rate);
        hp_int_set(&hp, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, period);
        hp_int_set(&hp, SNDRV_PCM_HW_PARAM_PERIODS, periods);
        ok = ioctl(d->fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hp) == 0;
        format = fmts[k];
    }
    if (!ok) { fprintf(stderr, "hw_params %u Hz %d-bit: %s\n", rate, bits, strerror(errno)); return -1; }
    d->rate = rate;
    d->period = hp_int(&hp, SNDRV_PCM_HW_PARAM_PERIOD_SIZE)->min;
    d->buffer = hp_int(&hp, SNDRV_PCM_HW_PARAM_BUFFER_SIZE)->min;
    struct snd_pcm_sw_params sp;
    memset(&sp, 0, sizeof sp);
    sp.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
    sp.period_step = 1;
    sp.avail_min = d->period;
    sp.start_threshold = d->period * 2;
    sp.stop_threshold = d->buffer;
    sp.xfer_align = 1;
    sp.boundary = alsa_boundary(d->buffer);
    if (getenv("TAILCHECK_SILENCE")) {
        sp.silence_size = sp.boundary;
    } else {                            /* as out_alsa.c */
        sp.silence_threshold = d->period * 2;
        sp.silence_size = d->period;
    }
    if (ioctl(d->fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sp) || ioctl(d->fd, SNDRV_PCM_IOCTL_PREPARE)) {
        fprintf(stderr, "sw_params/prepare: %s\n", strerror(errno));
        return -1;
    }
    d->ring = mmap(NULL, (size_t)d->buffer * d->fb, PROT_READ | PROT_WRITE, MAP_SHARED, d->fd, SNDRV_PCM_MMAP_OFFSET_DATA);
    if (d->ring == MAP_FAILED) { fprintf(stderr, "mmap of the ring: %s\n", strerror(errno)); return -1; }
    printf("%u Hz, %s, period %u (%u ms), buffer %u (%u ms), silence %s\n", rate,
           format == SNDRV_PCM_FORMAT_S16_LE ? "S16_LE" : format == SNDRV_PCM_FORMAT_S32_LE ? "S32_LE" : "S24_LE",
           d->period, d->period * 1000 / rate, d->buffer, d->buffer * 1000 / rate,
           getenv("TAILCHECK_SILENCE") ? "over the whole ring (as before)" : "two periods ahead (as out_alsa.c)");
    return 0;
}

/* `n` frames of one value at ring frame `at` (wrapping); the value sits in the
 * sample's second byte up: 0x0200 of 16 bits, the same level in 24 and 32 */
static void put(dac_t *d, unsigned long at, unsigned n, uint8_t v)
{
    for (unsigned i = 0; i < n; i++) {
        uint8_t *f = d->ring + (size_t)((at + i) % d->buffer) * d->fb;
        for (unsigned c = 0; c < 2; c++) {
            memset(f + c * d->sb, 0, d->sb);
            f[c * d->sb + (d->sb == 2 ? 0 : d->sb - 2)] = v;
        }
    }
}

static int is_zero(const dac_t *d, unsigned long at)
{
    const uint8_t *f = d->ring + (size_t)(at % d->buffer) * d->fb;
    for (unsigned i = 0; i < d->fb; i++)
        if (f[i]) return 0;
    return 1;
}

static long queued(dac_t *d)
{
    snd_pcm_sframes_t q = 0;
    if (ioctl(d->fd, SNDRV_PCM_IOCTL_DELAY, &q)) return -1;
    return (long)q;
}

/* `n` frames of audio written at the application's place, which moves on */
static int commit(dac_t *d, unsigned n, uint8_t v)
{
    put(d, d->appl, n, v);
    snd_pcm_uframes_t f = n;
    if (ioctl(d->fd, SNDRV_PCM_IOCTL_FORWARD, &f) || f != n) {
        fprintf(stderr, "forward %u: %s (%lu)\n", n, strerror(errno), (unsigned long)f);
        return -1;
    }
    d->appl += n;
    return 0;
}

/* The kernel's own record, read once it has stopped (reading it while it
 * runs would update the pointer) */
static int status(char *state, size_t sn, long *hw, long *appl)
{
    FILE *f = fopen(DAC_STATUS, "re");
    if (!f) return -1;
    char line[128];
    *hw = *appl = -1;
    state[0] = '\0';
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "state: ", 7)) snprintf(state, sn, "%.*s", (int)strcspn(line + 7, "\n"), line + 7);
        else if (!strncmp(line, "hw_ptr", 6)) *hw = atol(strchr(line, ':') + 1);
        else if (!strncmp(line, "appl_ptr", 8)) *appl = atol(strchr(line, ':') + 1);
    }
    fclose(f);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2 || (strcmp(argv[1], "drain") && strcmp(argv[1], "xrun") && strcmp(argv[1], "pause"))) {
        fprintf(stderr, "usage: tailcheck drain|xrun|pause [RATE [BITS [TRIES]]]\n");
        return 2;
    }
    const char *mode = argv[1];
    unsigned rate = argc > 2 ? (unsigned)atoi(argv[2]) : 44100;
    int bits = argc > 3 ? atoi(argv[3]) : 16;
    int tries = argc > 4 ? atoi(argv[4]) : 20;
    dac_t d = {.fd = -1};
    if (dac_open(&d, rate, bits)) return 1;
    srand((unsigned)time(NULL) ^ (unsigned)getpid());
    long min_margin = 1L << 30, max_over = -(1L << 30), sum_margin = 0, min_sil = 1L << 30;
    int stale = 0, done = 0;
    for (int t = 0; t < tries; t++) {
        if (ioctl(d.fd, SNDRV_PCM_IOCTL_DROP) || ioctl(d.fd, SNDRV_PCM_IOCTL_PREPARE)) { perror("prepare"); return 1; }
        d.appl = 0;
        put(&d, 0, d.buffer, 0x07);                 /* what the ring held from before */
        /* audio: between a quarter of the ring and a ring and three quarters,
         * ending anywhere in a period */
        unsigned long total = d.buffer / 4 + (unsigned long)rand() % (d.buffer * 3 / 2), left = total;
        int started = 0;
        while (left) {
            long q = started ? queued(&d) : (long)d.appl;
            if (q < 0) { fprintf(stderr, "try %d: it stopped while being fed (%s)\n", t + 1, strerror(errno)); break; }
            unsigned long room = d.buffer - (unsigned long)q;
            unsigned n = (unsigned)(left < room ? left : room);
            if (n > d.period) n = d.period;
            if (n && commit(&d, n, 0x02)) break;
            left -= n;
            if (!started && (d.appl >= d.period * 2 || !left)) {
                if (ioctl(d.fd, SNDRV_PCM_IOCTL_START)) { perror("start"); return 1; }
                started = 1;
            }
            if (!n) ms_sleep(5);
        }
        if (left) continue;
        int paused = -1;
        if (!strcmp(mode, "drain")) {
            ioctl(d.fd, SNDRV_PCM_IOCTL_DRAIN);
        } else if (!strcmp(mode, "xrun")) {
            long q = queued(&d);
            ms_sleep((unsigned)((q > 0 ? q : 0) * 1000 / (long)rate) + d.period * 3000 / rate + 20);
        } else {
            /* as a_flush_soft: all but a period taken back, 8 ms after it;
             * then as the engine: that played, and 10 ms more, then PAUSE */
            long q = queued(&d);
            unsigned fade = rate / 125 > 16 ? rate / 125 : 16;
            if (q > (long)(d.period + fade)) {
                snd_pcm_uframes_t rw = (snd_pcm_uframes_t)q - d.period;
                if (ioctl(d.fd, SNDRV_PCM_IOCTL_REWIND, &rw) || rw != (snd_pcm_uframes_t)q - d.period) {
                    fprintf(stderr, "try %d: rewind refused\n", t + 1);
                    continue;
                }
                d.appl -= rw;
                if (commit(&d, fade, 0x02)) continue;
            }
            long l = queued(&d);
            ms_sleep((unsigned)((l > 0 ? l : 0) * 1000 / (long)rate) + 10);
            paused = ioctl(d.fd, SNDRV_PCM_IOCTL_PAUSE, 1) == 0;
        }
        char state[24];
        long hw, appl;
        if (status(state, sizeof state, &hw, &appl) || hw < 0 || appl < 0) { fprintf(stderr, "no status\n"); return 1; }
        long sil = 0;
        while (sil < (long)d.buffer && is_zero(&d, (unsigned long)appl + (unsigned long)sil)) sil++;
        long over = hw - appl, margin = sil - (over > 0 ? over : 0);
        printf("  %2d: audio %6lu, %s%s: read %5ld past its end, silence there %6ld, margin %6ld frames (%ld ms)\n", t + 1, total,
               state, paused < 0 ? "" : paused ? " (paused)" : !strcmp(state, "RUNNING") ? " (no PAUSE on this DAC: a_pause drops here)"
               : " (it had stopped by itself)", over, sil, margin,
               margin * 1000 / (long)rate);
        if (margin <= 0) stale++;
        if (margin < min_margin) min_margin = margin;
        if (over > max_over) max_over = over;
        if (sil < min_sil) min_sil = sil;
        sum_margin += margin;
        done++;
    }
    ioctl(d.fd, SNDRV_PCM_IOCTL_DROP);
    if (!done) return 1;
    printf("SUMMARY %s %u Hz %d-bit: %d tries, stale audio read in %d; read past the end %ld frames at most (%ld ms); "
           "silence there at least %ld (%ld ms); margin least %ld frames (%ld ms), average %ld ms\n",
           mode, rate, bits, done, stale, max_over, max_over * 1000 / (long)rate, min_sil, min_sil * 1000 / (long)rate,
           min_margin, min_margin * 1000 / (long)rate, sum_margin / done * 1000 / (long)rate);
    return stale ? 3 : 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* wave-bench [-k FRAMES] [-a] [-q] FILE...: each file's waveform (audio/wave.h)
 * measured whole and as a preview, timed, and how far the two are apart.
 *   -k FRAMES   a preview's frames a bin (as built without it)
 *   -a          a preview of every file (as built: only the long ones of a kind cheap to seek in)
 *   -q          no bins printed, only the figures
 * A line a file: what it is, how long each way took (wall and the process's
 * CPU), the frames each decoded, and the levels' mean and greatest difference
 * (of 255). Never the file's name: its place among the arguments. */
#define _DEFAULT_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "audio/wave.h"

static double now(clockid_t c)
{
    struct timespec t;
    clock_gettime(c, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

static void row(const uint8_t *b)
{
    static const char *const RAMP[] = {" ", "\xE2\x96\x81", "\xE2\x96\x82", "\xE2\x96\x83", "\xE2\x96\x84", "\xE2\x96\x85", "\xE2\x96\x86", "\xE2\x96\x87", "\xE2\x96\x88"};
    for (int i = 0; i < WAVE_BINS; i += 2) fputs(RAMP[((b[i] > b[i + 1] ? b[i] : b[i + 1]) * 8 + 127) / 255], stdout);
    putchar('\n');
}

int main(int argc, char **argv)
{
    uint32_t k = 0;
    int any = 0, quiet = 0, i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "-k") && i + 1 < argc) k = (uint32_t)atol(argv[++i]);
        else if (!strcmp(argv[i], "-a")) any = 1;
        else if (!strcmp(argv[i], "-q")) quiet = 1;
        else { fprintf(stderr, "usage: wave-bench [-k FRAMES] [-a] [-q] FILE...\n"); return 2; }
    }
    for (int n = 1; i < argc; i++, n++) {
        uint8_t whole[WAVE_BINS], sampled[WAVE_BINS];
        wave_cost_t cw, cs;
        double w0 = now(CLOCK_MONOTONIC), c0 = now(CLOCK_PROCESS_CPUTIME_ID);
        int rw = wave_measure_cost(argv[i], whole, NULL, &cw);
        double w1 = now(CLOCK_MONOTONIC), c1 = now(CLOCK_PROCESS_CPUTIME_ID);
        wave_set_preview(k, any);
        int rs = wave_first(argv[i], sampled, NULL, &cs);
        double w2 = now(CLOCK_MONOTONIC), c2 = now(CLOCK_PROCESS_CPUTIME_ID);
        if (rw || (rs && rs != WAVE_PREVIEW)) { printf("%d: not measured (%d, %d)\n", n, rw, rs); continue; }
        if (rs == 0) {                              /* (not a song for a preview: measured whole again) */
            printf("%d: %s %d/%u %.0f s | whole %.2f s (cpu %.2f) %llu frames | no preview\n", n, cw.codec, cw.bits, cw.rate,
                   cw.rate ? (double)cw.total / cw.rate : 0, w1 - w0, c1 - c0, (unsigned long long)cw.frames);
            if (!quiet) row(whole);
            continue;
        }
        int sum = 0, most = 0;
        for (int b = 0; b < WAVE_BINS; b++) {
            int d = abs(whole[b] - sampled[b]);
            sum += d;
            if (d > most) most = d;
        }
        printf("%d: %s %d/%u %.0f s | whole %.2f s (cpu %.2f) %llu frames | preview %.2f s (cpu %.2f) %llu frames | apart %.1f mean, %d most\n",
               n, cw.codec, cw.bits, cw.rate, cw.rate ? (double)cw.total / cw.rate : 0, w1 - w0, c1 - c0,
               (unsigned long long)cw.frames, w2 - w1, c2 - c1,
               (unsigned long long)cs.frames, sum / (double)WAVE_BINS, most);
        if (!quiet) { row(whole); row(sampled); }
        fflush(stdout);
    }
    return 0;
}

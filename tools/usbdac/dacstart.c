/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * dacstart: on the H2, start the USB gadget's capture and the H2's own DAC in
 * a chosen order, a mark in the kernel log before and after every step
 * (pstore keeps them across a reset). For the lock-up found 2026-12-13: the
 * H2 stops dead when its DAC starts while the UAC2 gadget's capture runs.
 * Run with the player stopped and the port a USB DAC (fathom-usbgadget dac).
 *
 *   dacstart STEPS [RATE [SECONDS [HOG]]]
 *     STEPS, done in order, one letter each:
 *       c  open the gadget's capture and start it        C  close it
 *       d  open the DAC and write silence until it starts D  close it
 *       o  open the DAC only (hw_params, prepare)
 *       s  start the DAC opened by o with the START ioctl (nothing queued)
 *       w  write silence to the DAC opened by o until it starts
 *       r  both running: read the capture, keep the DAC fed, SECONDS (3)
 *       p  wait a second                              u  wait a millisecond
 *       W  wait (looking every millisecond) until the computer sets a rate
 *       h  interrupts off for HOG microseconds (3000), through the test
 *          module stormwatch: a late interrupt handler, without the DAC
 *     RATE: 0 (default) = what the computer sends (the gadget's "Capture
 *     Rate"), 48000 when it sends nothing.
 *   The old relay's order is "cdr", the new one's "dcr".
 *
 * Built for the H2 (static, musl):
 *   mipsel-buildroot-linux-musl-gcc -O2 -static -I app -o dacstart tools/usbdac/dacstart.c
 */
#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <sound/asound.h>

#include "audio/alsa_hw.h"

static int g_kmsg = -1;

static void mark(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void mark(const char *fmt, ...)
{
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    int n = snprintf(line, sizeof line, "<4>dacstart: ");
    n += vsnprintf(line + n, sizeof line - (size_t)n, fmt, ap);
    va_end(ap);
    if (g_kmsg >= 0 && write(g_kmsg, line, (size_t)n) < 0) { /* (the mark is lost: stdout still has it) */ }
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    printf("%ld.%03ld %s\n", (long)t.tv_sec, t.tv_nsec / 1000000, line + 3);
    fflush(stdout);
}

/* The longest stretch with interrupts off since the last look, as the test
 * module stormwatch measures it (its 1 ms timer's lateness); -1 without it */
static long irqs_off_us(void)
{
    char b[24] = "";
    int fd = open("/sys/module/stormwatch/parameters/lat", O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    if (read(fd, b, sizeof b - 1) < 0) b[0] = '\0';
    if (lseek(fd, 0, SEEK_SET) == 0 && write(fd, "0", 1) < 0) { /* (not reset: the next look says so) */ }
    close(fd);
    return atol(b);
}

static int find_card(void)
{
    for (int n = 0; n < 8; n++) {
        char path[48], id[32] = "";
        snprintf(path, sizeof path, "/proc/asound/card%d/id", n);
        FILE *f = fopen(path, "re");
        if (!f) continue;
        if (!fgets(id, sizeof id, f)) id[0] = '\0';
        fclose(f);
        if (strstr(id, "UAC2")) return n;
    }
    return -1;
}

static long capture_rate(int card)
{
    char dev[32];
    snprintf(dev, sizeof dev, "/dev/snd/controlC%d", card);
    int fd = open(dev, O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    struct snd_ctl_elem_value v;
    memset(&v, 0, sizeof v);
    v.id.iface = SNDRV_CTL_ELEM_IFACE_PCM;
    snprintf((char *)v.id.name, sizeof v.id.name, "Capture Rate");
    long rate = ioctl(fd, SNDRV_CTL_IOCTL_ELEM_READ, &v) ? -1 : v.value.integer.value[0];
    close(fd);
    return rate;
}

static int sw_params(int fd, unsigned period, unsigned buffer, unsigned start, int silence)
{
    struct snd_pcm_sw_params sp;
    memset(&sp, 0, sizeof sp);
    sp.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
    sp.period_step = 1;
    sp.avail_min = period;
    sp.start_threshold = start;
    sp.stop_threshold = buffer;
    sp.xfer_align = 1;
    sp.boundary = alsa_boundary(buffer);
    /* as out_alsa.c: silence behind the audio, two periods at most. With
     * DACSTART_SILENCE=all, as it was until 2026-12-13: the whole ring zeroed
     * as it plays (and all of it at the start, with interrupts off). */
    if (silence && getenv("DACSTART_SILENCE")) {
        sp.silence_size = sp.boundary;
    } else if (silence) {
        sp.silence_threshold = period * 2;
        sp.silence_size = period;
    }
    return ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sp);
}

/* As uac_relay.c's cap_open: S32_LE stereo, 5 ms periods, 8 of them, started. */
static int cap_open(int card, unsigned rate, unsigned *period)
{
    char dev[32];
    snprintf(dev, sizeof dev, "/dev/snd/pcmC%dD0c", card);
    mark("capture: open %s", dev);
    int fd = open(dev, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) { mark("capture: open: %s", strerror(errno)); return -1; }
    struct snd_pcm_hw_params hp;
    hp_any(&hp);
    hp_mask_set(&hp, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    hp_mask_set(&hp, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S32_LE);
    hp_mask_set(&hp, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
    hp_int_set(&hp, SNDRV_PCM_HW_PARAM_CHANNELS, 2);
    hp_int_set(&hp, SNDRV_PCM_HW_PARAM_RATE, rate);
    int fast = rate > 96000;
    hp_int_set(&hp, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, (rate / (fast ? 400 : 200) + 7) & ~7u);
    hp_int_set(&hp, SNDRV_PCM_HW_PARAM_PERIODS, fast ? 16 : 8);
    mark("capture: hw_params %u Hz", rate);
    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hp)) { mark("capture: hw_params: %s", strerror(errno)); close(fd); return -1; }
    *period = hp_int(&hp, SNDRV_PCM_HW_PARAM_PERIOD_SIZE)->min;
    unsigned buffer = hp_int(&hp, SNDRV_PCM_HW_PARAM_BUFFER_SIZE)->min;
    if (sw_params(fd, *period, buffer, 1, 0) || ioctl(fd, SNDRV_PCM_IOCTL_PREPARE)) {
        mark("capture: sw_params/prepare: %s", strerror(errno));
        close(fd);
        return -1;
    }
    mark("capture: START (before)");
    if (ioctl(fd, SNDRV_PCM_IOCTL_START)) { mark("capture: start: %s", strerror(errno)); close(fd); return -1; }
    mark("capture: started, period %u, buffer %u", *period, buffer);
    return fd;
}

typedef struct {
    int fd;
    unsigned period, buffer, start;
    int32_t *zero;
} dac_t;

/* As out_alsa.c opens the H2's DAC for the relay: S32_LE or S24_LE stereo,
 * 25 ms periods, about a second of them, started once two are queued. */
static int dac_open(dac_t *d, unsigned rate)
{
    mark("dac: open");
    d->fd = open("/dev/snd/pcmC0D0p", O_RDWR | O_CLOEXEC);
    if (d->fd < 0) { mark("dac: open: %s", strerror(errno)); return -1; }
    static const int fmts[] = {SNDRV_PCM_FORMAT_S32_LE, SNDRV_PCM_FORMAT_S24_LE};
    struct snd_pcm_hw_params hp;
    int ok = 0;
    unsigned period = ((rate / 40) + 31) & ~31u;
    unsigned periods = (448u * 1024 / 8) / period;
    if (periods > rate / period) periods = rate / period;
    for (int k = 0; k < 4 && !ok; k++) {
        hp_any(&hp);
        hp_mask_set(&hp, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
        hp_mask_set(&hp, SNDRV_PCM_HW_PARAM_FORMAT, (unsigned)fmts[k / 2]);
        hp_mask_set(&hp, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
        hp_int_set(&hp, SNDRV_PCM_HW_PARAM_CHANNELS, 2);
        hp_int_set(&hp, SNDRV_PCM_HW_PARAM_RATE, rate);
        hp_int_set(&hp, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, period);
        hp_int_set(&hp, SNDRV_PCM_HW_PARAM_PERIODS, k % 2 ? 8 : periods);
        mark("dac: hw_params %u Hz %s, %u periods", rate, k / 2 ? "S24_LE" : "S32_LE", k % 2 ? 8 : periods);
        ok = ioctl(d->fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hp) == 0;
    }
    if (!ok) { mark("dac: hw_params: %s", strerror(errno)); close(d->fd); d->fd = -1; return -1; }
    d->period = hp_int(&hp, SNDRV_PCM_HW_PARAM_PERIOD_SIZE)->min;
    d->buffer = hp_int(&hp, SNDRV_PCM_HW_PARAM_BUFFER_SIZE)->min;
    d->start = d->period * 2;
    mark("dac: sw_params, prepare (period %u, buffer %u)", d->period, d->buffer);
    if (sw_params(d->fd, d->period, d->buffer, d->start, 1) || ioctl(d->fd, SNDRV_PCM_IOCTL_PREPARE)) {
        mark("dac: sw_params/prepare: %s", strerror(errno));
        close(d->fd);
        d->fd = -1;
        return -1;
    }
    d->zero = calloc((size_t)d->period * 2, sizeof(int32_t));
    mark("dac: prepared");
    return d->zero ? 0 : -1;
}

static int dac_write(dac_t *d, unsigned frames)
{
    struct snd_xferi x = {.buf = d->zero, .frames = frames};
    return ioctl(d->fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) ? -1 : (int)x.result;
}

/* Silence until it starts: one period (queued only), then the one that starts it */
static int dac_start_by_write(dac_t *d)
{
    mark("dac: write 1 of 2 (queued, no start yet)");
    if (dac_write(d, d->period) < 0) { mark("dac: write: %s", strerror(errno)); return -1; }
    mark("dac: write 2 of 2: THE START (before)");
    if (dac_write(d, d->period) < 0) { mark("dac: write: %s", strerror(errno)); return -1; }
    mark("dac: started (after)");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: dacstart STEPS [RATE [SECONDS]]\n"); return 2; }
    unsigned rate = argc > 2 ? (unsigned)atoi(argv[2]) : 0;
    int secs = argc > 3 ? atoi(argv[3]) : 3;
    g_kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    int card = find_card();
    long sent = card >= 0 ? capture_rate(card) : -1;
    if (!rate) rate = sent > 0 ? (unsigned)sent : 48000;
    mark("steps %s, gadget card %d, the computer sends %ld Hz, using %u", argv[1], card, sent, rate);
    int cap = -1;
    unsigned cap_period = 0;
    dac_t d = {.fd = -1};
    int32_t *buf = NULL;
    irqs_off_us();
    for (const char *s = argv[1]; *s; s++) {
        if (s > argv[1]) mark("step %c done: interrupts off for at most %ld us in it", s[-1], irqs_off_us());
        switch (*s) {
        case 'c':
            if (card < 0) { mark("no UAC2 gadget card"); return 1; }
            cap = cap_open(card, rate, &cap_period);
            if (cap < 0) return 1;
            buf = malloc((size_t)cap_period * 2 * sizeof(int32_t));
            break;
        case 'C':
            mark("capture: close");
            if (cap >= 0) close(cap);
            cap = -1;
            mark("capture: closed");
            break;
        case 'd':
            if (dac_open(&d, rate) || dac_start_by_write(&d)) return 1;
            break;
        case 'o':
            if (dac_open(&d, rate)) return 1;
            break;
        case 's':
            mark("dac: START ioctl (before)");
            if (ioctl(d.fd, SNDRV_PCM_IOCTL_START)) mark("dac: start: %s", strerror(errno));
            else mark("dac: started (after)");
            break;
        case 'w':
            if (dac_start_by_write(&d)) return 1;
            break;
        case 'D':
            mark("dac: close");
            if (d.fd >= 0) { ioctl(d.fd, SNDRV_PCM_IOCTL_DROP); close(d.fd); }
            d.fd = -1;
            mark("dac: closed");
            break;
        case 'u':
            usleep(1000);
            break;
        case 'W': {
            int n = 0;
            while ((sent = capture_rate(card)) <= 0 && n++ < 20000) usleep(1000);
            if (sent > 0 && argc <= 2) rate = (unsigned)sent;
            if (argc > 2 && !atoi(argv[2]) && sent > 0) rate = (unsigned)sent;
            mark("the computer set %ld Hz after %d looks", sent, n);
            break;
        }
        case 'h': {
            int fd = open("/sys/module/stormwatch/parameters/hog", O_WRONLY | O_CLOEXEC);
            const char *us = argc > 4 ? argv[4] : "3000";
            if (fd < 0 || write(fd, us, strlen(us)) < 0) mark("hog: %s", strerror(errno));
            if (fd >= 0) close(fd);
            mark("interrupts were off for %s us", us);
            break;
        }
        case 'p':
            mark("a second's wait");
            sleep(1);
            break;
        case 'r': {
            mark("both for %d s", secs);
            struct timespec t0, t;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            long got = 0, fed = 0, last = -1;
            for (;;) {
                clock_gettime(CLOCK_MONOTONIC, &t);
                long ms = (t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000;
                if (ms >= secs * 1000L) break;
                if (ms / 500 != last) { last = ms / 500; mark("running: %ld frames captured, %ld fed", got, fed); }
                if (d.fd >= 0) {
                    snd_pcm_sframes_t q = 0;
                    if (ioctl(d.fd, SNDRV_PCM_IOCTL_DELAY, &q) || q < (snd_pcm_sframes_t)d.period * 2) {
                        int w = dac_write(&d, d.period);
                        if (w < 0) { mark("dac: write: %s", strerror(errno)); break; }
                        fed += w;
                    }
                }
                if (cap >= 0) {
                    struct pollfd pf = {.fd = cap, .events = POLLIN};
                    if (poll(&pf, 1, 5) > 0) {
                        struct snd_xferi x = {.buf = buf, .frames = cap_period};
                        if (!ioctl(cap, SNDRV_PCM_IOCTL_READI_FRAMES, &x)) got += x.result;
                        else if (errno == EPIPE) { ioctl(cap, SNDRV_PCM_IOCTL_PREPARE); ioctl(cap, SNDRV_PCM_IOCTL_START); }
                    }
                } else {
                    usleep(5000);
                }
            }
            mark("ran: %ld frames captured, %ld fed", got, fed);
            break;
        }
        default:
            mark("unknown step %c", *s);
            return 2;
        }
    }
    if (cap >= 0) close(cap);
    if (d.fd >= 0) { ioctl(d.fd, SNDRV_PCM_IOCTL_DROP); close(d.fd); }
    mark("last step done: interrupts off for at most %ld us in it", irqs_off_us());
    mark("done, no lock-up");
    return 0;
}

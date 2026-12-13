/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Starting a thread nobody waits for, and making the calling thread yield to
 * the others: the same few lines stood wherever a worker is started. */
#ifndef FATHOM_THREAD_H
#define FATHOM_THREAD_H

#include <pthread.h>
#include <stddef.h>
#include <time.h>
#ifdef __linux__
#include <errno.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#include "core/clock.h"

/* fn(arg) on a detached thread, with a stack of `stack` bytes (0: the C
 * library's own size; the H2's RAM is why most ask for a small one). 0, or -1
 * if it couldn't be started. */
static inline int thread_detached(void *(*fn)(void *), void *arg, size_t stack)
{
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (stack) pthread_attr_setstacksize(&a, stack);
    int r = pthread_create(&t, &a, fn, arg);
    pthread_attr_destroy(&a);
    return r == 0 ? 0 : -1;
}

/* A flag one thread sets and another reads without a lock (a stop asked for,
 * a worker's "stopped"): read and written whole, as atomics, so the compiler
 * keeps no copy of it and ThreadSanitizer sees them ordered. flag_get(NULL): 0. */
static inline int flag_get(const volatile int *f) { return f ? __atomic_load_n(f, __ATOMIC_RELAXED) : 0; }
static inline void flag_set(volatile int *f, int v) { __atomic_store_n(f, v, __ATOMIC_RELAXED); }

/* A mutex with priority inheritance: a thread holding it runs at the
 * priority of the one waiting for it until it lets go (the playback thread
 * waits on the engine's and the Bluetooth output's). A plain mutex where
 * there is no such thing, or if it couldn't be made. */
static inline void mutex_init_pi(pthread_mutex_t *mu)
{
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
#if defined(__linux__) && defined(PTHREAD_PRIO_INHERIT)
    pthread_mutexattr_setprotocol(&ma, PTHREAD_PRIO_INHERIT);
#endif
    if (pthread_mutex_init(mu, &ma)) pthread_mutex_init(mu, NULL);
    pthread_mutexattr_destroy(&ma);
}

/* A condition whose timed wait (cond_wait_ms) ends by the clock that only
 * goes forward: one made plainly waits by the wall clock, and when the
 * network first gave the time (days ahead) a wait in progress ended early or
 * lasted that much longer. On Linux; elsewhere (the Mac, for the tests: no
 * pthread_condattr_setclock) a plain one, and cond_wait_ms counts on the
 * wall clock to match. */
static inline void cond_init_mono(pthread_cond_t *cv)
{
    pthread_condattr_t a;
    pthread_condattr_init(&a);
#ifdef __linux__
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
#endif
    pthread_cond_init(cv, &a);
    pthread_condattr_destroy(&a);
}

/* A wait (mu held) on a condition made by cond_init_mono, ms at most: 0 if
 * woken, ETIMEDOUT. ms is not under 0: what a negative time means (no wait,
 * or one without an end) is each caller's own, decided before this. */
static inline int cond_wait_ms(pthread_cond_t *cv, pthread_mutex_t *mu, int64_t ms)
{
    struct timespec ts;
#ifdef __linux__
    clock_gettime(CLOCK_MONOTONIC, &ts);
#else
    clock_gettime(CLOCK_REALTIME, &ts);
#endif
    ts.tv_sec += (time_t)(ms / 1000);
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    return pthread_cond_timedwait(cv, mu, &ts);
}

/* (with mu held) Waits for *done, which cv is signalled for, ms at most
 * (under 0: as long as it takes): *done at the end. For a condition made
 * plainly (PTHREAD_COND_INITIALIZER), so in steps of 100 ms counted on the
 * clock that only goes forward: a condition's wait goes by the wall clock,
 * which is set days ahead (or back) when the network first gives the time. */
static inline int cond_wait_flag(pthread_cond_t *cv, pthread_mutex_t *mu, const int *done, int ms)
{
    int64_t until = clock_ms() + ms;
    while (!*done) {
        if (ms < 0) { pthread_cond_wait(cv, mu); continue; }
        int64_t rest = until - clock_ms();
        if (rest <= 0) break;
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += (rest < 100 ? (long)rest : 100) * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(cv, mu, &ts);
    }
    return *done;
}

/* The calling thread's niceness (19: behind the music and the interface on
 * the H2's one core). On Linux a thread has its own; elsewhere this does
 * nothing, as before. (A file that calls it needs syscall() declared: its
 * own _GNU_SOURCE or _DEFAULT_SOURCE, as those that did this by hand had.) */
static inline void thread_nice(int n)
{
#ifdef __linux__
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), n);
#else
    (void)n;
#endif
}

/* ...and what it is now (0 where a thread has none of its own, or it can't
 * be read): for a thread that lowers it for part of its work and puts it
 * back. The player isn't always started at 0: one started from an SSH
 * session has that session's (10 on the H2). */
static inline int thread_nice_now(void)
{
#ifdef __linux__
    errno = 0;
    int n = getpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid));
    return errno ? 0 : n;
#else
    return 0;
#endif
}

#endif

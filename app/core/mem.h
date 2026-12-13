/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The memory the system says is available (/proc/meminfo's MemAvailable),
 * read in one place: what a file may ask for on the H2's 23 MB is decided
 * from it where FFmpeg opens one, where a Vorbis comment is read, where the
 * scan's helper is given its budget, and before a song's waveform is
 * measured. A read costs 110 us on the H2. */
#ifndef FATHOM_MEM_H
#define FATHOM_MEM_H

#include <stdio.h>

/* In kB; -1 if it can't be known (no /proc/meminfo: not Linux). */
static inline long mem_available_kb(void)
{
    FILE *f = fopen("/proc/meminfo", "re");
    if (!f) return -1;
    long kb = -1;
    char line[128];
    while (kb < 0 && fgets(line, sizeof line, f))
        if (sscanf(line, "MemAvailable: %ld", &kb) != 1) kb = -1;
    fclose(f);
    return kb;
}

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* dedupe DIR: file_dedupe (app/core/fsafe.c) on a folder, for trying it on
 * the H2 against an exFAT volume that holds a name twice (a computer's own
 * file systems can't): prints how many names it mended. */
#include <stdio.h>

#include "core/fsafe.h"

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: %s DIR\n", argv[0]); return 2; }
    printf("%d\n", file_dedupe(argv[1]));
    return 0;
}

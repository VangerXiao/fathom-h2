/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * h2boot (Fathom): a newer h2boot installing itself from the card.
 *
 * Updates over Wi-Fi put files on the card; the bootloader is in the flash,
 * which Linux on the H2 can't reach (the kernel has no driver for it). But
 * every h2boot loads whatever uImage the card has to the address it names and
 * jumps there, and h2boot has the code that writes the flash (the recovery
 * menu's Install or update). So:
 *
 *   - the player, asked to, puts the new h2boot on the card as /uImage, a
 *     uImage like any other that loads where h2boot itself runs, with the
 *     system's own kernel beside it as /uImage.prev, the marker of an update
 *     on trial (so the h2boot in the flash goes back to the kernel by itself
 *     if this never comes up), and /fathom/boot-install, which says what is
 *     asked for;
 *   - the h2boot in the flash starts it, knowing or not what it is;
 *   - the new one, running from memory, finds /uImage to be itself and the
 *     marker to ask for it: it checks the file to be written against the
 *     marker (length, CRC), builds what the flash should hold, and writes
 *     only if the flash differs, reading it back. Then it starts the kernel,
 *     with a word on its command line for the player.
 *
 * So an h2boot only ever installs itself, and only after it has come up on
 * this very player. The same goes for one already in the flash that meets a
 * newer one on the card: it starts it, and that one does the rest.
 *
 * This file is the part that needs no hardware (tests/test_bootinstall.c):
 * what an image and a marker say, the tar, what the flash should hold, and
 * the order of reads and writes. bootinstall-h2boot.c gives it the card and
 * the flash.
 */
#include "bootinstall.h"

#include <string.h>

/* ---- what the card says ---- */

static const char chain_name[] = "h2boot ";

static int id_char(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '-';
}

/* An id at s, ended by `end` or the text's end: its length, 0 for none */
static size_t id_len(const char *s, size_t max, char end)
{
    size_t n = 0;
    while (n < max && id_char(s[n]))
        n++;
    if (n == 0 || n > BI_ID_MAX)
        return 0;
    if (n < max && s[n] != end && s[n] != '\0')
        return 0;
    return n;
}

int bi_chain_id(const uint8_t header[64], char id[BI_ID_MAX + 1])
{
    /* (a uImage: 27 05 19 56, and its name in the last 32 bytes) */
    if (header[0] != 0x27 || header[1] != 0x05 || header[2] != 0x19 || header[3] != 0x56)
        return 0;
    const char *name = (const char *)header + 32;
    size_t k = sizeof chain_name - 1;
    if (memcmp(name, chain_name, k))
        return 0;
    size_t n = id_len(name + k, 32 - k, '\0');
    if (n == 0 || (k + n < 32 && name[k + n] != '\0'))
        return 0;
    memcpy(id, name + k, n);
    id[n] = '\0';
    return 1;
}

static int hex32(const char *s, size_t n, uint32_t *out)
{
    if (n != 8)
        return -1;
    uint32_t v = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        uint32_t d = c >= '0' && c <= '9' ? (uint32_t)(c - '0') : c >= 'a' && c <= 'f' ? (uint32_t)(c - 'a' + 10) : 16;
        if (d > 15)
            return -1;
        v = v << 4 | d;
    }
    *out = v;
    return 0;
}

static int dec32(const char *s, size_t n, uint32_t *out)
{
    if (n == 0 || n > 9)
        return -1;
    uint32_t v = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return -1;
        v = v * 10 + (uint32_t)(s[i] - '0');
    }
    *out = v;
    return 0;
}

int bi_marker_parse(const char *text, size_t len, struct bi_marker *m)
{
    int have_id = 0, have_file = 0;
    memset(m, 0, sizeof *m);
    size_t at = 0;
    while (at < len) {
        size_t end = at;
        while (end < len && text[end] != '\n')
            end++;
        const char *l = text + at;
        size_t n = end - at;
        if (n && l[n - 1] == '\r')
            n--;
        if (n > 3 && !memcmp(l, "id=", 3)) {
            size_t k = id_len(l + 3, n - 3, '\0');
            if (k != n - 3 || have_id)
                return -1;
            memcpy(m->id, l + 3, k);
            m->id[k] = '\0';
            have_id = 1;
        } else if (n > 6 && !memcmp(l, "erosq=", 6)) {
            /* "erosq=89abcdef 112640" */
            if (have_file || n < 6 + 8 + 2 || l[14] != ' ' || hex32(l + 6, 8, &m->crc) || dec32(l + 15, n - 15, &m->size))
                return -1;
            have_file = 1;
        } else if (n == 5 && !memcmp(l, "dry=1", 5)) {
            m->dry = 1;
        }
        /* (any other line: left to a later h2boot that knows it) */
        at = end + 1;
    }
    return have_id && have_file && m->size ? 0 : -1;
}

enum bi_chain bi_look(bi_read_fn rd, const char *me, int *asked, struct bi_marker *m)
{
    uint8_t header[64];
    char id[BI_ID_MAX + 1], text[256];
    *asked = 0;
    memset(m, 0, sizeof *m);
    if (rd("/uImage", header, sizeof header) != (int32_t)sizeof header || !bi_chain_id(header, id))
        return BI_CHAIN_NONE;
    int32_t n = rd(BI_MARKER, text, sizeof text);
    /* (one longer than this is none of ours) */
    if (n > 0 && n < (int32_t)sizeof text && bi_marker_parse(text, (size_t)n, m) == 0)
        *asked = 1;
    if (!strcmp(id, me))
        return BI_CHAIN_MINE;
    return *asked && !strcmp(m->id, id) ? BI_CHAIN_START : BI_CHAIN_STALE;
}

uint32_t bi_crc32(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = data;
    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        for (int i = 0; i < 8; i++)
            crc = crc >> 1 ^ (0xedb88320u & (0u - (crc & 1)));
    }
    return ~crc;
}

const char *bi_word(enum bi_result r)
{
    switch (r) {
    case BI_DONE: return "done";
    case BI_SAME: return "same";
    case BI_DRY_SAME: return "dry-same";
    case BI_DRY_DIFFERS: return "dry-differs";
    case BI_STALE: return "stale";
    case BI_NOT_ME: return "not-me";
    case BI_BAD_MARKER: return "bad-marker";
    case BI_NO_FILE: return "no-file";
    case BI_BAD_FILE: return "bad-file";
    case BI_NO_MEMORY: return "no-memory";
    case BI_FLASH_READ: return "flash-read";
    case BI_RESTORED: return "restored";
    case BI_BROKEN: return "broken";
    }
    return "unknown";
}

/* ---- the tar ---- */

/* A header's number: octal digits, then spaces or NULs */
static int octal(const uint8_t *s, size_t n, uint32_t *out)
{
    uint32_t v = 0;
    size_t i = 0;
    while (i < n && s[i] == ' ')
        i++;
    size_t digits = 0;
    for (; i < n && s[i] >= '0' && s[i] <= '7'; i++, digits++) {
        if (v >> 29)
            return -1;
        v = v << 3 | (uint32_t)(s[i] - '0');
    }
    for (; i < n; i++)
        if (s[i] != ' ' && s[i] != '\0')
            return -1;
    if (!digits)
        return -1;
    *out = v;
    return 0;
}

int bi_tar_find(const uint8_t *tar, size_t len, const char *name, const uint8_t **data, uint32_t *size)
{
    size_t want = strlen(name);
    if (want == 0 || want >= 100)
        return -1;
    size_t at = 0;
    while (at + 512 <= len) {
        const uint8_t *h = tar + at;
        if (h[0] == '\0')
            return -1;                          /* the end: not in it */
        uint32_t sum = 0, said, sz;
        for (int i = 0; i < 512; i++)
            sum += i >= 148 && i < 156 ? ' ' : h[i];
        if (octal(h + 148, 8, &said) || said != sum || octal(h + 124, 12, &sz))
            return -1;
        size_t body = at + 512;
        if (sz > len - body)
            return -1;
        if (!memcmp(h, name, want) && h[want] == '\0') {
            if (h[156] != '0' && h[156] != '\0')
                return -1;
            *data = tar + body;
            *size = sz;
            return 0;
        }
        at = body + ((size_t)sz + 511) / 512 * 512;
    }
    return -1;
}

/* ---- what the flash should hold ---- */

void bi_region(const struct bi_part *parts, int n, uint32_t block, uint32_t *off, uint32_t *len)
{
    uint32_t lo = 0xffffffffu, hi = 0;
    for (int i = 0; i < n; i++) {
        if (parts[i].offset < lo)
            lo = parts[i].offset;
        if (parts[i].offset + parts[i].length > hi)
            hi = parts[i].offset + parts[i].length;
    }
    if (n <= 0 || block == 0) {
        *off = *len = 0;
        return;
    }
    lo = lo / block * block;
    *off = lo;
    *len = (hi - lo + block - 1) / block * block;
}

int bi_patch(uint8_t *img, uint32_t img_off, uint32_t img_len, const struct bi_part *parts, int n, const uint8_t *tar,
             size_t tar_len)
{
    /* All of them found and fitting before any is put in */
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n; i++) {
            const uint8_t *d;
            uint32_t sz;
            const struct bi_part *p = &parts[i];
            if (p->offset < img_off || p->length > img_len || p->offset - img_off > img_len - p->length)
                return -1;
            if (bi_tar_find(tar, tar_len, p->name, &d, &sz) || sz == 0 || sz > p->length)
                return -1;
            if (pass) {
                memset(img + (p->offset - img_off), 0xff, p->length);
                memcpy(img + (p->offset - img_off), d, sz);
            }
        }
    }
    return 0;
}

/* ---- the order of things ---- */

/* buf written to the region and read back into check: 0 when it reads back
 * the same. (Read back whatever the write said of itself: one that failed
 * may have left the region as it should be, or as it was.) */
static int write_checked(const struct bi_flash *fl, uint32_t off, uint32_t len, const uint8_t *buf, uint8_t *check)
{
    for (int i = 0; i < BI_WRITES; i++) {
        fl->write(fl->ctx, off, len, buf);
        memset(check, 0, len);
        if (fl->read(fl->ctx, off, len, check) == 0 && !memcmp(check, buf, len))
            return 0;
    }
    return -1;
}

enum bi_result bi_install(const struct bi_marker *m, const char *me, const uint8_t *file, size_t file_len,
                          const struct bi_part *parts, int n, uint32_t block, const struct bi_flash *fl, uint8_t *img,
                          uint8_t *old, uint8_t *check, uint32_t cap)
{
    if (strcmp(m->id, me))
        return BI_NOT_ME;
    if (file_len != m->size || bi_crc32(0, file, file_len) != m->crc)
        return BI_BAD_FILE;
    uint32_t off, len;
    bi_region(parts, n, block, &off, &len);
    if (len == 0 || len > cap)
        return BI_NO_MEMORY;
    /* Read twice: what is written back if the write fails has to be what
     * was there, and what the result is compared with decides the write */
    if (fl->read(fl->ctx, off, len, old) < 0 || fl->read(fl->ctx, off, len, check) < 0 || memcmp(old, check, len))
        return BI_FLASH_READ;
    memcpy(img, old, len);
    if (bi_patch(img, off, len, parts, n, file, file_len))
        return BI_BAD_FILE;
    if (!memcmp(img, old, len))
        return m->dry ? BI_DRY_SAME : BI_SAME;
    if (m->dry)
        return BI_DRY_DIFFERS;
    if (fl->writing)
        fl->writing(fl->ctx);
    return bi_write_region(fl, off, len, img, old, check);
}

enum bi_result bi_write_region(const struct bi_flash *fl, uint32_t off, uint32_t len, const uint8_t *img, const uint8_t *old,
                               uint8_t *check)
{
    if (write_checked(fl, off, len, img, check) == 0)
        return BI_DONE;
    if (!old)
        return BI_BROKEN;
    return write_checked(fl, off, len, old, check) == 0 ? BI_RESTORED : BI_BROKEN;
}

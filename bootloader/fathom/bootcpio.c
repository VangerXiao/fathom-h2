/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * h2boot (Fathom): a few files handed to Linux in memory.
 *
 * On an exFAT card the bootloader only reads. What it used to write there
 * (the Bluetooth and Wi-Fi chip's firmware out of the stock system in the
 * flash, which Linux has no driver for) goes to Linux in RAM instead: a cpio
 * archive in the "newc" format, uncompressed, whose place and length the
 * kernel is told on its command line (rd_start=, rd_size=). The kernel unpacks
 * it into its root file system after its own built-in one
 * (init/initramfs.c, do_populate_rootfs) and gives the memory back; a script
 * there copies the files to the card.
 *
 * What the kernel's unpacker asks of the archive, and gets here:
 *   - each entry starts on a multiple of 4 bytes: a header of 110 characters
 *     ("070701", then 13 numbers of 8 hex digits), the name with its 0,
 *     zeros up to a multiple of 4, the file's bytes, zeros up to a multiple
 *     of 4 again;
 *   - a name's length counts its 0, and the name ends in one;
 *   - a folder is made only by its own entry (mode 04xxxx, no bytes): a file
 *     whose folder isn't there is skipped without a word, so a folder's
 *     entry comes before anything in it (checked here);
 *   - a file with 2 links or more is looked up among the entries before it
 *     as a hard link by its inode number: every file here has 1, and a
 *     number of its own;
 *   - the entry named "TRAILER!!!" ends it; after it, only zeros.
 * A folder the root file system already has would get this archive's
 * permissions and owner: hand over a folder of one's own.
 *
 * Plain C with no allocation and nothing printed, so the same code runs in
 * tests/test_bootcpio.c on the host.
 */
#include "bootcpio.h"

#include <string.h>

#define MODE_DIR  0040000u
#define MODE_FILE 0100000u
#define MODE_TYPE 0170000u

/* the header's numbers, in their order */
enum { F_INO, F_MODE, F_UID, F_GID, F_NLINK, F_MTIME, F_SIZE, F_DEVMAJOR, F_DEVMINOR, F_RDEVMAJOR, F_RDEVMINOR, F_NAMESIZE, F_CHECK, F_COUNT };

static uint32_t pad4(uint32_t n) { return (n + 3) & ~3u; }

static void put_hex(uint8_t *p, uint32_t v)
{
    static const char digits[] = "0123456789ABCDEF";
    for(int i = 7; i >= 0; i--) {
        p[i] = (uint8_t)digits[v & 15];
        v >>= 4;
    }
}

/* (only ever a number put_hex wrote) */
static uint32_t get_hex(const uint8_t *p)
{
    uint32_t v = 0;
    for(int i = 0; i < 8; i++)
        v = v << 4 | (uint32_t)(p[i] <= '9' ? p[i] - '0' : p[i] - 'A' + 10);
    return v;
}

static uint32_t field(const uint8_t *head, int f) { return get_hex(head + 6 + 8 * f); }

/* A name's length, or 0 for one that can't be: empty or too long, a "/" first
 * or last or two in a row, a part that is "." or "..", the trailer's own. */
static uint32_t name_len(const char *name)
{
    if(!name)
        return 0;
    uint32_t n = 0, part = 0;                         /* part: where the one being read began */
    for(;; n++) {
        if(n > BOOTCPIO_NAME_MAX)
            return 0;
        if(name[n] && name[n] != '/')
            continue;
        uint32_t l = n - part;
        if(!l || (l == 1 && name[part] == '.') || (l == 2 && name[part] == '.' && name[part + 1] == '.'))
            return 0;
        if(!name[n])
            break;
        part = n + 1;
    }
    if(n == 10 && !memcmp(name, "TRAILER!!!", 10))
        return 0;
    return n;
}

/* The entry of this name (n characters) among those added: its mode, or 0. */
static uint32_t find(const struct bootcpio *c, const char *name, uint32_t n)
{
    for(uint32_t at = 0; at + BOOTCPIO_HDR <= c->len;) {
        const uint8_t *head = c->buf + at;
        uint32_t namesize = field(head, F_NAMESIZE);
        if(namesize == n + 1 && !memcmp(head + BOOTCPIO_HDR, name, n))
            return field(head, F_MODE);
        at += pad4(BOOTCPIO_HDR + namesize) + pad4(field(head, F_SIZE));
    }
    return 0;
}

/* An entry's header and name at p, padded: how many bytes that made. */
static uint32_t put_head(uint8_t *p, uint32_t ino, uint32_t mode, uint32_t nlink, uint32_t size,
                         const char *name, uint32_t n)
{
    uint32_t total = pad4(BOOTCPIO_HDR + n + 1);
    uint32_t v[F_COUNT] = {0};                        /* (owner root, no time, no device, no checksum) */
    v[F_INO] = ino;
    v[F_MODE] = mode;
    v[F_NLINK] = nlink;
    v[F_SIZE] = size;
    v[F_NAMESIZE] = n + 1;
    memcpy(p, "070701", 6);
    for(int f = 0; f < F_COUNT; f++)
        put_hex(p + 6 + 8 * f, v[f]);
    memcpy(p + BOOTCPIO_HDR, name, n);
    memset(p + BOOTCPIO_HDR + n, 0, total - BOOTCPIO_HDR - n);
    return total;
}

int32_t bootcpio_begin(struct bootcpio *c, void *buf, uint32_t cap, uint32_t block)
{
    if(!c)
        return BOOTCPIO_BAD;
    memset(c, 0, sizeof *c);
    c->ended = 1;                                     /* (until it has begun: nothing can be added) */
    if(!buf || block < 4 || (block & (block - 1)))
        return BOOTCPIO_BAD;
    if(cap > 0x7fffffffu)                             /* (the lengths returned are signed) */
        cap = 0x7fffffffu;
    cap &= ~(block - 1);
    if(cap < BOOTCPIO_TRAILER)
        return BOOTCPIO_FULL;
    c->buf = buf;
    c->cap = cap;
    c->block = block;
    c->ino = 1;
    c->ended = 0;
    return 0;
}

static int32_t add(struct bootcpio *c, const char *name, uint32_t mode, uint32_t nlink,
                   const void *data, uint32_t len)
{
    if(!c || !c->buf || c->ended || (len && !data))
        return BOOTCPIO_BAD;
    uint32_t n = name_len(name);
    if(!n || find(c, name, n))
        return BOOTCPIO_BAD;
    uint32_t in = n;                                  /* the folder it's in: there, and a folder */
    while(in && name[in] != '/')
        in--;
    if(in && (find(c, name, in) & MODE_TYPE) != MODE_DIR)
        return BOOTCPIO_BAD;

    /* room for it, and for the trailer after it */
    uint32_t head = pad4(BOOTCPIO_HDR + n + 1);
    uint32_t room = c->cap - c->len - BOOTCPIO_TRAILER;
    if(head > room || len > room - head || pad4(len) > room - head)
        return BOOTCPIO_FULL;

    uint8_t *p = c->buf + c->len;
    p += put_head(p, c->ino++, mode, nlink, len, name, n);
    if(len)
        memcpy(p, data, len);
    memset(p + len, 0, pad4(len) - len);
    c->len += head + pad4(len);
    return (int32_t)c->len;
}

int32_t bootcpio_dir(struct bootcpio *c, const char *name, uint32_t mode)
{
    return add(c, name, MODE_DIR | (mode & 07777u), 2, 0, 0);
}

int32_t bootcpio_file(struct bootcpio *c, const char *name, const void *data, uint32_t len, uint32_t mode)
{
    return add(c, name, MODE_FILE | (mode & 07777u), 1, data, len);
}

int32_t bootcpio_end(struct bootcpio *c)
{
    if(!c || !c->buf)
        return BOOTCPIO_BAD;
    if(c->ended)
        return (int32_t)c->len;
    c->len += put_head(c->buf + c->len, 0, 0, 1, 0, "TRAILER!!!", 10);
    uint32_t end = (c->len + c->block - 1) & ~(c->block - 1);
    memset(c->buf + c->len, 0, end - c->len);
    c->len = end;
    c->ended = 1;
    return (int32_t)c->len;
}

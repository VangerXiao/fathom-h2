/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Addresses and names taken from network answers (a feed, a search, the
 * radio directory, GitHub's release), checked in one place before they are
 * kept on the card or fetched. A JSON string or an XML attribute can hold
 * anything once decoded: a line break in a feed's address written to
 * shows.txt made two shows of one, and an address on the home network named
 * by a stranger's feed or a station's song title made the H2 ask a router or
 * a NAS for it.
 */
#ifndef FATHOM_NETURL_H
#define FATHOM_NETURL_H

#include <stddef.h>
#include <string.h>

/* net_url_ok's flags */
#define NET_URL_PUBLIC 1    /* its host out on the internet (net_host_public), not a home network's */

/* 1 if url can be kept and fetched: http:// or https:// with a host after
 * it, no byte that is a space or a control character, no '|' (the end of an
 * address in radio.txt), shorter than cap bytes (it fits whole where it's
 * kept: cut, it would be another address), and with NET_URL_PUBLIC, a host
 * out on the internet. 0 otherwise (NULL too). */
int net_url_ok(const char *url, size_t cap, int flags);

/* The host of an http(s) address is out on the internet, by its name or
 * its four-part number: 1, else 0. Refused: no dot in it ("localhost",
 * "nas"), an IPv6 number, a login, the names a home or office network gives
 * its own hosts (.local, .lan, fritz.box, ...), and the numbers of private,
 * loopback, link-local, shared (CGNAT) and multicast networks, however
 * written ("10.1" and "0xc0.0xa8.1.1" are refused: only four plain decimal
 * parts are read). dyn: a dynamic-DNS name (duckdns.org, myfritz.net, ...:
 * a server at home with a public name) is refused too. */
int net_host_public(const char *url, int dyn);

/* 1 if both addresses are http(s) and name the same host and port. */
int net_same_host(const char *a, const char *b);

/* The host of an address, for a log line or a message (never the whole
 * address: it may carry a login or a subscriber's key): what follows "://"
 * (the whole string if there is none), a login before '@' dropped, the port
 * cut, an IPv6 number kept in its brackets, lower-cased, at most cap - 1
 * bytes. "" for NULL. In the header, not neturl.c: the decoders use it too,
 * and fathom-scan links them without the net folder's files. */
static inline void net_url_host(const char *url, char *out, size_t cap)
{
    if (!cap) return;
    out[0] = '\0';
    if (!url) return;
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    size_t n = strcspn(p, "/?#");                    /* the authority: [login@]host[:port] */
    for (size_t i = 0; i < n; i++) if (p[i] == '@') { p += i + 1; n -= i + 1; i = (size_t)-1; }
    size_t h = 0;
    if (n && p[0] == '[') { while (h < n && p[h] != ']') h++; if (h < n) h++; }   /* ("[::1]:8080") */
    else while (h < n && p[h] != ':') h++;
    if (h >= cap) h = cap - 1;
    for (size_t i = 0; i < h; i++) out[i] = (char)(p[i] >= 'A' && p[i] <= 'Z' ? p[i] + 32 : p[i]);
    out[h] = '\0';
}

/* 1 if s, from an answer, can name one file on the card (FAT) and be kept
 * in a line of the settings: not empty, not "." or "..", under
 * NET_NAME_MAX bytes, with no space or control character and none of
 * / \ : * ? " < > | (a release's file, its tag). */
#define NET_NAME_MAX 128
int net_name_ok(const char *s);

/* s percent-encoded into out at o (cap: out's size), for a query: letters,
 * digits and - . _ ~ as they are, a space as '+' when plus is set, every
 * other byte %XX; stops while 4 bytes are left, out NUL-terminated. The new
 * length (o, moved on). */
size_t net_url_put(char *out, size_t o, size_t cap, const char *s, int plus);

/* A name from an answer (a title, an author) as one line of text, as it's
 * kept in the card's line-by-line files: each control character (a tab, a
 * line break) becomes a space; at most cap - 1 bytes, never half a UTF-8
 * character. */
void net_one_line(char *dst, size_t cap, const char *s);

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Updates over Wi-Fi: the parts that need no network, so the desktop tests
 * can run them (the device's updater.c fetches and drives them).
 *
 *   - which release is newer (semver; a dev build v0.7.0-12-gabc123 counts
 *     as 0.7.0);
 *   - GitHub's answer for the latest release: its tag, the zip, its size and
 *     digest;
 *   - staging: the zip's sd/ unpacked into STAGE/sd, every file checked
 *     against the zip's about/SHA256SUMS (and its CRC);
 *   - installing: each staged file renamed over the card's (vfat replaces the
 *     old file's directory entry in place, so the name is never missing),
 *     the kernel last, with the old one kept as uImage.prev. A marker makes
 *     an install cut short (power lost) finish at the next start, so the
 *     kernel and its Wi-Fi modules never stay from different releases. The
 *     player replaced is kept as fathom/bin/fathom-player.prev, and the new
 *     one marked (fathom/player-new) until it reaches its main loop: S90fathom
 *     puts the old one back if the new one can't start.
 *
 * Only the release's own files are written: settings, the library, playlists,
 * keys, Wi-Fi networks, EQs and themes on the card are never in a release.
 * Files an older release had and this one doesn't are left, as when a person
 * copies sd/ over the card by hand.
 */
#ifndef FATHOM_UPDATE_H
#define FATHOM_UPDATE_H

#include <stddef.h>
#include <stdint.h>

#include "net/http.h"

#define UPDATE_API "https://api.github.com/repos/raparc0r/fathom-h2/releases/latest"

/* "v0.7.0", "0.7.0", "v0.7.0-12-gabc1234", "v0.7.0-dirty": 0 and v[3].
 * A pre-release ("v0.8.0-rc1"): 1 (v set). Anything else: -1. */
int update_parse_version(const char *s, int v[3]);
/* 1 if the release tagged `latest` should be offered to a player running
 * `running`: a release (not a pre-release) newer than it. A running version
 * that can't be read ("unknown") is older than any release. */
int update_is_newer(const char *latest, const char *running);

/* Automatic checks (Settings > About > Check automatically): 1 if one is due
 * at `now`, the last answer (last_ok) 8 hours old (three times a day: a
 * release is seen the day it's out, where once a day could take until the
 * next; the check is one small request, with the H2 idle on Wi-Fi) and the
 * last try an hour old (a failed one isn't retried sooner). Seconds, as time() gives them; 0 for
 * never. A clock set back since (NTP after a start without it) makes it due.
 * 64 bits: a long is 32 on the H2, and the seconds pass what it holds in 2038. */
#define UPDATE_AUTO_EVERY (8 * 3600)
#define UPDATE_AUTO_RETRY 3600
int update_auto_due(int64_t now, int64_t last_ok, int64_t last_try);

/* A release's notes start with a few points, each a line "- ...", before the
 * first heading ("## Fresh install"): what's new in it. update_notes_summary
 * takes them as the points screen reads them, a point per line, one under
 * another ("  - ...") kept with two spaces before it: what make-release.sh
 * writes to whatsnew.txt for the version installed, here for one not yet
 * installed (Updates > What's new). Markdown's marks are left out (**bold**,
 * `code`, a [link](address) keeps its words), as are bytes that aren't text;
 * UPDATE_NOTES_POINTS points at most, each UPDATE_NOTES_POINT bytes at most,
 * none cut inside a character. Notes without such points: "". */
#define UPDATE_NOTES_MAX    1024
#define UPDATE_NOTES_POINTS 8
#define UPDATE_NOTES_POINT  200
void update_notes_summary(const char *notes, char *out, size_t cap);

typedef struct {
    char tag[32];           /* "v0.8.0" */
    char asset[128];        /* "fathom-h2-0.8.0.zip" */
    char url[512];          /* its browser_download_url (GitHub redirects it to its storage) */
    int64_t size;           /* bytes */
    char sha256[65];        /* GitHub's digest of it, "" if it didn't give one */
    char notes[UPDATE_NOTES_MAX];   /* what's new in it: its notes' summary (update_notes_summary), "" none */
} update_release_t;

/* GitHub's answer for the latest release is read whole, up to this. 0.7.0's
 * was 8 KB, most of it the notes; long notes (escaped in JSON, about 1.5 KB an
 * asset beside them) can pass 64 KB, which was the cap: the check then failed
 * as "Couldn't reach GitHub" on every H2 until the notes were shortened. The
 * buffer is the check's only, for under a second. */
#define UPDATE_ANSWER_MAX (256 << 10)

/* GitHub's /releases/latest answer: 0, or -1 (no tag, a draft or pre-release,
 * or no release zip: an asset fathom-h2-VERSION.zip, else any fathom-h2-*.zip). */
int update_parse_release(const char *json, size_t len, update_release_t *r);

/* Errors, for the UI's words (update_error_text). */
enum {
    UPDATE_OK, UPDATE_ERR_NET, UPDATE_ERR_ANSWER, UPDATE_ERR_SPACE, UPDATE_ERR_DOWNLOAD,
    UPDATE_ERR_DAMAGED, UPDATE_ERR_ZIP, UPDATE_ERR_WRITE, UPDATE_ERR_INSTALL, UPDATE_ERR_CANCELLED,
    UPDATE_ERR_TOO_LONG,
    UPDATE_ERR_UNINSTALL,   /* Install refused: Uninstall Fathom has HiBy's update.upt ready */
};
const char *update_error_text(int err);
/* What the check's fetch of the latest release gave (http_get's result: the
 * answer's length, -1 not reached, -2 longer than UPDATE_ANSWER_MAX, -3 the
 * server said no) as one of the errors above: UPDATE_OK for an answer to
 * read, UPDATE_ERR_ANSWER for an empty one, UPDATE_ERR_TOO_LONG for one too
 * long (GitHub was reached: "couldn't reach" would send people looking at
 * their Wi-Fi), else UPDATE_ERR_NET. */
int update_check_error(long n);

/* SHA-256 of a file, as hex: 0, -1. progress may be NULL. */
int update_file_sha256(const char *path, char hex[65], http_progress_fn progress, void *ctx,
                       const volatile int *abort);

/* Bytes free where path is (statvfs), and the card's cluster size. */
int64_t update_free_space(const char *path, long *cluster);
/* What staging zip_path needs on the card beyond the zip itself (its sd/
 * files rounded up to clusters, and the copies kept: kept_size, the kernel's
 * and the player's sizes), or -1. */
int64_t update_stage_needs(const char *zip_path, long cluster, int64_t kept_size);

/* Unpack the release's sd/ from zip_path into STAGE/sd (STAGE created),
 * checking every file against about/SHA256SUMS; STAGE/READY is written last.
 * progress: bytes written of the sd/ files' total. UPDATE_OK or an error. */
int update_stage(const char *zip_path, const char *stage, http_progress_fn progress, void *ctx,
                 const volatile int *abort);

/* Install STAGE/sd onto the card (card: its top folder), as above; STAGE is
 * removed afterwards. UPDATE_OK, or an error: with STAGE/INSTALLING there the
 * install had begun (update_resume finishes it at the next start, and the
 * stage must not be removed: update_install_begun); without it nothing has
 * moved (UPDATE_ERR_SPACE: no room for the old kernel's copy, the stage still
 * ready). Restart afterwards for the new kernel. */
int update_install(const char *card, const char *stage);
/* Whether an install of STAGE has begun and isn't finished. */
int update_install_begun(const char *stage);
/* At start: an install cut short? 1 and finished (restart now), 0 nothing
 * to do, -1 it failed again. A stage left from before (a download, or ready
 * and never installed) is removed. */
int update_resume(const char *card, const char *stage);

/* rm -r (for a stage): 0, -1. */
int update_remove_tree(const char *dir);

/* ---- a newer bootloader, which installs itself (bootloader/fathom/bootinstall.c) ----
 *
 * The bootloader (h2boot) is in the H2's flash, which Linux can't reach. A
 * release brings what a new one needs to install itself in the card's
 * fathom/boot/ (tools/bootloader/mkchain.py): h2boot.uimage, the bootloader
 * as a system image the one in the flash starts from the card as it would a
 * kernel; bootloader.erosq, what the new one then writes to the flash; and
 * h2boot.txt, which names them. bootup_arm sets the card up for that start,
 * and the player restarts; bootup_finish, at the start after it, clears up
 * and says what came of it. Nothing here touches the flash.
 *
 * On the card while it is armed (and after a cut, until bootup_finish):
 *   fathom/boot-install            what is asked for (the new h2boot reads it)
 *   uImage                         the new h2boot
 *   uImage.prev                    the system's kernel
 *   uImage.older, fathom/wifi/modules.older
 *                                  the kernel and modules from before the last
 *                                  update, out of the way: h2boot's way back
 *                                  (bootpick.c) puts modules.prev in place
 *                                  with uImage.prev, and these modules aren't
 *                                  that kernel's
 *   fathom/boot-new                an update on trial, to the h2boot in the
 *                                  flash: two starts that don't get to the
 *                                  player, and it puts uImage.prev back
 */
#define BOOTUP_ID_MAX 24
typedef struct {
    char id[BOOTUP_ID_MAX + 1];             /* the release's h2boot */
    uint32_t erosq_crc, erosq_size;         /* bootloader.erosq */
    uint32_t image_crc, image_size;         /* h2boot.uimage */
} bootup_release_t;

/* What the card's fathom/boot/h2boot.txt says: 0, or -1 for none, one that
 * doesn't say all of it, or files that aren't the lengths it gives. */
int bootup_release(const char *card, bootup_release_t *r);

/* From the kernel's command line: the h2boot that started this system
 * ("fathom.h2boot=", "" from one before it said so) and what came of an
 * install ("fathom.blinstall=", "" none). */
void bootup_cmdline(const char *line, char *id, size_t id_cap, char *word, size_t word_cap);
/* 1 when the h2boot that started this system was loaded over USB (a
 * computer's jztool: "fathom.usb=1"), and so isn't the flash's: nothing is
 * known then of what the flash holds. */
int bootup_usb(const char *line);

/* 1 if the release's h2boot isn't the one in the flash: running is the one
 * that started this system, which is the flash's unless it was itself
 * started from the card (word), and then only when it says it is in the
 * flash now ("done", "same"). */
int bootup_differs(const bootup_release_t *r, const char *running, const char *word);

enum { BOOTUP_OK, BOOTUP_ERR_FILES, BOOTUP_ERR_BUSY, BOOTUP_ERR_SPACE, BOOTUP_ERR_WRITE };
/* The card set up for the new h2boot to be started and install itself (dry:
 * everything but the write, for a trial). BOOTUP_OK: restart now. Anything
 * else: the card is as it was. ERR_FILES: fathom/boot isn't whole (each file
 * is checked against h2boot.txt, by CRC). ERR_BUSY: an update is on trial
 * or half undone, or /uImage isn't a kernel. */
int bootup_arm(const char *card, int dry);

enum {
    BOOTUP_NONE,            /* nothing was armed */
    BOOTUP_DONE,            /* written to the flash, and read back */
    BOOTUP_SAME,            /* the flash had it already */
    BOOTUP_TRIAL,           /* a trial: started from the card, nothing written */
    BOOTUP_NOT_STARTED,     /* the new h2boot never said anything: not started, or it didn't come up */
    BOOTUP_UNCHANGED,       /* it came up and didn't write, or wrote and put back what was there */
    BOOTUP_BROKEN,          /* the write failed and what was there couldn't be put back */
};
/* At a start, with what its command line said (bootup_cmdline): the card
 * back as it was before bootup_arm (the kernel as /uImage, the older one as
 * /uImage.prev), and what came of it. One look at the card when nothing was
 * armed. A start with no word, by the release's own h2boot: it is in the
 * flash, so BOOTUP_DONE (the word was an earlier start's, cut while this
 * cleared up). */
int bootup_finish(const char *card, const char *running, const char *word);

#endif

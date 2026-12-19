# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# The microSD card, for the scripts that mount it or wait for it (S01bootlog,
# fathom-sdcard, fathom-usbdisk, S90fathom): sourced, ". /usr/lib/fathom/card.sh".

MNT=/mnt/sd
CARD_OUT=/var/run/fathom-card-out       # (exists while the card is out or unusable)
CARDOUT_PID=/var/run/fathom-cardout.pid
BOOTLOG_BUSY=/var/run/fathom-bootlog.busy   # (exists while S01bootlog's report is being written to the card)
CARD_WHY=/var/run/fathom-card-why       # ("clusters": an exFAT card refused, card_exfat_too_many; fathom-cardout says so)
CARD_MAX_CLUSTERS=16777216

# Hundredths of a second since the kernel started, in $cs, for the scripts
# that time what they wait for (no program run: read is the shell's own, and
# busybox's sleep isn't, so counting sleeps runs slow). 0 if it can't be read;
# the "1" before the fraction: "08" would be taken for octal.
now_cs() {
    cs=0
    read -r card_up card_rest < /proc/uptime 2>/dev/null || return 0
    case "$card_up" in *[0-9].[0-9][0-9]) cs=$(( ${card_up%.*} * 100 + 1${card_up#*.} - 100 )) ;; esac
}

# The card's disk (mmcblkN), by its slot: MSC0, 13450000.mmc (MSC1 is Wi-Fi).
# mmcblk0 since the device tree numbers the slots, but a card back from being
# out may come as another one.
card_disk() {
    for b in /sys/block/mmcblk*; do
        [ -e "$b" ] || continue             # (none: no readlink run for nothing, S01bootlog asks 20 times a second)
        case "$(readlink -f "$b")" in */13450000.mmc/*) echo "${b##*/}"; return 0 ;; esac
    done
    return 1
}

# An exFAT volume on $1 with more than CARD_MAX_CLUSTERS clusters. The kernel
# reads the volume's map of them (a bit each) in whole at mount and keeps it,
# with a buffer head for each 512 bytes of it (fs/exfat/balloc.c): about
# 2.3 MB at the limit, of the H2's 26 MB. A card formatted as computers do by
# default stays under it up to 2 TB (128 KB clusters); 4 KB clusters on a
# 256 GB card would take 9 MB, and the player would run out. Read from the
# volume's first sector: "EXFAT" at 3, the count at 92 (little-endian, as the
# H2 is). Anything else, or a sector that can't be read: not refused here.
card_exfat_too_many() {
    [ "$(dd if="$1" bs=1 skip=3 count=5 2>/dev/null)" = EXFAT ] || return 1
    ce_n=$(od -An -tu4 -j92 -N4 "$1" 2>/dev/null) || return 1
    for ce_w in $ce_n; do ce_n=$ce_w; done      # (the number alone: od pads it, before and maybe after)
    case "$ce_n" in ''|*[!0-9]*) return 1 ;; esac
    # (a count of 9 digits or more is over it: no 32-bit sum in the shell)
    [ ${#ce_n} -gt 8 ] || [ "$ce_n" -gt $CARD_MAX_CLUSTERS ]
}

# Mount disk $1 on /mnt/sd: its first partition, or the whole disk; FAT32 or
# exFAT (the kernel has both, and each refuses the other's at once, by its
# first sector); prints the device it mounted.
# The partition that has Fathom on it, when the first hasn't: a card a Mac
# formatted with a GUID table may start with a small FAT32 partition (EFI)
# before the exFAT one, and the first partition would mount, empty.
# gid=33, fmask and dmask 0002: every file root's and writable by www-data's
# group too, which only the network drive's lighttpd runs as (fathom-share:
# shut in a folder of its own that holds the music folder alone). FAT has
# one owner and one mode for all its files; before, only root could write.
# dirsync: a file renamed over another (how settings, the queue, playlists...
# are saved) has its entry written at once. Without it the entry on the card
# goes on naming the old file's clusters for up to 30 s after they're freed:
# a power cut then leaves it dangling, and the next save trips over it.
# errors=continue: the kernel's answer to a damaged FAT is to make the card
# read-only (its default), which here means nothing is saved, at every start,
# until someone repairs the card on a computer (there's no fsck on the H2).
# Carrying on lets the next save replace the bad entry instead.
# exFAT takes the same options with the same meaning (fs/exfat/super.c), and
# has no more of a journal or a check on the H2 than FAT has.
# An exFAT volume with too many clusters isn't mounted (card_exfat_too_many),
# and CARD_WHY says so when nothing else is.
card_mount() {
    [ -n "$1" ] || return 1
    rm -f $CARD_WHY
    cm_many=
    cm_opts=rw,noatime,dirsync,errors=continue,gid=33,fmask=0002,dmask=0002
    cm_first=
    cm_devs=
    for d in /dev/${1}p1 /dev/${1}p2 /dev/${1}p3 /dev/${1}p4; do [ -b "$d" ] && cm_devs="$cm_devs $d"; done
    [ -n "$cm_devs" ] || cm_devs=/dev/$1            # (no partition table: the whole disk)
    for d in $cm_devs; do
        [ -b "$d" ] || continue
        for card_fs in vfat exfat; do
            [ $card_fs = exfat ] && card_exfat_too_many "$d" && { cm_many=1; break; }
            mount -t $card_fs -o $cm_opts "$d" $MNT 2>/dev/null || continue
            card_has_fathom && { echo "$d"; return 0; }
            [ -n "$cm_first" ] || cm_first="$d:$card_fs"
            umount $MNT 2>/dev/null
            break
        done
    done
    # Partitions, and none of them mounts: the whole disk, as before (a card
    # formatted without a table whose first sector happens to look like one)
    if [ -z "$cm_first" ] && [ "$cm_devs" != /dev/$1 ] && [ -b /dev/$1 ]; then
        for card_fs in vfat exfat; do
            [ $card_fs = exfat ] && card_exfat_too_many /dev/$1 && { cm_many=1; break; }
            mount -t $card_fs -o $cm_opts /dev/$1 $MNT 2>/dev/null || continue
            card_has_fathom && { echo /dev/$1; return 0; }
            cm_first=/dev/$1:$card_fs
            umount $MNT 2>/dev/null
            break
        done
    fi
    # None has Fathom: the first that mounted, as it always was (the callers say what's missing)
    [ -n "$cm_first" ] && mount -t "${cm_first#*:}" -o $cm_opts "${cm_first%:*}" $MNT 2>/dev/null && { echo "${cm_first%:*}"; return 0; }
    [ -n "$cm_many" ] && echo clusters > $CARD_WHY
    return 1
}

# (read by the shell: a grep here was a program started at every look, and
# the start-up scripts look several times)
card_mounted() {
    while read -r cm_dev cm_mnt cm_rest; do
        [ "$cm_mnt" = "$MNT" ] && return 0
    done < /proc/mounts
    return 1
}
card_has_fathom() { [ -x $MNT/fathom/bin/fathom-player ]; }

# Before the card is unmounted while the H2 stays on (USB drive mode): the
# start-up's report is written in the background, 8 s in (S01bootlog), and for
# the half second that takes the card is busy. Being written just now, it's
# waited for: 5 s at most (a mark left by a report that died is removed, and
# an unmount that still finds the card busy says so, as it always did). Almost
# always there's nothing to wait for. A report still to come finds the card
# gone when its time comes, and isn't written.
card_report_done() {
    [ -e $BOOTLOG_BUSY ] || return 0
    for card_i in $(seq 1 50); do
        sleep 0.1
        [ -e $BOOTLOG_BUSY ] || return 0
    done
    rm -f $BOOTLOG_BUSY
    return 1
}

# No card the player can run from: the restart loop (S90fathom) stops, and
# fathom-cardout's screen ("No/bad card") stays
# until a card is put in (fathom-sdcard's add starts it all again)
card_wait() {
    touch $CARD_OUT
    cardout_start
}

# fathom-cardout's screen while the card is there: Power held switches off,
# and on battery it switches off by itself after 10 minutes (S90fathom, between
# the tries of a player that can't start). cardout_stop: gone again, the screen
# given back for the player (it lets go as it exits; killed after a second).
cardout_start() {
    start-stop-daemon -S -q -b -m -p $CARDOUT_PID -x /usr/sbin/fathom-cardout
}
cardout_stop() {
    [ -f $CARDOUT_PID ] || return 0
    co_p=$(cat $CARDOUT_PID)
    rm -f $CARDOUT_PID
    kill "$co_p" 2>/dev/null || return 0
    for co_i in 1 2 3 4 5 6 7 8 9 10; do
        kill -0 "$co_p" 2>/dev/null || return 0
        sleep 0.1
    done
    kill -9 "$co_p" 2>/dev/null
}

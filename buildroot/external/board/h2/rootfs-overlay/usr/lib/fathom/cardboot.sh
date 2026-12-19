# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# What a bootloader that only reads the card leaves for Linux to write. For
# S01bootlog, once, right after it has mounted the card and before anything
# loads a module or firmware from it: sourced after card.sh (MNT),
#     . /usr/lib/fathom/cardboot.sh
#     cardboot mounted        (or "cardboot": no card)
#
# On an exFAT card h2boot makes, renames and grows no file. Two things it does on a FAT32 card are done here
# instead, and a third is kept for it:
#
# 1. The way back from an update whose system won't start. h2boot says on the
#    kernel's command line that it only read the card, and which kernel it
#    started: "fathom.boot=ro" (/uImage) or "fathom.boot=ro,prev"
#    (/uImage.prev), "fathom.boot=ro,prev,asked" when the recovery menu's
#    "Linux (previous system)" asked for it. Without that word (a FAT32 card: h2boot counted the
#    starts and renamed the files itself, bootpick.c) no marker is touched
#    here, nor looked at.
#    With it, the update's marker moves on here: fathom/boot-new to boot-try1
#    to boot-try2, the player deleting it once it's up (device/updates.c). A
#    start that finds boot-try2 alone is the third: h2boot loads /uImage.prev
#    for it, and the old system, running, puts its own files back in place
#    (cardboot_finish). fathom/boot-back says that has begun: h2boot goes on
#    loading /uImage.prev while it is there and there is one, so a power cut
#    at any step is finished by the next start.
#    A system that dies before it gets here isn't counted here: see 3.
#
# 2. Files h2boot has for the card (the Bluetooth and Wi-Fi firmware out of
#    the stock system in flash, fathom/stock-version). It hands them over in
#    memory, and the kernel unpacks them into the root, in RAM, as
#    /fathom-boot: card/fathom/... what the card's fathom/ should have,
#    "remove" what it shouldn't (a path a line), and "complete", written last.
#    They are copied to the card here and the folder removed, whatever
#    happened: it is RAM.
#
# 3. h2boot's own count of an update's starts that never got as far as here
#    (bootloader/fathom/bootcount.c): fathom/boot-count, 512 bytes: the
#    line "fathom-boot-count 1 tries N", then 483 spaces and a new line (the
#    first line short, for the shell here reads a byte at a time). The one thing
#    h2boot writes on an exFAT card is those 512 bytes, where they lie: one
#    more before it starts an update's kernel. So the file has to be there,
#    and exactly that: it is made here (h2boot makes no file), and put back
#    to 0 here, in place, at every start that finds another number. Two
#    starts in a row that didn't get here, and h2boot starts /uImage.prev
#    with ",prev" (1 does the rest). A card with no such file, or one that
#    isn't exactly that: not counted, the system is started for ever, and
#    the way out is the bootloader's menu (Vol+ held at power-on), "Linux
#    (previous system)".
#
# An ordinary start costs a read of /proc/cmdline and a look for the folder;
# on an exFAT card four more looks for the markers and a read of the count's
# first line. No program is started unless there is something to do.
#
# On exFAT a rename onto a name that exists writes the new entry before it
# deletes the old one, and a power cut between the two leaves both. So nothing here renames onto an existing
# name: what is in the way is removed first, and each step says what a cut
# after it leaves. The card is mounted dirsync (card.sh): a rename or a
# removal is on the card when it returns.

CB_HAND=/fathom-boot

cb_say() { echo "fathom: $1" 2>/dev/null > /dev/kmsg; }     # (in dmesg, so in the start-up report)

cardboot() {
    cb_ro=; cb_prev=; cb_asked=; cb_line=
    read -r cb_line 2>/dev/null < /proc/cmdline
    case " $cb_line " in
    *" fathom.boot="*)
        cb_tok=" $cb_line "; cb_tok=${cb_tok#*" fathom.boot="}; cb_tok=,${cb_tok%%" "*},
        case "$cb_tok" in
        *,ro,*)
            cb_ro=1
            case "$cb_tok" in *,prev,*) cb_prev=1 ;; esac
            case "$cb_tok" in *,asked,*) cb_asked=1 ;; esac ;;
        esac ;;
    esac
    if [ -n "${1:-}" ]; then
        [ -n "$cb_ro" ] && cardboot_way_back
        [ -n "$cb_ro" ] && cardboot_count
        [ -e $CB_HAND/complete ] && cardboot_take
    fi
    [ -e $CB_HAND ] && rm -rf $CB_HAND
    return 0
}

# The marker moved on, as h2boot does it on a FAT32 card (fathom_boot_pick),
# in its order: boot-new before boot-try1 before boot-try2, so one left from
# an earlier update doesn't count for this one. h2boot reads them the same
# way: boot-try2 sends it to /uImage.prev only when the other two aren't there.
# A cut before the rename: this start isn't counted (one more try). After: counted.
cardboot_way_back() {
    cb_f=$MNT/fathom
    if [ -n "$cb_prev" ] || [ -e $cb_f/boot-back ]; then
        cardboot_finish
    elif [ -e $cb_f/boot-new ]; then
        [ -e $cb_f/boot-try1 ] && rm -f $cb_f/boot-try1
        mv $cb_f/boot-new $cb_f/boot-try1
    elif [ -e $cb_f/boot-try1 ]; then
        [ -e $cb_f/boot-try2 ] && rm -f $cb_f/boot-try2
        mv $cb_f/boot-try1 $cb_f/boot-try2
    elif [ -e $cb_f/boot-try2 ]; then
        # The third start, and yet this is /uImage: h2boot found no
        # /uImage.prev it could load. Nothing to go back to: the marker goes
        # (as fathom_boot_pick's does), this system stays.
        rm -f $cb_f/boot-try2
    fi
}

# h2boot's count (3 at the top): 0 again, now that a start has got this far.
# After the way back, so that a cut between the two leaves the count for
# h2boot to go by. Read by the shell itself: with 0 there, as at every start
# with no update on trial, nothing is run and nothing written.
CB_COUNT='fathom-boot-count 1 tries '
cardboot_count() {
    cb_c=$MNT/fathom/boot-count
    [ -d $MNT/fathom ] || return 0
    [ -d $cb_c ] && return 0                # (somebody's folder of that name: left alone, no count)
    # Its first line only (28 bytes): the shell reads a byte at a time, and
    # all 512 took 25 ms of every start on the H2. The rest is looked at by
    # h2boot, which takes no file that isn't all right, and put right by an
    # update's install (app/net/update.c), before the count is needed.
    # (a line with no end to it isn't one: read says so)
    cb_l=
    { [ -f $cb_c ] && IFS= read -r cb_l 2>/dev/null < $cb_c; } || cb_l=
    case "$cb_l" in
    "${CB_COUNT}0")
        return 0 ;;
    "$CB_COUNT"[1-9])
        # Written over where it is (<>: opened without being emptied), so
        # that the file is never without its 512 bytes. A cut before the
        # sync: h2boot may find the old number, and gives the update's
        # kernel one start fewer; Linux's own count (1) has moved on by a
        # rename all the same.
        printf '%s\n%483s\n' "${CB_COUNT}0" '' 2>/dev/null 1<> $cb_c
        sync
        case "$cb_l" in
        "${CB_COUNT}1") ;;                  # (this start's own: h2boot added it on the way here)
        *) cb_say "the updated system was started before this without getting as far as the card" ;;
        esac
        return 0 ;;
    esac
    # None, or its first line isn't a count's: made. A cut during this: part
    # of it or none, which h2boot takes for no count, and the next start
    # makes it again.
    printf '%s\n%483s\n' "${CB_COUNT}0" '' 2>/dev/null > $cb_c
    sync
}

# The system from before the update back in place, by that system itself
# (",prev": it is the one running), or what an earlier start began (boot-back).
# Every step only if there is something for it to do, so that any start can
# pick up where a cut one stopped.
cardboot_finish() {
    # Begun: from here on h2boot loads /uImage.prev for as long as there is
    # one, whatever the other markers say. (Not waited on: a card that won't
    # take the file still gets the renames tried, by ",prev" alone. And echo,
    # not ":": a shell gives up altogether when ":" can't write its file.)
    # A cut after this and before anything else: the next start is this one again.
    # (Its first word "asked" when the menu asked for it: so a start that
    # finishes this after a cut still tells the player that, not "didn't start".)
    if [ ! -e $cb_f/boot-back ]; then
        if [ -n "$cb_asked" ]; then
            echo "asked for in the menu: going back to the system from before" 2>/dev/null > $cb_f/boot-back
        else
            echo "going back to the system from before the update" 2>/dev/null > $cb_f/boot-back
        fi
    fi

    # 1. The kernels. Only when it is /uImage.prev that is running: h2boot
    #    loaded it, so it is whole. One it couldn't load is never put in place.
    if [ -n "$cb_prev" ] && [ -e $MNT/uImage.prev ]; then
        if [ -e $MNT/uImage ]; then
            # (what an earlier fallback kept goes. A cut after this: nothing lost but that.)
            [ -e $MNT/uImage.failed ] && rm -f $MNT/uImage.failed
            # A cut after this: no /uImage. h2boot loads /uImage.prev
            # (boot-back, and there is no other), and this goes on below.
            mv $MNT/uImage $MNT/uImage.failed
        fi
        # Still a /uImage: a second entry of that name, which a power cut
        # while the update put its kernel in place can leave on exFAT. Removed
        # rather than renamed onto. (Or the rename just failed: on a card
        # that can't be written this fails as well, and nothing below is
        # done; on one that can, the kernel that didn't start isn't kept,
        # which is all that is lost.)
        [ -e $MNT/uImage ] && rm -f $MNT/uImage
        # A cut after this: the old kernel is /uImage, no /uImage.prev. h2boot
        # loads /uImage with plain "ro"; boot-back sends that start to 2.
        [ -e $MNT/uImage ] || mv $MNT/uImage.prev $MNT/uImage
    fi

    if [ ! -e $MNT/uImage.prev ]; then
        # 2. The kernel from before is /uImage (just now, or by a start that
        #    was cut): its modules, which nothing has loaded yet (S35bluetooth,
        #    S36wifi, S45usbrole and the player all come later).
        cb_m=$cb_f/wifi/modules
        if [ -d $cb_m.prev ]; then
            if [ -e $cb_m ]; then
                # (a cut inside this: what is left of modules.failed is removed again by the next start)
                [ -e $cb_m.failed ] && rm -rf $cb_m.failed
                # A cut after this: no modules, modules.prev there: renamed by the next start.
                mv $cb_m $cb_m.failed
            fi
            [ -e $cb_m ] || mv $cb_m.prev $cb_m
        fi
        if [ -d $cb_m.prev ]; then
            # (boot-back stays: the next start tries again. Until then the
            # modules are the other kernel's, and none of them loads.)
            cb_say "the previous system is back, but its modules couldn't be put in place: tried again at the next start"
            return 0
        fi
        # 3. Said (the player shows it once and deletes it), the update's
        #    markers gone, and last of all boot-back. A cut anywhere in this:
        #    the next start finds 1 and 2 done and does 3 again.
        cb_w=; read -r cb_w 2>/dev/null < $cb_f/boot-back
        case "$cb_asked,$cb_w" in
        1,*|*,asked*) echo "asked for in the menu: the previous system is back" 2>/dev/null > $cb_f/boot-fell-back ;;
        *) echo "the new system didn't start: the previous one is back" 2>/dev/null > $cb_f/boot-fell-back ;;
        esac
        rm -f $cb_f/boot-new $cb_f/boot-try1 $cb_f/boot-try2
        sync
        rm -f $cb_f/boot-back
        cb_say "the system from before the update is back in place"
    elif [ -z "$cb_prev" ]; then
        # There is a /uImage.prev, and h2boot, sent to it by boot-back,
        # started /uImage all the same: it couldn't load it. Nothing to go
        # back to; the files stay as they are, the markers go.
        rm -f $cb_f/boot-new $cb_f/boot-try1 $cb_f/boot-try2 $cb_f/boot-back
        cb_say "/uImage.prev couldn't be started: staying with /uImage"
    else
        # The previous system is running and couldn't be renamed into place
        # (a card that can't be written). boot-back stays, so h2boot starts
        # it again; its modules aren't in place either.
        cb_say "the previous system is running but couldn't be put in place: tried again at the next start"
    fi
}

# Files from h2boot onto the card: everything under card/fathom/ to the same
# path in the card's fathom/ (nothing outside it is taken), then the paths in
# "remove". Only with "complete" there (cardboot): it is the archive's last
# entry, so the kernel unpacked all of it.
cardboot_take() {
    [ -d $CB_HAND/card/fathom ] && cardboot_copy $CB_HAND/card/fathom $MNT/fathom
    [ -f $CB_HAND/remove ] || return 0
    while read -r cb_p || [ -n "$cb_p" ]; do
        case "$cb_p" in fathom/?*) ;; *) continue ;; esac
        case "/$cb_p/" in */../*|*/./*|*//*) continue ;; esac
        [ -f "$MNT/$cb_p" ] && [ ! -L "$MNT/$cb_p" ] && rm -f "$MNT/$cb_p"
    done < $CB_HAND/remove
    return 0
}

# Folder $1 of the hand-over into folder $2 of the card. The shell's own
# listing (names starting with a dot too: .not-copied), no find; folders are
# made only for a file that is copied.
cardboot_copy() {
    for cb_e in "$1"/* "$1"/.[!.]*; do
        [ -L "$cb_e" ] && continue
        if [ -d "$cb_e" ]; then
            cardboot_copy "$cb_e" "$2/${cb_e##*/}"      # (last in its turn: it uses cb_e too)
            continue
        fi
        [ -f "$cb_e" ] || continue
        cb_to=$2/${cb_e##*/}
        [ -d "$cb_to" ] && continue
        # The card's is the same already: left alone, nothing written
        [ -f "$cb_to" ] && cmp -s "$cb_e" "$cb_to" && continue
        [ -d "$2" ] || mkdir -p "$2" || continue
        # Written beside it first. A cut during this, or after it: part or all
        # of a .new, the card's own file as it was; h2boot hands the same over
        # again (the file is still missing, or still differs).
        cp "$cb_e" "$cb_to.new" || { rm -f "$cb_to.new"; continue; }
        # On the card before it gets the name: dirsync writes the rename at
        # once but not the file's bytes, and a cut then would leave the right
        # name on the wrong bytes, which h2boot would take for the file and
        # never hand over again.
        sync
        # Not renamed onto (two entries of one name, see the top). A cut after
        # this: no file, a whole .new; handed over again, as above.
        [ -e "$cb_to" ] && rm -f "$cb_to"
        mv "$cb_to.new" "$cb_to"
    done
}

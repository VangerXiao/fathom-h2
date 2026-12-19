#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# Off-device test of cardboot (usr/lib/fathom/cardboot.sh): what Linux writes
# to the card for a bootloader that only read it (an exFAT card).
#   - the way back from an update that won't start: the marker counted on,
#     the third start on the kernel from before, which puts its files back;
#     every row of the handover's table of cases; the power
#     cut before each single step of that, and the next start finishing it
#   - h2boot's own count of the starts that never got as far as the card
#     (fathom/boot-count): made, put back to 0 in place, and the third start
#     of a system that dies before Linux has the card
#   - a FAT32 card (no "fathom.boot=ro" on the command line): nothing touched
#   - the files h2boot hands over (/fathom-boot): copied, replaced, removed,
#     and the folder gone whatever happened
#   - that S01bootlog calls it, with a card and without
# Against a root made here. h2boot is a few lines of shell (h2boot, below: the
# rule bootloader/fathom/bootpick.c has as fathom_boot_ro_order, and
# bootcount.c's count, taken only when the file is byte for byte Linux's); a
# kernel "loads" when its file has the word kernel in it. The programs that write
# (mv, rm, cp, sync, mkdir) are stand-ins that note each call and then run
# the real one: st/cut holds the number of the call the power goes before
# (the script is killed there), st/broken a pattern of calls that fail (a
# card that can't be written). The script sees no other program at all. (The
# real ones are run with the PATH this test was started with: where rm is
# itself a stand-in that looks for the next rm on the PATH, it finds it.)
#   sh tests/test_cardboot.sh           (under dash too, when there is one)
set -u
. "$(dirname "$0")/lib.sh"
C=$R/mnt/sd
F=$C/fathom
H=$R/fathom-boot
mkdir -p $T/bin $T/boot $T/st $R/usr/lib/fathom
# The scripts with their paths inside the root; cardboot.sh's one folder at
# the top of the root, /fathom-boot, as well: without that it would be this
# machine's, and the script removes it.
HAND="s#^CB_HAND=/fathom-boot\$#CB_HAND=$H#"
rooted $SRC/usr/lib/fathom/card.sh $R/usr/lib/fathom/card.sh -e "$FILE_FOR_DEVICE"
rooted $SRC/usr/lib/fathom/cardboot.sh $R/usr/lib/fathom/cardboot.sh -e "$HAND"
if ! grep -q "^CB_HAND=$H\$" $R/usr/lib/fathom/cardboot.sh ||
   [ "$(grep -v '^ *#' $R/usr/lib/fathom/cardboot.sh | grep -c '/fathom-boot')" != 1 ]; then
    echo "FAIL cardboot.sh names /fathom-boot somewhere this test doesn't move into its root: not run"
    rm -rf $T
    exit 1
fi

CAT=$(command -v cat); SED=$(command -v sed); DD=$(command -v dd); CP=$(command -v cp)
for p in mv rm cp sync mkdir; do
    cat > $T/bin/$p <<X
#!/bin/sh
n=\$((\$($CAT $T/st/n 2>/dev/null || echo 0) + 1)); echo \$n > $T/st/n
call=\$(echo "$p \$*" | $SED -e "s#$R##g" -e 's/ \$//')
# (a copy that stops part-way, the power going or the card full: some of it written)
half() { [ $p = cp ] && [ -f $T/st/half ] && $DD if="\$1" of="\$2" bs=1 count=3 2>/dev/null; }
if [ "\$n" = "\$($CAT $T/st/cut 2>/dev/null)" ]; then
    echo "\$call" > $T/st/cut-at
    half "\$@"
    kill -9 \$($CAT $T/st/pid)
    exit 1
fi
echo "\$call" >> $T/st/ops
if [ -f $T/st/broken ]; then case "\$call" in \$($CAT $T/st/broken)) half "\$@"; exit 1 ;; esac; fi
# (a second entry of the name /uImage, as a cut save can leave on exFAT: the first renamed, one still there)
if [ -f $T/st/twin ] && [ "\$call" = "mv /mnt/sd/uImage /mnt/sd/uImage.failed" ]; then $CP "\$1" "\$2"; exit 0; fi
PATH="$PATH" exec $(command -v $p) "\$@"
X
done
printf '#!/bin/sh\necho "cmp $*" >> %s/st/reads\nexec %s "$@"\n' $T "$(command -v cmp)" > $T/bin/cmp
chmod +x $T/bin/*
cat > $T/go <<X
exec 2>> $T/st/err
echo \$\$ > $T/st/pid
. $R/usr/lib/fathom/card.sh
. $R/usr/lib/fathom/cardboot.sh
cardboot "\$@"
echo \$? > $T/st/rc
X

# ---- the card, h2boot, a start, the player
is() { [ -f "$1" ] && [ "$(cat "$1")" = "$2" ]; }
what() { if [ -d "$1" ]; then cat "$1"/*.ko 2>/dev/null || echo "(empty)"; elif [ -f "$1" ]; then cat "$1"; else echo -; fi; }
marks() { for m in boot-new boot-try1 boot-try2 boot-back; do [ -e $F/$m ] && printf '%s ' $m; done; }
state() {
    echo "uImage: $(what $C/uImage), .prev: $(what $C/uImage.prev), .failed: $(what $C/uImage.failed);" \
        "modules: $(what $F/wifi/modules), .prev: $(what $F/wifi/modules.prev), .failed: $(what $F/wifi/modules.failed);" \
        "markers: $(marks)"
}
snap() { ( cd $R && find mnt fathom-boot 2>/dev/null | sort; find mnt -type f 2>/dev/null | sort | xargs cat ) | cksum; }
kmsg() { grep -q "$1" $R/dev/kmsg; }

# fathom/boot-count as it has to be for h2boot to take it: 512 bytes
count_is() { printf '%s\n%483s\n' "fathom-boot-count 1 tries $1" ''; }
# what it says: 0 to 9, or nothing when it isn't byte for byte that
counted() {
    [ -f $F/boot-count ] || return 0
    for d in 0 1 2 3 4 5 6 7 8 9; do
        [ "$(cat $F/boot-count; echo x)" = "$(count_is $d; echo x)" ] && echo $d && return 0
    done
}
is0() { [ "$(counted)" = 0 ]; }

# (a card that has been started before: the count is there, at 0)
fresh() {
    rm -rf $R/mnt $R/proc $R/dev $H $T/st
    mkdir -p $T/st $F $R/proc $R/dev
    count_is 0 > $F/boot-count
    : > $R/dev/kmsg
    echo "loglevel=7 console=ttyGS0,115200" > $R/proc/cmdline
    menu=; told=0; running=
}
# A card just updated: the new kernel and its modules in place, the ones from before beside them
updated() {
    fresh
    mkdir -p $F/wifi/modules $F/wifi/modules.prev
    echo "new kernel" > $C/uImage; echo "old kernel" > $C/uImage.prev
    echo "new module" > $F/wifi/modules/brcmfmac.ko; echo "old module" > $F/wifi/modules.prev/brcmfmac.ko
    echo "a new kernel" > $F/boot-new
}
# ...and what an earlier fallback kept, still there (so that every step of going back has something to do)
leftovers() {
    echo "an older kernel" > $C/uImage.failed
    mkdir -p $F/wifi/modules.failed; echo "an older module" > $F/wifi/modules.failed/brcmfmac.ko
}

# h2boot on a card it only reads: which kernel it loads, and what it tells Linux
loads() { [ -f "$1" ] && grep -q kernel "$1"; }
h2boot() {
    want=
    [ -n "$menu" ] && want=1
    [ -e $F/boot-back ] && want=1
    [ -e $F/boot-try2 ] && [ ! -e $F/boot-new ] && [ ! -e $F/boot-try1 ] && want=1
    # its own count, for a start of the update's own kernel: at 2 the one before
    tries=
    if [ -z "$want" ] && { [ -e $F/boot-new ] || [ -e $F/boot-try1 ] || [ -e $F/boot-try2 ]; }; then
        tries=$(counted)
        [ -n "$tries" ] && [ $tries -ge 2 ] && want=1
    fi
    if [ -n "$want" ]; then order="uImage.prev uImage"; else order="uImage uImage.prev"; fi
    running=none; tok=
    for i in $order; do
        loads $C/$i || continue
        read -r running < $C/$i; running=${running% kernel}
        tok=fathom.boot=ro; [ $i = uImage.prev ] && tok=$tok,prev
        # (the menu's "Linux (previous system)" says so: bootpick.c)
        [ $i = uImage.prev ] && [ -n "$menu" ] && tok=$tok,asked
        # (one more, written over the file's bytes where they are)
        [ -n "$tries" ] && [ $tries -lt 2 ] && [ $i = uImage ] && count_is $((tries + 1)) 1<> $F/boot-count
        break
    done
    echo "$tok loglevel=7 console=ttyGS0,115200" > $R/proc/cmdline
    menu=
}
# cardboot as S01bootlog runs it ("mounted", or nothing: no card), seeing only the stand-ins
go() {
    rm -f $T/st/n $T/st/ops $T/st/reads $T/st/rc $T/st/cut-at
    # (in a shell of its own, which is the one to say "Killed" when the power
    # is cut: said to nobody. What the script itself says goes to st/err.)
    ( PATH=$T/bin $shreal $T/go "$@"; : ) 2> /dev/null
    cat $T/st/err >> $T/errs 2>/dev/null
}
start() { h2boot; [ $running = none ] || go mounted; }
# The player up: the update's markers go, and what h2boot or cardboot left to be said is said
player() {
    rm -f $F/boot-new $F/boot-try1 $F/boot-try2
    if [ -e $F/boot-fell-back ]; then told=$((told + 1)); rm -f $F/boot-fell-back; fi
}
quiet() { [ ! -s $T/st/ops ] && [ ! -s $T/st/reads ] && [ ! -s $T/st/err ] && [ "$(cat $T/st/rc)" = 0 ]; }
old_back() {
    is $C/uImage "old kernel" && [ ! -e $C/uImage.prev ] && is $F/wifi/modules/brcmfmac.ko "old module" &&
        [ ! -e $F/wifi/modules.prev ] && [ -z "$(marks)" ]
}
mods_fit() { is $F/wifi/modules/brcmfmac.ko "$running module"; }

# What h2boot hands over at a first start: the firmware, the stock system's
# version, and a mark of an earlier failed copy to take away
handed() {
    mkdir -p $H/card/fathom/firmware/brcm
    echo "hcd bytes" > $H/card/fathom/firmware/brcm/BCM43430A1.hcd
    echo "wifi bytes" > $H/card/fathom/firmware/brcm/brcmfmac43430-sdio.bin
    echo "nvram" > $H/card/fathom/firmware/brcm/brcmfmac43430-sdio.txt
    printf 'name=Linux-3.10.14\ntime=2\n' > $H/card/fathom/stock-version
    echo "fathom/firmware/brcm/.not-copied" > $H/remove
    echo 1 > $H/complete
}
FW=$F/firmware/brcm

# The power cut before each step in turn of a start that goes back: $1 sets
# the card up (and $2, if given, is the menu's wish for that start). What is
# left is printed; the next start has to be the old system and finish the job.
cuts() {
    n=1
    while :; do
        $1; menu=${2:-}
        echo $n > $T/st/cut
        start
        [ -e $T/st/cut-at ] || break
        at=$(cat $T/st/cut-at); left=$(state)
        rm -f $T/st/cut
        h2boot; first=$running; go mounted
        check "  cut before step $n ($at): the next start is the old system and finishes it" \
            '[ $first = old ] && old_back && mods_fit && [ -e $F/boot-fell-back ] && [ "$(cat $T/st/rc)" = 0 ]'
        echo "       left by the cut: $left"
        player; start
        check "  ...and the start after that: the old system, said once, nothing more to do" '[ $running = old ] && [ $told = 1 ] && quiet && old_back'
        n=$((n + 1))
    done
    steps=$((n - 1))
}

for SH in sh dash ${CARDBOOT_SH:-}; do
command -v $SH > /dev/null 2>&1 || continue
echo "-- $SH"
shreal=$(command -v $SH)
: > $T/errs

echo "an update on a card h2boot only reads"
# 1. the new system starts and the player gets up
updated; start
check "1. the first start: the new kernel, counted (boot-new to boot-try1)" '[ $running = new ] && [ "$(marks)" = "boot-try1 " ] && is $C/uImage "new kernel"'
check "   ...by one rename, and h2boot's own count put back to 0 and on the card, nothing else" '[ "$(lines $T/st/ops)" = "mv /mnt/sd/fathom/boot-new /mnt/sd/fathom/boot-try1 sync" ] && is0 && [ ! -s $T/st/err ]'
player; start
check "   the player up: the marker gone, the next start touches nothing and runs no program" '[ $running = new ] && quiet && [ -z "$(marks)" ] && is $C/uImage.prev "old kernel"'
check "   ...and nothing is said" '[ $told = 0 ] && [ ! -s $R/dev/kmsg ]'

# 2. (and 14) it gets as far as here but not to the player, twice: the third start is the old system
updated; leftovers; start; start
check "2. the second start without the player: boot-try2, still the new kernel" '[ $running = new ] && [ "$(marks)" = "boot-try2 " ]'
start
check "   the third start: h2boot loads /uImage.prev, and the old system puts itself back" '[ $running = old ] && old_back && mods_fit'
check "   ...the ones that didn't start kept as .failed (an earlier fallback's gone)" 'is $C/uImage.failed "new kernel" && is $F/wifi/modules.failed/brcmfmac.ko "new module"'
check "   ...in nine steps, and said in the kernel's log" '[ $(count $T/st/ops) -eq 9 ] && kmsg "from before the update is back" && [ ! -s $T/st/err ]'
player
check "   ...and the player says so, once" '[ $told = 1 ]'
start
check "   the starts after: the old kernel, nothing moved, no program run" '[ $running = old ] && quiet && old_back && [ $told = 1 ]'
# (the power going during the first start doesn't undo a good update: a second try)
updated; start; start; player; start
check "   a first start cut short, the second reaching the player: the update stays" '[ $running = new ] && is $C/uImage "new kernel" && [ -z "$(marks)" ] && quiet'
# an update from before modules were kept, or with no Wi-Fi on the card: the kernel alone goes back
updated; rm -rf $F/wifi/modules.prev; start; start; start
check "   no modules kept: the kernel alone goes back" '[ $running = old ] && is $C/uImage "old kernel" && is $F/wifi/modules/brcmfmac.ko "new module" && [ -z "$(marks)" ] && [ -e $F/boot-fell-back ]'

# 3. the new system dies before it gets here: h2boot's own count
updated; h2boot; first=$running; h2boot
check "3. a system that never gets this far: two starts of it, counted by h2boot" '[ $first = new ] && [ $running = new ] && [ "$(counted)" = 2 ] && [ "$(marks)" = "boot-new " ]'
start
check "   the third start: the system from before, which puts itself back" '[ $running = old ] && [ "$tok" = fathom.boot=ro,prev ] && old_back && mods_fit && is $C/uImage.failed "new kernel"'
check "   ...the count back at 0, and said in the kernel's log" 'is0 && kmsg "without getting as far as the card" && [ ! -s $T/st/err ]'
player; start
check "   ...and it stays: said once, nothing more to do" '[ $running = old ] && quiet && [ $told = 1 ] && is0'
# (a card with no count: as it was before there was one, until the menu is used)
updated; rm $F/boot-count; h2boot; h2boot; h2boot
check "   with no boot-count on the card: not counted, started every time (not caught)" '[ $running = new ] && [ "$(marks)" = "boot-new " ] && [ ! -e $F/boot-count ]'
menu=1; start
check "   the menu's \"Linux (previous system)\": the old system, put back for good" '[ $running = old ] && old_back && mods_fit && is $C/uImage.failed "new kernel"'
player; start
check "   ...and it stays" '[ $running = old ] && quiet && [ $told = 1 ]'

# 4. /uImage damaged or missing: the one before at once
updated; echo "damaged" > $C/uImage; start
check "4. /uImage won't load: /uImage.prev started and put in place at once" '[ $running = old ] && old_back && mods_fit && is $C/uImage.failed "damaged"'
updated; rm $C/uImage; start
check "   no /uImage at all: the same" '[ $running = old ] && old_back && [ ! -e $C/uImage.failed ]'

# 5. the third start with nothing to go back to
updated; rm $C/uImage.prev; start; start; start
check "5. boot-try2 and no /uImage.prev: the marker goes, the new kernel stays" '[ $running = new ] && is $C/uImage "new kernel" && [ -z "$(marks)" ] && [ ! -e $F/boot-fell-back ]'
check "   ...its modules too (those kept aren't swapped in under it)" 'is $F/wifi/modules/brcmfmac.ko "new module" && is $F/wifi/modules.prev/brcmfmac.ko "old module"'

# 6. /uImage.prev asked for but damaged: never renamed into place
updated; echo "damaged" > $C/uImage.prev; start; start; start
check "6. the third start, /uImage.prev damaged: h2boot starts /uImage, the marker goes" '[ $running = new ] && [ -z "$(marks)" ]'
check "   ...and the damaged file isn't put in place" 'is $C/uImage "new kernel" && is $C/uImage.prev "damaged" && is $F/wifi/modules/brcmfmac.ko "new module" && [ ! -e $F/boot-fell-back ]'
updated; echo "damaged" > $C/uImage.prev; echo x > $F/boot-back; start
check "   with boot-back there (begun by an earlier start): given up, the markers gone, the files as they are" \
    '[ $running = new ] && [ -z "$(marks)" ] && is $C/uImage "new kernel" && is $C/uImage.prev "damaged" && is $F/wifi/modules/brcmfmac.ko "new module" && kmsg "couldn.t be started"'
updated; echo "damaged" > $C/uImage.prev; menu=1; start
check "   asked for by the menu: /uImage, counted like any start, nothing swapped" '[ $running = new ] && [ "$(marks)" = "boot-try1 " ] && is $C/uImage.prev "damaged"'

# 7 to 11. the power cut before each step of going back
echo "the power cut at every step of going back (the third start; an earlier fallback's leftovers on the card)"
third() { updated; leftovers; start; start; }
cuts third
check "nine steps, each cut before it" '[ $steps -eq 9 ]'
# (the one the stand-ins can't cut at: after the modules, before the note for the player is written)
third; echo 7 > $T/st/cut; start; rm -f $T/st/cut $F/boot-fell-back; start
check "  cut after the modules are back, before the player's note: written by the next start" '[ $running = old ] && old_back && [ -e $F/boot-fell-back ]'
echo "the note for the player says why"
third; start
check "  an update that didn't start: not \"asked\"" '[ $running = old ] && old_back && [ -e $F/boot-fell-back ] && ! grep -q "^asked" $F/boot-fell-back'
updated; menu=1; start
check "  the menu's previous system: \"asked\"" '[ $running = old ] && [ "$tok" = fathom.boot=ro,prev,asked ] && old_back && grep -q "^asked" $F/boot-fell-back'
updated; leftovers; menu=1; echo 7 > $T/st/cut; start; rm -f $T/st/cut $F/boot-fell-back; start
check "  ...cut before the note: the next start (plain \"ro\", the old kernel now /uImage) still says \"asked\"" '[ $running = old ] && [ "$tok" = fathom.boot=ro ] && old_back && grep -q "^asked" $F/boot-fell-back'
fresh; echo "old kernel" > $C/uImage.prev; echo "new kernel" > $C/uImage; menu=1; start
check "  asked with no update on trial: the same" '[ $running = old ] && is $C/uImage "old kernel" && grep -q "^asked" $F/boot-fell-back'
echo "the same, asked for by the menu (a system that never got as far as counting)"
asked() { updated; }
cuts asked 1
check "seven steps (nothing left from an earlier fallback), each cut before it" '[ $steps -eq 7 ]'
echo "the same, with no modules kept"
bare() { updated; rm -rf $F/wifi/modules.prev; start; start; }
cuts_bare() {
    n=1
    while :; do
        bare; echo $n > $T/st/cut; start
        [ -e $T/st/cut-at ] || break
        at=$(cat $T/st/cut-at)
        rm -f $T/st/cut; start
        check "  cut before step $n ($at): finished by the next start" \
            '[ $running = old ] && is $C/uImage "old kernel" && [ ! -e $C/uImage.prev ] && [ -z "$(marks)" ] && [ -e $F/boot-fell-back ]'
        n=$((n + 1))
    done
}
cuts_bare
check "five steps, each cut before it" '[ $n -eq 6 ]'

# 12. a card that can't be written
echo "a card that can't be written"
updated; echo "*" > $T/st/broken; start
check "12. the count: the marker stays (this start isn't counted)" '[ $running = new ] && [ "$(marks)" = "boot-new " ] && [ "$(cat $T/st/rc)" = 0 ]'
third; echo "*" > $T/st/broken; before=$(snap); start
check "    going back: the old system runs, nothing is renamed, boot-back keeps h2boot on it" \
    '[ $running = old ] && is $C/uImage "new kernel" && is $C/uImage.prev "old kernel" && [ "$(marks)" = "boot-try2 boot-back " ] && kmsg "couldn.t be put in place"'
check "    ...its modules the other kernel's meanwhile (none loads), and nothing said to the player yet" '! mods_fit && [ ! -e $F/boot-fell-back ]'
start
check "    the next start the same" '[ $running = old ] && is $C/uImage.prev "old kernel" && [ "$(marks)" = "boot-try2 boot-back " ]'
rm $T/st/broken; start
check "    the card writable again: finished" '[ $running = old ] && old_back && mods_fit && [ -e $F/boot-fell-back ]'
third; echo "*modules*" > $T/st/broken; start
check "    only the modules can't be moved: the kernel back, boot-back kept for them, nothing said yet" \
    '[ $running = old ] && is $C/uImage "old kernel" && [ ! -e $C/uImage.prev ] && ! mods_fit && [ "$(marks)" = "boot-try2 boot-back " ] && [ ! -e $F/boot-fell-back ] && kmsg "modules couldn.t"'
rm $T/st/broken; start
check "    ...and finished by the next start (h2boot loads /uImage, the old one: plain \"ro\")" '[ $running = old ] && [ "$tok" = fathom.boot=ro ] && old_back && mods_fit && [ -e $F/boot-fell-back ]'

# 13. no card mounted at the start
third; h2boot; before=$(snap); go
check "13. no card mounted: nothing done this start" '[ "$(snap)" = "$before" ] && quiet'

# 15. the menu with no update pending
updated; player; menu=1; start
check "15. the menu, no update waiting: the system from before, for good (the newer kept as .failed)" '[ $running = old ] && old_back && is $C/uImage.failed "new kernel" && mods_fit'
updated; player; rm $C/uImage.prev; menu=1; before=$(snap); start
check "    ...with no /uImage.prev: /uImage as ever, nothing touched" '[ $running = new ] && [ "$(snap)" = "$before" ] && quiet'

# 16. why update_install removes boot-back: one left on the card undoes the next update at its first start
updated; echo x > $F/boot-back; start
check "16. a boot-back left when an update is installed would undo it at once (update_install deletes it)" '[ $running = old ] && old_back'

# 18. the count doesn't depend on the hand-over
updated; mkdir -p $H/card/fathom; echo x > $H/card/fathom/stock-version; start
check "18. a hand-over that isn't complete: the count goes on, nothing is copied, the folder goes" '[ "$(marks)" = "boot-try1 " ] && [ ! -e $F/stock-version ] && [ ! -e $H ]'

# the markers read in h2boot's order; names doubled by a cut rename
updated; echo "from an earlier update" > $F/boot-try2; start
check "boot-new beside an old boot-try2: the new kernel gets its first start (the old marker doesn't count)" '[ $running = new ] && [ "$(marks)" = "boot-try1 boot-try2 " ]'
start
check "...its second" '[ $running = new ] && [ "$(marks)" = "boot-try2 " ]'
start
check "...and the third is the old system" '[ $running = old ] && old_back'
updated; rm $F/boot-new; echo x > $F/boot-try1; echo x > $F/boot-try2; start
check "boot-try1 and boot-try2 both there (a rename cut half-way): counted as the second start" '[ $running = new ] && [ "$(marks)" = "boot-try2 " ]'
# two entries named uImage (exFAT, a save cut by the power): the second removed, not renamed onto
third; : > $T/st/twin; start
check "a second /uImage left after the first is renamed: removed, then the old kernel renamed into place" \
    '[ $running = old ] && old_back && is $C/uImage.failed "new kernel" && grep -qx "rm -f /mnt/sd/uImage" $T/st/ops'
check "nothing is ever renamed onto a name that exists" '! grep -q "^mv .* /mnt/sd/uImage$" $T/st/ops || [ "$(grep -n "^rm -f /mnt/sd/uImage$" $T/st/ops | cut -d: -f1)" -lt "$(grep -n "^mv .* /mnt/sd/uImage$" $T/st/ops | cut -d: -f1)" ]'

echo "h2boot's own count of an update's starts (fathom/boot-count)"
fresh; rm $F/boot-count; echo "old kernel" > $C/uImage; start
check "no boot-count on the card: made, 512 bytes that say 0, and on the card (sync)" 'is0 && [ $(wc -c < $F/boot-count) -eq 512 ] && [ "$(lines $T/st/ops)" = sync ] && [ ! -s $T/st/err ]'
start
check "...and the start after touches nothing and runs no program" 'quiet && is0'
updated; same=$(ls -i $F/boot-count); h2boot
check "an update's first start: h2boot has written 1" '[ "$(counted)" = 1 ]'
go mounted
check "...and Linux, with the card, puts 0 back: the same file written over, not a new one" 'is0 && [ "$(ls -i $F/boot-count)" = "$same" ] && [ $(wc -c < $F/boot-count) -eq 512 ]'
check "...without a word (the 1 was this start's own)" '! kmsg "as far as the card"'
updated; h2boot; start
check "one start that dies early, then one that gets here: counted by Linux from there (boot-try1), h2boot's count at 0 again, and said" \
    '[ $running = new ] && [ "$(marks)" = "boot-try1 " ] && is0 && kmsg "without getting as far as the card"'
h2boot; h2boot; start
check "...two more early deaths after that: the system from before" '[ $running = old ] && old_back && is0'
updated; start; h2boot; start
check "a start that gets here, one that doesn't, one that does: the third by Linux's count is still the new one's second" '[ $running = new ] && [ "$(marks)" = "boot-try2 " ] && is0'
start
check "...and the next is the old system" '[ $running = old ] && old_back'
updated; rm $C/uImage.prev; h2boot; h2boot; h2boot; h2boot
check "nothing to go back to: the new one every time, the count left at 2" '[ $running = new ] && [ "$tok" = fathom.boot=ro ] && [ "$(counted)" = 2 ]'
go mounted
check "...and when it does get here: counted by Linux, h2boot's count at 0" '[ "$(marks)" = "boot-try1 " ] && is0'
updated; echo "damaged" > $C/uImage.prev; h2boot; h2boot; h2boot
check "/uImage.prev damaged: the same" '[ $running = new ] && [ "$(counted)" = 2 ]'
# no update on trial: h2boot doesn't count, whatever the file says; Linux puts 0 back
fresh; echo "old kernel" > $C/uImage; count_is 7 > $F/boot-count; h2boot
check "no update on trial: h2boot leaves the count alone" '[ $running = old ] && [ "$(counted)" = 7 ]'
go mounted
check "...and Linux puts 0 back" 'is0 && [ "$(lines $T/st/ops)" = sync ]'
# a count h2boot wouldn't take is made again
heal() {
    fresh; echo "old kernel" > $C/uImage; eval "$2"; start
    check "  $1: made again" 'is0 && [ $(wc -c < $F/boot-count) -eq 512 ] && [ "$(lines $T/st/ops)" = sync ] && [ ! -s $T/st/err ] && [ "$(cat $T/st/rc)" = 0 ]'
    start
    check "  ...and left alone from then on" 'quiet && is0'
}
echo "a boot-count whose first line isn't a count's"
heal "an empty file" ': > $F/boot-count'
heal "a first line with no end" 'printf "fathom-boot-count 1 tries 0" > $F/boot-count'
heal "a first line too long" 'printf "%-511s\n" "fathom-boot-count 1 tries 0" > $F/boot-count'
heal "another text" 'echo "fathom-boot-count 2 tries 0" > $F/boot-count'
heal "a letter for the number" 'echo "fathom-boot-count 1 tries x" > $F/boot-count'
heal "two digits" 'echo "fathom-boot-count 1 tries 10" > $F/boot-count'
heal "a tab for a space" 'printf "fathom-boot-count 1\ttries 0\n%483s\n" "" > $F/boot-count'
heal "a space before the text" 'echo " fathom-boot-count 1 tries 0" > $F/boot-count'
# Only the first line is read here (a shell reads a byte at a time: 25 ms of
# every start for all 512). One that is wrong after it is no count to h2boot,
# and is made right by an update's install (tests/test_update.c), or here as
# soon as its number isn't 0.
rest() {
    fresh; echo "old kernel" > $C/uImage; eval "$2"; before=$(snap); start
    check "  $1, the number 0: not seen here, nothing run" '[ "$(snap)" = "$before" ] && quiet && [ -z "$(counted)" ]'
    updated; eval "$2"; h2boot
    check "  ...h2boot doesn't count on it" '[ $running = new ] && [ -z "$(counted)" ] && [ "$tries" = "" ]'
}
echo "a boot-count that is wrong after its first line"
rest "the first line and no more (28 bytes)" 'echo "fathom-boot-count 1 tries 0" > $F/boot-count'
rest "something among the spaces" 'printf "fathom-boot-count 1 tries 0\n%482s.\n" "" > $F/boot-count'
rest "a byte after its end (513)" 'count_is 0 > $F/boot-count; printf x >> $F/boot-count'
fresh; echo "old kernel" > $C/uImage; echo "fathom-boot-count 1 tries 3" > $F/boot-count; start
check "  the first line and no more, the number not 0: all 512 bytes written" 'is0 && [ $(wc -c < $F/boot-count) -eq 512 ] && [ "$(lines $T/st/ops)" = sync ]'
fresh; echo "old kernel" > $C/uImage; printf "fathom-boot-count 1 tries 3\n%482s.\n" "" > $F/boot-count; start
check "  something among the spaces, the number not 0: the same" 'is0 && [ $(wc -c < $F/boot-count) -eq 512 ]'
fresh; echo "old kernel" > $C/uImage; rm $F/boot-count; mkdir $F/boot-count; before=$(snap); start
check "  a folder of that name: left alone, nothing run, no complaint" '[ -d $F/boot-count ] && [ "$(snap)" = "$before" ] && quiet'
# a file that can't be written (not for root, who can write it anyway)
updated; h2boot; chmod a-w $F/boot-count
if [ ! -w $F/boot-count ]; then
    go mounted
    check "  one that can't be written: the start goes on (counted by Linux), no complaint" '[ "$(counted)" = 1 ] && [ "$(marks)" = "boot-try1 " ] && [ ! -s $T/st/err ] && [ "$(cat $T/st/rc)" = 0 ]'
fi
chmod u+w $F/boot-count
# not a Fathom card's business without the word
updated; rm $F/boot-count; echo "loglevel=7" > $R/proc/cmdline; go mounted
check "a FAT32 card: no boot-count made" '[ ! -e $F/boot-count ] && quiet'
updated; count_is 5 > $F/boot-count; echo "loglevel=7" > $R/proc/cmdline; before=$(snap); go mounted
check "...and one that is there isn't touched" '[ "$(snap)" = "$before" ] && quiet'

echo "a FAT32 card (h2boot did its own writing: no fathom.boot=ro)"
# every marker there is, the previous kernel beside the new: not looked at
all_marks() { updated; echo x > $F/boot-try1; echo x > $F/boot-try2; echo x > $F/boot-back; echo "$1" > $R/proc/cmdline; before=$(snap); go mounted; }
all_marks "loglevel=7 panic=10 console=ttyGS0,115200 firmware_class.path=/mnt/sd/fathom/firmware"
check "no word from h2boot: no marker touched, no file moved, no program run" '[ "$(snap)" = "$before" ] && quiet'
for line in "fathom.boot=prev loglevel=7" "fathom.boot=rox" "fathom.boot=" "xfathom.boot=ro" "fathom.bootx=ro" "fathom.boot=prev,rox x" "fathom.boot = ro" "ro prev"; do
    all_marks "$line"
    check "  \"$line\": not it either" '[ "$(snap)" = "$before" ] && quiet'
done
all_marks ""; rm -f $R/proc/cmdline; go mounted
check "  no /proc/cmdline to read: nothing done, no complaint" '[ "$(snap)" = "$before" ] && [ ! -s $T/st/ops ] && [ "$(cat $T/st/rc)" = 0 ]'
echo "the word, wherever it is on the line"
for line in "fathom.boot=ro" "fathom.boot=ro loglevel=7" "loglevel=7 fathom.boot=ro" "a=1  fathom.boot=ro  b=2"; do
    updated; echo "$line" > $R/proc/cmdline; go mounted
    check "  \"$line\": counted" '[ "$(marks)" = "boot-try1 " ]'
done
for line in "fathom.boot=ro,prev" "rd_start=0x81c00000 fathom.boot=ro,prev rd_size=0x1000 loglevel=7" "fathom.boot=prev,ro"; do
    updated; echo "$line" > $R/proc/cmdline; go mounted
    check "  \"$line\": the system from before put in place" 'old_back'
done
fresh; echo "old kernel" > $C/uImage; echo "fathom.boot=ro loglevel=7" > $R/proc/cmdline; before=$(snap); go mounted
check "an ordinary start on an exFAT card (the word, no markers): nothing touched, no program run" '[ "$(snap)" = "$before" ] && quiet'

echo "files handed over by h2boot (/fathom-boot)"
# a first start: the firmware missing, a mark of a failed copy, a stock-version from another firmware
fresh; handed
mkdir -p $FW; echo "tried" > $FW/.not-copied; echo "hcd bytes" > $FW/BCM43430A1.hcd
printf 'name=Linux-3.10.14\ntime=1\n' > $F/stock-version
same=$(ls -i $FW/BCM43430A1.hcd)
go mounted
check "the missing files copied" 'is $FW/brcmfmac43430-sdio.bin "wifi bytes" && is $FW/brcmfmac43430-sdio.txt "nvram"'
check "one the card has already, the same: left alone (looked at, not written)" \
    '[ "$(ls -i $FW/BCM43430A1.hcd)" = "$same" ] && ! grep -q "BCM43430A1" $T/st/ops && grep -q "BCM43430A1" $T/st/reads'
check "one that differs: replaced" '[ "$(cat $F/stock-version)" = "$(printf "name=Linux-3.10.14\ntime=2\n")" ]'
check "...written beside it, on the card before it gets the name, the old one out of the way first" \
    '[ "$(grep stock-version $T/st/ops | tr "\n" ";")" = "cp /fathom-boot/card/fathom/stock-version /mnt/sd/fathom/stock-version.new;rm -f /mnt/sd/fathom/stock-version;mv /mnt/sd/fathom/stock-version.new /mnt/sd/fathom/stock-version;" ] && [ "$(grep -A1 "^cp .*stock-version" $T/st/ops | tail -1)" = sync ]'
check "what's on the remove list removed" '[ ! -e $FW/.not-copied ]'
check "nothing left beside them, the folder gone, no complaint" '[ -z "$(find $C -name "*.new")" ] && [ ! -e $H ] && [ ! -s $T/st/err ] && [ "$(cat $T/st/rc)" = 0 ]'
# a card with no firmware folder yet; the mark of a failed copy handed over (a name starting with a dot)
fresh; handed; rm $H/remove $H/card/fathom/firmware/brcm/*; echo "tried" > $H/card/fathom/firmware/brcm/.not-copied
go mounted
check "folders made as needed, a dot-file copied like any other" 'is $FW/.not-copied "tried" && grep -q "time=2" $F/stock-version && [ -z "$(ls $FW)" ] && [ ! -e $H ]'
# the same hand-over again: all there already
fresh; handed; rm $H/remove; go mounted; handed; rm $H/remove; before=$(snap); go mounted
check "handed over again with everything in place: nothing written but the folder's removal" '[ "$(cat $T/st/ops)" = "rm -rf /fathom-boot" ] && [ $(count $T/st/reads) -eq 4 ] && [ ! -e $H ]'
# not complete
fresh; handed; rm $H/complete; mkdir -p $FW; echo "tried" > $FW/.not-copied; go mounted
check "no \"complete\" (the kernel didn't unpack it all): nothing copied, nothing removed, the folder gone" \
    '[ ! -e $F/stock-version ] && [ -z "$(ls $FW)" ] && [ -e $FW/.not-copied ] && [ ! -e $H ] && [ "$(cat $T/st/ops)" = "rm -rf /fathom-boot" ]'
# no card
fresh; handed; rm -rf $F; before=$(ls -A $C); go
check "no card: nothing written under the mount point, the folder gone all the same" '[ "$(ls -A $C)" = "$before" ] && [ ! -e $H ] && [ "$(cat $T/st/ops)" = "rm -rf /fathom-boot" ]'
fresh; go; go mounted
check "nothing handed over: no program run, with a card or without" 'quiet'
# only fathom/ is taken; the remove list can't reach outside it, or take a folder
fresh; handed
echo "someone's kernel" > $H/card/uImage; mkdir -p $H/card/Music $H/etc; echo x > $H/card/Music/song.flac; echo x > $H/etc/passwd
ln -s $C/keep $H/card/fathom/link; echo "kept" > $C/keep; echo "kept" > $C/uImage; echo "kept" > $F/note; echo "kept" > $F/settings.ini
mkdir -p $F/wifi/modules; echo "old" > $F/old-note
mkdir -p $H/card/fathom/wifi; echo "a file where the card has a folder" > $H/card/fathom/wifi/modules
printf '%s\n' uImage /uImage $C/uImage ../keep fathom/../uImage fathom/./note fathom//note fathom/ fathom fathom/wifi fathom/wifi/../settings.ini "" keep > $H/remove
printf 'fathom/old-note' >> $H/remove
go mounted
check "only what is under card/fathom/ is taken" 'is $C/uImage "kept" && [ ! -e $C/Music ] && [ ! -e $C/etc ] && [ ! -e $F/link ] && is $FW/brcmfmac43430-sdio.txt "nvram"'
check "a folder on the card isn't replaced by a file" '[ -d $F/wifi/modules ] && [ -z "$(find $C -name "*.new")" ]'
check "the remove list: paths inside fathom/ only, files only, the last line with no line end too" \
    'is $C/uImage "kept" && is $C/keep "kept" && is $F/note "kept" && is $F/settings.ini "kept" && [ -d $F/wifi ] && [ ! -e $F/old-note ] && [ ! -e $H ]'
# a copy that fails (a full card)
fresh; handed; printf 'name=Linux-3.10.14\ntime=1\n' > $F/stock-version; echo "cp *" > $T/st/broken; : > $T/st/half; go mounted
check "a copy that fails part-way: the card's file as it was, nothing half-written left, the folder gone" \
    'grep -q "time=1" $F/stock-version && [ ! -e $FW/brcmfmac43430-sdio.bin ] && [ -z "$(find $C -name "*.new")" ] && [ ! -e $H ] && [ "$(cat $T/st/rc)" = 0 ] && grep -q "^rm -f .*sdio.bin.new$" $T/st/ops'
# the power cut before each step of a file's replacement; h2boot hands the same over at the next start
hand_one() { mkdir -p $H/card/fathom; echo "the new text" > $H/card/fathom/stock-version; echo 1 > $H/complete; }
one() { fresh; hand_one; echo "the old text" > $F/stock-version; }
n=1
while :; do
    one; echo $n > $T/st/cut
    go mounted
    [ -e $T/st/cut-at ] || break
    at=$(cat $T/st/cut-at); left="stock-version: $(what $F/stock-version), .new: $(what $F/stock-version.new)"
    check "  cut before step $n ($at): the card's file is whole (the old one, the new one) or not there" \
        'is $F/stock-version "the old text" || is $F/stock-version "the new text" || { [ ! -e $F/stock-version ] && is $F/stock-version.new "the new text"; }'
    echo "       left by the cut: $left"
    rm -f $T/st/cut; rm -rf $H; hand_one; go mounted
    check "  ...handed over again at the next start: in place, nothing beside it" 'is $F/stock-version "the new text" && [ -z "$(find $C -name "*.new")" ] && [ ! -e $H ]'
    n=$((n + 1))
done
check "five steps (copy, sync, remove, rename, the folder), each cut before it" '[ $n -eq 6 ]'
one; echo 1 > $T/st/cut; : > $T/st/half; go mounted
check "  cut while the copy is being written: the old file untouched, part of a .new" 'is $F/stock-version "the old text" && [ -s $F/stock-version.new ] && ! is $F/stock-version.new "the new text"'
rm -f $T/st/cut $T/st/half; rm -rf $H; hand_one; go mounted
check "  ...handed over again: in place" 'is $F/stock-version "the new text" && [ -z "$(find $C -name "*.new")" ]'
# both at one start: the third, with something handed over
third; handed; start
check "going back and a hand-over at the same start: both done" '[ $running = old ] && old_back && is $FW/brcmfmac43430-sdio.bin "wifi bytes" && [ ! -e $H ]'

check "no complaint from the script anywhere above" '[ ! -s $T/errs ]'

# ---- S01bootlog calls it: once the card is mounted, and with no card
echo "S01bootlog"
rooted $SRC/etc/init.d/S01bootlog $T/S01bootlog -e "$FILE_FOR_DEVICE"
cat > $T/boot/mount <<X
#!/bin/sh
[ "\$2" = vfat ] || exit 0
[ -e "\$5" ] || exit 1
echo "\$5 \$6 vfat rw 0 0" >> $R/proc/mounts
X
printf '#!/bin/sh\nexit 0\n' > $T/boot/sleep
printf '#!/bin/sh\nexit 0\n' > $T/boot/umount
printf '#!/bin/sh\nexit 0\n' > $T/boot/sync
printf '#!/bin/sh\n[ "$1" = devmem ] && [ $# -eq 3 ] && echo 0x00000001\nexit 0\n' > $T/boot/busybox
printf '#!/bin/sh\necho "kernel says hello"; cat %s/dev/kmsg\n' $R > $T/boot/dmesg
printf '#!/bin/sh\necho "Linux fathom-h2 test"\n' > $T/boot/uname
printf '#!/bin/sh\nexec %s "$@"\n' "$shreal" > $T/boot/sh
chmod +x $T/boot/*
HOST=$R/sys/devices/platform/13450000.mmc/mmc_host/mmc0
boot_root() {
    rm -rf $R/sys $R/dev $R/proc $R/mnt $R/tmp $R/var $H
    mkdir -p $R/dev $R/proc $R/tmp $R/var/run $R/sys/block $R/sys/class/mmc_host $R/sys/fs/pstore \
        $R/sys/bus/platform/devices $R/sys/class/leds/blue $HOST
    : > $R/proc/mounts; : > $R/dev/kmsg
    echo "?" > $R/proc/uptime
    for f in cpuinfo meminfo interrupts; do echo "$f" > $R/proc/$f; done
    ln -s ../../devices/platform/13450000.mmc/mmc_host/mmc0 $R/sys/class/mmc_host/mmc0
}
boot_root
mkdir -p $HOST/mmc0:0001/block/mmcblk0
ln -s ../devices/platform/13450000.mmc/mmc_host/mmc0/mmc0:0001/block/mmcblk0 $R/sys/block/mmcblk0
: > $R/dev/mmcblk0; : > $R/dev/mmcblk0p1
mkdir -p $F/bin; printf '#!/bin/sh\n' > $F/bin/fathom-player; chmod +x $F/bin/fathom-player
echo "new kernel" > $C/uImage; echo "old kernel" > $C/uImage.prev; echo "a new kernel" > $F/boot-new
handed
echo "fathom.boot=ro rd_start=0x81c00000 rd_size=0x71000 loglevel=7" > $R/proc/cmdline
( PATH=$T/boot:$PATH $shreal $T/S01bootlog start > $T/boot.out 2>&1 )
check "with a card: cardboot run once it is mounted (the start counted, the firmware on the card, the folder gone)" \
    'grep -q " $C " $R/proc/mounts && [ "$(marks)" = "boot-try1 " ] && is $FW/brcmfmac43430-sdio.bin "wifi bytes" && [ ! -e $H ] && is0'
until_ '[ "$(cat $R/sys/class/leds/blue/brightness 2>/dev/null)" = 0 ]'
check "...and the start-up's report written as before" 'grep -q "kernel says hello" $F/boot-1.log && grep -q "^cmdline: fathom.boot=ro" $F/boot-1.log'
boot_root; handed
( PATH=$T/boot:$PATH $shreal $T/S01bootlog start > $T/boot.out 2>&1 )
check "with no card: the folder gone all the same, nothing made under the mount point" '[ ! -s $R/proc/mounts ] && [ ! -e $H ] && [ -z "$(ls -A $C)" ]'
check "nothing said by the start-up script either time" '[ ! -s $T/boot.out ]'

done
rm -rf $T
finish

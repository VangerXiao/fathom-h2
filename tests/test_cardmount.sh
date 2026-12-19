#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# card_mount (usr/lib/fathom/card.sh): which partition of the card ends up on
# /mnt/sd, FAT32 or exFAT. Against a root made here, with stand-ins for mount
# and umount: a "volume" is a folder under st/vol named after its device, its
# file system in st/fs.<device>; mounting copies it into place.
#   sh tests/test_cardmount.sh
set -u
. "$(dirname "$0")/lib.sh"
mkdir -p $T/bin $T/st/vol $R/usr/lib/fathom $R/dev $R/mnt/sd $R/proc $R/var/run
rooted $SRC/usr/lib/fathom/card.sh $R/usr/lib/fathom/card.sh -e "$FILE_FOR_DEVICE"

# mount -t FS -o OPTS DEV DIR: only a device that is there, holds a volume, and of that file system
cat > $T/bin/mount <<X
#!/bin/sh
echo "\$2 \${5##*/}" >> $T/st/mounts
[ -e "\$5" ] || exit 1
[ "\$(cat $T/st/fs.\${5##*/} 2>/dev/null)" = "\$2" ] || exit 1
case "\$4" in rw,noatime,dirsync,errors=continue,gid=33,fmask=0002,dmask=0002) ;; *) echo "options: \$4" >> $T/st/bad; exit 1 ;; esac
rm -rf "\$6"; cp -r $T/st/vol/\${5##*/} "\$6"
echo "\$5 \$6 \$2 rw 0 0" > $R/proc/mounts
X
cat > $T/bin/umount <<X
#!/bin/sh
echo "umount" >> $T/st/mounts
rm -rf "\$1"; mkdir -p "\$1"; : > $R/proc/mounts
X
chmod +x $T/bin/*
export PATH=$T/bin:$PATH

# vol DEVICE FS [fathom]: a partition (or the whole disk) holding a volume, with Fathom on it or not
vol() {
    : > $R/dev/$1
    echo $2 > $T/st/fs.$1
    mkdir -p $T/st/vol/$1
    if [ "${3:-}" = fathom ]; then
        mkdir -p $T/st/vol/$1/fathom/bin
        printf '#!/bin/sh\n' > $T/st/vol/$1/fathom/bin/fathom-player
        chmod +x $T/st/vol/$1/fathom/bin/fathom-player
    fi
}
# exfat_boot DEVICE COUNT: the device's first sector an exFAT one's, with COUNT clusters
le32() { le_n=$1; for le_i in 1 2 3 4; do printf "\\$(printf %03o $((le_n % 256)))"; le_n=$((le_n / 256)); done; }
exfat_boot() {
    { printf '\353\166\220EXFAT   '; dd if=/dev/zero bs=81 count=1 2>/dev/null; le32 $2; dd if=/dev/zero bs=416 count=1 2>/dev/null; } > $R/dev/$1
}
why() { cat $R/var/run/fathom-card-why 2>/dev/null; }
fresh_card() { rm -rf $R/dev/* $T/st/vol/* $T/st/fs.* $T/st/mounts $T/st/bad $R/mnt/sd $R/var/run/fathom-card-why; mkdir -p $R/mnt/sd; : > $R/proc/mounts; : > $R/dev/mmcblk0; }
try() { got=$( . $R/usr/lib/fathom/card.sh; card_mount mmcblk0 ); rc=$?; got=${got##*/}; on=$(cut -d' ' -f3 $R/proc/mounts 2>/dev/null); }
tries() { tr '\n' ',' < $T/st/mounts 2>/dev/null; }

echo "card_mount: the partition that has Fathom, FAT32 or exFAT"
fresh_card; vol mmcblk0p1 vfat fathom; try
check "a FAT32 card: its first partition, in one mount" '[ $rc = 0 ] && [ "$got" = mmcblk0p1 ] && [ "$on" = vfat ] && [ "$(tries)" = "vfat mmcblk0p1," ]'
fresh_card; vol mmcblk0p1 exfat fathom; try
check "an exFAT card: its first partition, FAT tried first and refused" '[ $rc = 0 ] && [ "$got" = mmcblk0p1 ] && [ "$on" = exfat ] && [ "$(tries)" = "vfat mmcblk0p1,exfat mmcblk0p1," ]'
check "  with Fathom's player on it" '[ -x $R/mnt/sd/fathom/bin/fathom-player ]'
fresh_card; vol mmcblk0 exfat fathom; try
check "an exFAT card without a partition table: the whole disk" '[ $rc = 0 ] && [ "$got" = mmcblk0 ] && [ "$on" = exfat ]'
fresh_card; vol mmcblk0 vfat fathom; try
check "a FAT32 card without a partition table: the whole disk" '[ $rc = 0 ] && [ "$got" = mmcblk0 ] && [ "$on" = vfat ]'
fresh_card; vol mmcblk0p1 vfat; vol mmcblk0p2 exfat fathom; try
check "a small FAT32 partition first (a Mac's GUID table), Fathom on the exFAT one after it: that one" '[ $rc = 0 ] && [ "$got" = mmcblk0p2 ] && [ "$on" = exfat ] && [ -x $R/mnt/sd/fathom/bin/fathom-player ]'
fresh_card; vol mmcblk0p1 exfat; vol mmcblk0p2 vfat fathom; try
check "the other way round: the FAT32 one with Fathom" '[ $rc = 0 ] && [ "$got" = mmcblk0p2 ] && [ "$on" = vfat ]'
fresh_card; vol mmcblk0p1 vfat; vol mmcblk0p2 exfat; try
check "no partition has Fathom: the first, as before" '[ $rc = 0 ] && [ "$got" = mmcblk0p1 ] && [ "$on" = vfat ]'
fresh_card; vol mmcblk0p1 exfat; try
check "an exFAT card without Fathom: mounted all the same (the callers say what's missing)" '[ $rc = 0 ] && [ "$got" = mmcblk0p1 ] && [ "$on" = exfat ]'
fresh_card; vol mmcblk0p1 ntfs; try
check "a card of neither: not mounted" '[ $rc != 0 ] && [ -z "$got" ] && [ ! -s $R/proc/mounts ]'
fresh_card; vol mmcblk0p1 vfat fathom; vol mmcblk0 vfat fathom; try
check "a partition table: the whole disk isn't tried" '[ "$got" = mmcblk0p1 ] && ! grep -q " mmcblk0$" $T/st/mounts'
fresh_card; vol mmcblk0p1 ntfs; vol mmcblk0 vfat fathom; try
check "a partition the kernel saw in a card without a table, and it doesn't mount: the whole disk" '[ $rc = 0 ] && [ "$got" = mmcblk0 ] && [ "$on" = vfat ]'
fresh_card; rm -f $R/dev/mmcblk0; try
check "no card: not mounted, nothing tried" '[ $rc != 0 ] && [ ! -s $T/st/mounts ]'

echo "card_mount: an exFAT card with too many clusters for the H2's memory"
fresh_card; vol mmcblk0p1 exfat fathom; exfat_boot mmcblk0p1 973664; try
check "a 32 GB card with 32 KB clusters (the owner's): mounted, no reason left" '[ $rc = 0 ] && [ "$on" = exfat ] && [ -z "$(why)" ]'
check "  the sector made as the H2's card's is (32 bytes in: 973664)" '[ "$(od -An -tu4 -j92 -N4 $R/dev/mmcblk0p1 | tr -d " ")" = 973664 ] && [ $(wc -c < $R/dev/mmcblk0p1) = 512 ]'
fresh_card; vol mmcblk0p1 exfat fathom; exfat_boot mmcblk0p1 16777216; try
check "at the limit (2 TB with 128 KB clusters): mounted" '[ $rc = 0 ] && [ "$on" = exfat ] && [ -z "$(why)" ]'
fresh_card; vol mmcblk0p1 exfat fathom; exfat_boot mmcblk0p1 16777217; try
check "one over: not mounted, exFAT not even tried, the reason left" '[ $rc != 0 ] && [ ! -s $R/proc/mounts ] && ! grep -q "^exfat mmcblk0p1$" $T/st/mounts && [ "$(why)" = clusters ]'
fresh_card; vol mmcblk0p1 exfat fathom; exfat_boot mmcblk0p1 4000000000; try
check "a count of ten digits (4 KB clusters on a 16 TB volume): refused" '[ $rc != 0 ] && [ "$(why)" = clusters ]'
fresh_card; vol mmcblk0p1 exfat; exfat_boot mmcblk0p1 67108864; vol mmcblk0p2 vfat fathom; try
check "refused on the first partition, Fathom on a FAT32 one after it: that one, no reason left" '[ $rc = 0 ] && [ "$got" = mmcblk0p2 ] && [ "$on" = vfat ] && [ -z "$(why)" ]'
fresh_card; vol mmcblk0 exfat fathom; exfat_boot mmcblk0 67108864; try
check "a card without a table, too many: refused" '[ $rc != 0 ] && [ "$(why)" = clusters ]'
fresh_card; vol mmcblk0p1 exfat fathom; exfat_boot mmcblk0p1 67108864; try; fresh_card; vol mmcblk0p1 vfat fathom; try
check "the reason gone once a card mounts" '[ $rc = 0 ] && [ -z "$(why)" ]'
fresh_card; vol mmcblk0p1 ntfs; try
check "a card of neither: no reason given (the screen as before)" '[ $rc != 0 ] && [ -z "$(why)" ]'
check "the options the same for both, every time" '[ ! -e $T/st/bad ]'
finish

# Installing Fathom on a HiFi Walker H2

Fathom runs from the microSD card. All it puts on the H2 itself is a small bootloader,
which starts Fathom from the card and can still start the stock firmware. Your music
stays where it is: Fathom only reads it.

**Which H2:** the one sold from 2023. In the stock firmware, System Settings → About the
player → Version shows **V1.9 to V2.3** on these. Older H2s (V1.1 to V1.8) aren't
supported yet, and the installer refuses them.

**Surfans F20:** it's the same player inside, and one owner has reported that Fathom runs
well on theirs. We haven't tried it ourselves. Only the newest F20 matches the supported
H2: the one whose stock firmware shows **V3.4**. Older F20s (V2.2 to V3.3) are like the
older H2s and aren't supported. Uninstall Fathom has only been tried with HiFi Walker's
update file.

**You need:**

- a microSD card, formatted **FAT32** or **exFAT** (as cards come from the shop);
- the H2 charged above 50 %;
- the release, `fathom-h2-VERSION.zip`, unzipped on a computer.

### The card

There's no need to format it: cards up to 32 GB come as FAT32, bigger ones as exFAT, and
Fathom starts from either. exFAT can also hold a single file over 4 GB (an hour or more of
DSD256, say), which FAT32 can't. Keep it to one partition, as cards come: with two, the
bootloader and Fathom may not use the same one. Formatting it yourself, keep the default
allocation unit (cluster) size: an exFAT card with very small ones (4 KB on a 256 GB card,
say) needs more memory than the H2 has, and the H2 says "Can't use this card" instead of
starting.

A few things in the bootloader's own menu write to the card (a backup of the flash, among
them) and work on a FAT32 card only: they say "Needs a FAT32 card" on an exFAT one. For
those, a small FAT32 card is enough.

**Already using Fathom from a FAT32 card?** A bootloader from Fathom 0.28.0 or earlier
reads FAT32 only. The update to this version installs the new one by itself (it restarts
once more to do so); then the card's contents can be copied to an exFAT card.

A card that is neither (formatted NTFS, or not formatted at all) makes the H2 say "Can't
read the SD card: it needs to be FAT32 or exFAT". To format one on a Mac: Disk Utility,
View > Show All Devices, select the card itself (not the volume under it), Erase: Format
**ExFAT**, Scheme **Master Boot Record**. Formatting erases the card.

## 1. Put your music in a `Music` folder

Fathom looks for music in a folder called `Music` at the top of the card (subfolders
inside it are fine). Music anywhere else on the card won't show up, so if yours is at the
top of the card or in a folder with another name, move it into `Music` first.

## 2. Copy Fathom to the card

Put the card in the computer and copy everything inside the release's `sd/` folder to the
top of the card. The release's other folders (`recovery/` and `about/`) stay on the
computer.

| On the card | What it is |
|---|---|
| `update.upt` | the installer, for the stock firmware's updater |
| `uImage`, `linux_cmdline.txt` | the system Fathom runs on |
| `fathom/` | the player, its fonts and themes; later also your settings and library |
| `Music/` | your music, untouched |

## 3. Install

Put the card in the H2 and turn it on (the stock firmware, as usual). Go to
**System Settings → Firmware Update**. The H2 restarts into its updater, installs Fathom's
bootloader, and restarts into Fathom, which reads your library (a few minutes the first
time for a big one; later checks take seconds).

**If your H2 has Rockbox:** Firmware Update won't work from the stock firmware, because
Rockbox's bootloader starts Rockbox where the updater should start. Instead, turn the H2
off, hold **Vol+** while turning it on to open Rockbox's bootloader menu, and choose
**Boot select → HibyOS Recovery**. The stock updater runs from there and installs Fathom
as above. Fathom's bootloader takes the place of Rockbox's.

If HibyOS Recovery freezes there, or that menu's **Bootloader → Install or update** stays
on "Installing", turn the H2 off (hold Power for 10 seconds) and install with a computer
instead: [ADVANCED.md](ADVANCED.md), under "Installing or recovering with a computer
(jztool)". That way works whatever bootloader is on the H2.

At that first start, Fathom also copies the Bluetooth and Wi-Fi firmware from the stock
firmware into its own folder, and says so. Fathom can't distribute those files, but every
H2 already has them: there's nothing more to do for Bluetooth and Wi-Fi.

The stock firmware stays on the H2: hold **Play** while turning it on to start it instead.
You can delete `update.upt` from the card afterwards.

## Next

- **Recommended:** make a backup of your H2's flash, in a few minutes, from the
  bootloader's menu. [ADVANCED.md](ADVANCED.md) explains how.
- **Using Fathom**, from adding music to EQ, Bluetooth headphones, radio and updates:
  [GUIDE.md](GUIDE.md).
- **To remove Fathom** and go back to HiBy's firmware: in Fathom (not in the stock
  firmware), Settings → About → Uninstall Fathom ([GUIDE.md](GUIDE.md)). If Fathom won't
  start, [ADVANCED.md](ADVANCED.md) has the way by hand, under "Removing Fathom".
- **If the installer won't run** or the H2 doesn't start: [ADVANCED.md](ADVANCED.md).
- **If Fathom keeps starting again while it reads your library:** a file in the library
  is stopping the player. Fathom sets such a file aside by itself once it has stopped on
  it twice, so a few minutes may get it through, and Settings → Library → Files not read
  then says which files they were. If it doesn't get through, start with a few albums
  in `Music` and add the rest in parts, and please report it with the logs
  ([ADVANCED.md](ADVANCED.md), "Logs").

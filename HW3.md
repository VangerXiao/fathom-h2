# Fathom on the H2 hardware revision 3 (stock V1.7 to V1.8)

This branch adds the older H2 with stock firmware V1.7 to V1.8 (hardware
revision 3: AIGO Eros Q V2.1, Surfans F20 V3.0-V3.3). The hw3 board was
brought up from a stock V1.7/V1.8 player: `dmesg`, `/proc/mtd`, the bootloader
and the stock scripts. It builds on the hw2 support (PR #13 in the upstream
repository), which this branch also carries.

## What differs from hw4 (and from hw2)

| | hw4 | hw3 | hw2 |
|---|---|---|---|
| PMU | AXP2101 | AXP192 (ID 0x03), i2c2 0x34 | AXP192 |
| Power key | PB31 | PB7 | PB7 |
| Back key | PA18 | PD5 | PD5 |
| LCD power | none (PB14 is headphone detect) | PB14, active high | PB14 |
| Bluetooth `BT_REG_ON` | PC18 | PC19 | PC19 |
| Bluetooth module | Broadcom CYW43438 | **Qualcomm CSR8811** (`/etc/csr8811.psr`) | BCM (per PR #13) |
| USB-C controller | TCS1421 CFG1:CFG0 (PB30, PD5) | **TCS1421 CFG1 only (PB30); CFG1=1 is DRP** | CFG1 only |
| Panel | GC9308 (or ILI9342C on F20 v3.6) | **GC9308-class** (GC9A01-like init, inverted) | ILI9342C, positive |
| Wi-Fi | BCM43438 on SDIO (MSC1) | **none** | none (disabled) |
| Headphone / line-out detect | PB14 / PB22 | AXP192 GPIO0 / GPIO1 | AXP192 GPIO0 / GPIO1 |
| Stock firmware | V1.9 - V2.4 | V1.7 - V1.8 | V1.4 - V1.6 |
| Installer model | `erosq_2024` | `erosq` | `erosq` |

The ES9018K2M DAC, headphone amplifier and output switch pins, the TCU PWM0
backlight on PC25, the microSD slot, the scroll wheel on PB23/PB24 and the
32 kHz clock on PB26 are the same as hw4/hw2. Confirmed against a stock
player's dmesg (GPIO requests: 86 BT_PWR PC22, 62 TCS1421_CFG1 PB30, 46 LCD
power PB14, 45 LCD reset PB13, 89 BL_PWR PC25, 83 BT_REG_ON PC19, 55/56
scroll PB23/PB24, 42/43 microSD power/card-detect PB10/PB11, audio pins
PB5/PB6/PB8/PB9/PB12/PB15/PB21).

### USB-C

hw3's TCS1421 has only CFG1 (PB30, GPIO 62); there is no CFG0 (`PD5` is the
Back key). The stock firmware leaves CFG1 high and its dmesg shows the dwc2
OTG ID pin switching from host to peripheral when a cable is attached (`ID PIN
CHANGED! init DWC as A_HOST` then `init DWC core as B_PERIPHERAL`); the 5 V
switch `USB_DRVVBUS` (PB25) is present too. So hw3 is dual-role, not sink-only:
a USB-C to USB-C cable works (charging and a data connection to a computer),
and the port can act as host for a USB DAC.

In practice CFG1 must stay high on hw3: with CFG1 = 0 (the sink the hw4 state
machine asks for, and what Rockbox's hw3 bootloader leaves) Fathom's Linux USB
gadget did not enumerate at all on the player (the PC saw nothing), while with
CFG1 = 1 it does. So `fathom-usbrole` keeps CFG1 = 1 for hw3 (role chosen by the
ID signal, like the stock firmware) and its state machine only decides whether
to look for a USB DAC. hw2, which lacks CFG0 too but has not been shown to do
DRP, keeps the sink-only path from PR #13.

### USB network

hw3 has no Wi-Fi, so the USB link to a computer is its network. Fathom's USB
gadget carries a network function besides the serial console and USB drive;
the H2 is `10.42.0.1`, the computer gets `10.42.0.2` from `udhcpd` (no router or
DNS options, so the computer never routes through the H2).

- hw4/hw2 use **CDC ECM** (`ecm.usb0`), which Linux and macOS have drivers for
  but Windows does not (Device Manager shows "CDC ECM" with a yellow mark).
- **hw3 uses CDC NCM** (`ncm.usb0`): Windows 11, Linux and macOS have drivers.
  Verified on Windows 11 26H2 (build 26300): "UsbNcm Host Device", adapter
  `以太网 2` gets `10.42.0.2/24`, `ping 10.42.0.1` works and SSH logs in
  (`ssh root@10.42.0.1`, banner `SSH-2.0-dropbear`, `uname -a` = 6.18.63
  mips) - SSH is already on (`ssh.on = 1`); the SSH screen shows the `usb0` IP.
- **RNDIS** (`rndis.usb0`) is kept for Windows 10, selected with
  `fathom.usbnet=rndis` on the kernel command line (edit `linux_cmdline.txt` on
  the card; `fathom.usbnet=ecm` selects ECM). Its IAD function class is set to
  `EF/04/01` so Windows matches it as RNDIS (`rndiscmp.inf`). On the Windows 11
  26H2 test machine RNDIS bound but failed to start (Code 10, status
  `0xC0000001`) - the same signature as other reports of newer Windows 11
  builds with Linux RNDIS gadgets - which is why NCM is the default. RNDIS on
  Windows 10 itself was not tested.
- **Fathom's network is the USB link on hw3.** With no Broadcom Wi-Fi
  firmware on the card (hw3; hw2 too) and `usb0` there, the Wi-Fi switch is the
  USB network's (`wifi_usb_mode()`): turning it on runs `fathom-usbnet on`
  (usb0 `10.42.0.1` + `udhcpd`), and while the computer is attached (usb0 has
  a carrier) `wifi_connected()`/`net_up()` are true. Turning it off stops radio,
  the network drive and update/clock checks; `usb0`, SSH and USB drive mode stay
  up. The Wi-Fi screen shows the switch, then the link as "USB network" with
  `10.42.0.1` (or "Not connected", "Connect USB"); no scan or network list.
  - **Network drive over USB works**: with it on, the drive starts at
    `https://10.42.0.1/` (user `fathom`, the password from settings; the
    certificate carries CN/SAN `10.42.0.1` and an IP SAN, and `fathom-h2.local`
    as a DNS name). Tested from Windows 11: WebDAV `PROPFIND /` lists the music
    folder, a 8.5 MB MP3 downloaded in 6 s (about 1.4 MB/s); the address shown
    is `10.42.0.1` and no `mdnsd` runs without Wi-Fi.
  - **Radio, updates and the clock follow the same link**: `net_up()` /
    `wifi_connected()` are used by radio, packs, scrobbling, automatic update
    checks, the HTTPS clock and NTP. When the USB link comes up the player
    starts `fathom-ntp usb` (the loop watches usb0's carrier; it stops when the
    switch goes off or the cable is out), and the update check and clock ask
    `api.github.com` over it. Without the computer forwarding or sharing its
    internet those last ones fail with "no answer" (observed); the network
    drive and SSH do not need internet.
  - **Internet on the player** still needs an upstream: the computer sharing
    its connection (NAT/ICS, or a proxy on `10.42.0.2`; Fathom's `http_proxy`
    environment hook makes `net_up()` true for radio), an OTG Ethernet adapter
    (kernel host-side USB net drivers are not built), or Bluetooth PAN (not
    enabled). The USB link gives the player only the computer's 10.42.0.2
    address, no gateway or DNS.

### Display

hw3 uses the GC9308-class panel introduced with this revision: Rockbox's
`erosqnative_lcd_cmd_enable_gc9308` sequence (from the EROS Q V2.1
`uboot.bin`), with the same init as hw4's GC9308. The hw3 device tree asks for
`ingenic,panel = "gc9308"`. The driver still tries to read the panel ID and
falls back to the device tree when it does not recognise it.

## Flash layout and the recovery partition

A stock hw3's `/proc/mtd` (the hw4 layout is the same; confirmed on the
player):

| dev | size | name | use |
|---|---|---|---|
| mtd0 | 512 KiB | uboot | HiBy bootloader; **Fathom's installer replaces only this** |
| mtd1 | 2.5 MiB | logo | boot logo |
| mtd2 | 6 MiB | kernel | stock kernel (`0x300000`) |
| mtd3 | 7 MiB | recovery | **HiBy recovery / updater. Fathom never writes it.** |
| mtd4 | 64 MiB | rootfs | stock rootfs (`0x1000000`) |
| mtd5 | 48 MiB | data | stock user data |

**Do not touch mtd3 (recovery).** The stock updater is what installs Fathom's
bootloader, and Fathom's installer UPT lists only `bootloader`. Fathom's
uninstall goes through HiBy's recovery (the CPM scratch register signal
`0x1a1a`), which writes whatever the stock update file says; it does not
rewrite the recovery partition.

Recovery mode from a stock player: hold **Volume Up + Power** (or run
System Settings > Firmware Update). Hold **Menu** while plugging in USB for
the Ingenic USB boot mode (`jztool`).

## What changed in the tree

- `buildroot/external/board/h2/patches/linux/0042-...`: the hw2 board option
  and `hifiwalker-h2-hw2.dts` (from PR #13).
- `.../0043-...`: the AXP192 battery, charger and jack monitor driver
  (`x-powers,axp192-battery-ro`) used by both hw2 and hw3.
- `.../0044-...`: `ingenic,invert-panel` device-tree property (hw4 sets it,
  hw3/hw2 do not).
- `.../0045-...`: the hw3 board option and `hifiwalker-h2-hw3.dts` (this
  branch). Same pins as hw2; GC9308-class panel; no Wi-Fi; UART0 enabled for
  the CSR8811 Bluetooth bring-up (see below).
- `buildroot/external/board/h2/linux-hw3.fragment` and
  `buildroot/external/configs/fathom_h2_hw3_defconfig`: the hw3 kernel
  configuration.
- `device/usbrole.c`: hw3 keeps TCS1421 CFG1 high (dual role, like the stock
  firmware; CFG1 low gave no USB gadget on the player).
- `device/btpower.c` (`fathom-btpower`, in the root filesystem),
  `buildroot/external/package/bluez-legacy/` (`bccmd` and `hciattach` from
  BlueZ 5.50, staged to `fathom/bt/usr/sbin` on the card, not in the RAM disk)
  and `rootfs-overlay/usr/sbin/fathom-bluetooth`: the CSR8811 bring-up.

## Build

The project's Docker build, using the hw3 helper (it sets the three knobs):

```sh
sh build-hw3.sh all        # rootfs + kernel, bootloader, installer UPT
# or one step at a time:
sh build-hw3.sh rootfs
sh build-hw3.sh bootloader
sh build-hw3.sh installer
```

Run it inside the project's container, e.g. `docker/run.sh sh build-hw3.sh
rootfs`. The knobs are `FATHOM_DEFCONFIG=fathom_h2_hw3_defconfig`,
`H2_BOOTLOADER_TARGET=erosqnative_v3` and `UPT_MODEL=erosq`.

`erosqnative_v3` is Rockbox's bootloader target for hw3 (hw2 uses
`erosqnative`; hw4 uses `erosqnative_v4`). The SD files are in
`build/images/sd/`: `uImage`, `linux_cmdline.txt` and `fathom/`. The kernel
has the hw3 device tree built in (`CONFIG_X1000_HIFIWALKER_H2_HW3=y`).

## Install

1. Use a FAT32 card. Copy `build/images/sd/` to its top and your music into
   `Music/`.
2. Copy `fathom-hw3-install.upt` to the top of the card as `update.upt`.
3. Put the card in the H2 and run System Settings > Firmware Update from the
   stock firmware. It installs Fathom's bootloader and restarts into Fathom.

Hold Vol+ at power-on for the bootloader menu. Play starts the stock
firmware. The menu's Debug tools > Dump entire flash writes `flash.img` to
the card; do that before relying on the player.

## Known limits of this branch

- **Bluetooth (CSR8811): controller and scan work at 1.5 Mbaud; A2DP audio
  still to be tried with headphones.** hw3 has a Qualcomm CSR8811 on UART0
  (`/dev/ttyS0`), not the Broadcom part Fathom uses on hw4/hw2. What is in
  place:
  - `fathom-btpower` (root filesystem, `device/btpower.c`) drives BT_PWR
    (PC22) and BT_REG_ON (PC19), so the module is powered only while
    Bluetooth is on.
  - The bootloader copies the stock system's `/etc/csr8811.psr` to the card as
    `fathom/firmware/csr8811.psr`.
  - `fathom-bluetooth` (hw3 branch, when that file is on the card) brings it
    up: the chip boots in BCSP at 115200, so it runs `bccmd -t bcsp ... psload
    -r` with a copy of the PSR whose `&01ea` (PSKEY_UART_BITRATE) is changed
    from 3 Mbaud to 1.5 Mbaud. This SoC's UART0 is clocked at 24 MHz and a
    16550 divides by 16, so 1.5 Mbaud is its maximum (the rate hw4's Broadcom
    runs at); 3 Mbaud, which the stock firmware uses, cannot be generated.
    bccmd's warm reset brings the chip up in H4 (`&01f9`), then `hciattach
    any 1500000` attaches it and hci0 appears with the PSR's address
    (`42:54:30:00:31:ae`).
  - `bccmd` and `hciattach` are BlueZ 5.50's (the `bluez-legacy` package), on
    the card in `fathom/bt/usr/sbin`. The single `Frame reassembly failed`
    line the kernel logs at attach is the line settling; HCI Reset then goes
    through.
  Verified through Fathom's own helper: `fathom-bt start` brings the whole
  stack up (`fathom-bt health` exits 0), `fathom-bt scan 12` finds nearby
  audio devices, and `fathom-bt stop` shuts it all down again (no daemons,
  hci0 or modules left; two start/stop cycles in a row were clean). Pairing
  with headphones, A2DP playback and AVRCP were not tried (no Bluetooth
  headphones available for the test).
- **USB-C DAC host mode works** (tested with a KT USB Audio, 31b2:0010,
  full-speed): unplugging the computer and attaching the DAC made `usbrole`
  find it (`bus: if01 31b2:0010(3)`), load `snd-usb-audio` (`USB audio driver
  loaded (87 ms)`) and the player play through it (`usb dac: card 1 KT USB
  Audio (31b2:0010), hardware volume, -4000 cdB`), with the DAC's name shown.
  The USB-C port is DRP with CFG1 high: device to a computer, host to a DAC.
  While switching from gadget to host `dwc2` logs a few FIFO-flush timeouts;
  they did not stop the switch. Volume is the DAC's own UAC control (1 dB a
  step); this DAC's lowest step is -50 dB (Fathom records it as `-5000` in
  `fathom/volume-usb-31b2-0010`), which is quiet but not mute, and Fathom does
  not set a mute switch - normal for this DAC and the same on hw4.
- **Power off works** (AXP192, tested by hand on the device: the player powers
  off and back on).
- **No Wi-Fi.** hw3 has no Wi-Fi module; the USB link is its network (above).
  Radio, update checks and the clock therefore need the computer on the other
  end of the USB cable to share its internet; the network drive and SSH do not.
- **USB-C role on hw3 is CFG1-only DRP, kept high** (CFG1=0 gave no USB
  gadget on the player). Both directions are tested: device against a computer
  (serial, USB drive, NCM network) and host against a USB DAC. While switching
  from gadget to host `dwc2` logs a few FIFO-flush timeouts; they do not stop
  the switch.
- **Bluetooth DAC (receiver) is not implemented.** Fathom's Bluetooth is A2DP
  source only (player to headphones/speakers). The stock firmware also receives
  audio from a phone (the phone sees it as "CSR-BC4", aptX); that needs A2DP
  sink support and is not in this branch. Bluetooth PAN/network sharing is not
  enabled either (`CONFIG_BT_BNEP` is off and `fathom-bt` disables BlueZ's
  `network` plugin).
- The AXP192 has no fuel gauge; capacity comes from the Rockbox open-circuit
  voltage curve and sags under load.
- Display: GC9308-class panel with the GC9308 init; if colours or orientation
  are off on a particular unit, check the `ingenic,panel` / `ingenic,invert-panel`
  properties in the hw3 device tree.

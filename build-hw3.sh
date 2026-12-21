#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build Fathom for the HiFi Walker H2 hardware revision 3 (stock V1.7-V1.8)
# inside the project's build container:
#
#   sh build-hw3.sh toolchain     Rockbox MIPS toolchain (once, ~15 min)
#   sh build-hw3.sh rootfs        rootfs + kernel -> build/images/sd/
#   sh build-hw3.sh bootloader    Rockbox bootloader for erosqnative_v3
#   sh build-hw3.sh installer     bootloader installer UPT (fathom-hw3-install.upt)
#   sh build-hw3.sh all           toolchain, rootfs, bootloader, installer
#
# See HW3.md for the full build and install notes.
set -eu
step=${1:-all}
export FATHOM_DEFCONFIG=fathom_h2_hw3_defconfig
export H2_BOOTLOADER_TARGET=erosqnative_v3
export UPT_MODEL=erosq

do_toolchain() {
    [ -x /cache/rbdev/bin/mipsel-elf-gcc ] && return 0
    ( cd bootloader/rockbox/tools &&
      RBDEV_PREFIX=/cache/rbdev RBDEV_DOWNLOAD=/cache/rbdev-dl \
      RBDEV_BUILD=/tmp/rbdev-build RBDEV_TARGET=i bash ./rockboxdev.sh )
}

case "$step" in
    toolchain)
        do_toolchain
        ;;
    rootfs)
        buildroot/build.sh
        ;;
    bootloader)
        do_toolchain
        bootloader/build.sh
        ;;
    installer)
        tools/release/make-upt.sh build/bootloader/bootloader.erosq \
            build/bootloader/fathom-hw3-install.upt
        ;;
    all)
        do_toolchain
        buildroot/build.sh
        bootloader/build.sh
        tools/release/make-upt.sh build/bootloader/bootloader.erosq \
            build/bootloader/fathom-hw3-install.upt
        ;;
    *)
        echo "usage: $0 {toolchain|rootfs|bootloader|installer|all}" >&2
        exit 2
        ;;
esac

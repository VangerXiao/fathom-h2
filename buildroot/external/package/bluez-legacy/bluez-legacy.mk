################################################################################
#
# bluez-legacy: bccmd and hciattach from BlueZ 5.50, for the EROS Q hw3's
# CSR8811 Bluetooth chip (no kernel serdev driver: userspace brings it up)
#
################################################################################

BLUEZ_LEGACY_VERSION = 5.50
BLUEZ_LEGACY_SITE = https://www.kernel.org/pub/linux/bluetooth
BLUEZ_LEGACY_SOURCE = bluez-$(BLUEZ_LEGACY_VERSION).tar.xz
BLUEZ_LEGACY_LICENSE = GPL-2.0-or-later
BLUEZ_LEGACY_LICENSE_FILES = COPYING
BLUEZ_LEGACY_INSTALL_IMAGES = YES

# Both are linked with the Bluetooth library compiled straight from the BlueZ
# source tree (the same files libbluetooth is built from); no other dependency.
# bccmd has its own BCSP transport (tools/csr_bcsp.c, ubcsp.c) and talks to the
# chip on /dev/ttyS0; hciattach's generic "any" type attaches H4 at 3 Mbaud.
define BLUEZ_LEGACY_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -I$(@D) $(TARGET_LDFLAGS) -o $(@D)/bccmd \
		$(@D)/tools/bccmd.c $(@D)/tools/csr.c $(@D)/tools/csr_hci.c \
		$(@D)/tools/csr_usb.c $(@D)/tools/csr_h4.c $(@D)/tools/csr_3wire.c \
		$(@D)/tools/csr_bcsp.c $(@D)/tools/ubcsp.c \
		$(@D)/lib/bluetooth.c $(@D)/lib/hci.c
	$(TARGET_CC) $(TARGET_CFLAGS) -I$(@D) $(TARGET_LDFLAGS) -o $(@D)/hciattach \
		$(@D)/tools/hciattach.c $(@D)/tools/hciattach_st.c \
		$(@D)/tools/hciattach_ti.c $(@D)/tools/hciattach_tialt.c \
		$(@D)/tools/hciattach_ath3k.c $(@D)/tools/hciattach_qualcomm.c \
		$(@D)/tools/hciattach_intel.c $(@D)/tools/hciattach_bcm43xx.c \
		$(@D)/lib/bluetooth.c $(@D)/lib/hci.c
endef

# On the card (post-image.sh: fathom/bt/usr/sbin), not in the RAM disk: they
# are only run while the stack is starting.
define BLUEZ_LEGACY_INSTALL_IMAGES_CMDS
	$(INSTALL) -D -m 0755 $(@D)/bccmd $(BINARIES_DIR)/bluez-legacy/bccmd
	$(INSTALL) -D -m 0755 $(@D)/hciattach $(BINARIES_DIR)/bluez-legacy/hciattach
endef

$(eval $(generic-package))

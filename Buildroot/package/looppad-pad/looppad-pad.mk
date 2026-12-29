################################################################################
#
# looppad-pad
#
# padd: the LP1's control surfaces -- the built-in 4x4 button/LED pad and a
# Novation Launchpad Mini MK3 on USB MIDI -- presented to mod-ui as the device's
# HMI so effect on/off can be addressed to buttons from the web UI.
#
# pad_led.c is a copy of pusalp1's driver; see
# the note at the top of src/pad_led.c before touching it. The Launchpad
# protocol constants in launchpad.c came from the same tree's launchpad.c.
#
# No alsa-lib dependency: the Launchpad is class-compliant USB MIDI, so
# snd-usb-audio exposes it as a plain character device that read/write/poll
# work on. See src/lp_midi.c.
#
################################################################################

LOOPPAD_PAD_VERSION = 1.0
LOOPPAD_PAD_SITE = $(BR2_EXTERNAL_LOOPPAD_JACK_PATH)/package/looppad-pad/src
LOOPPAD_PAD_SITE_METHOD = local
LOOPPAD_PAD_LICENSE = LGPL-2.1+
LOOPPAD_PAD_LICENSE_FILES = LICENSE.md

# libi2c + <i2c/smbus.h>, which the pad driver uses for the SMBus accessors.
LOOPPAD_PAD_DEPENDENCIES = i2c-tools

define LOOPPAD_PAD_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) $(TARGET_CONFIGURE_OPTS)
endef

define LOOPPAD_PAD_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/padd $(TARGET_DIR)/usr/bin/padd
	$(INSTALL) -D -m 0755 $(@D)/looppad-bootkeys \
		$(TARGET_DIR)/usr/bin/looppad-bootkeys
	$(INSTALL) -D -m 0755 $(@D)/looppad-hmi-restart \
		$(TARGET_DIR)/usr/bin/looppad-hmi-restart
	$(INSTALL) -D -m 0755 $(@D)/looppad-wifi \
		$(TARGET_DIR)/usr/bin/looppad-wifi
endef

$(eval $(generic-package))

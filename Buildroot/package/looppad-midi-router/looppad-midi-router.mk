################################################################################
#
# looppad-midi-router
#
# A JACK internal client, installed next to mod-midi-merger.so where jackd looks
# for them. See the comment at the top of src/looppad-midi-router.c.
#
################################################################################

LOOPPAD_MIDI_ROUTER_VERSION = 1.0
LOOPPAD_MIDI_ROUTER_SITE = $(BR2_EXTERNAL_LOOPPAD_JACK_PATH)/package/looppad-midi-router/src
LOOPPAD_MIDI_ROUTER_SITE_METHOD = local
LOOPPAD_MIDI_ROUTER_LICENSE = LGPL-2.1+
LOOPPAD_MIDI_ROUTER_LICENSE_FILES = LICENSE.md
LOOPPAD_MIDI_ROUTER_DEPENDENCIES = host-pkgconf jack2

define LOOPPAD_MIDI_ROUTER_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) $(TARGET_CONFIGURE_OPTS)
endef

define LOOPPAD_MIDI_ROUTER_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/looppad-midi-router.so \
		$(TARGET_DIR)/usr/lib/jack/looppad-midi-router.so
endef

$(eval $(generic-package))

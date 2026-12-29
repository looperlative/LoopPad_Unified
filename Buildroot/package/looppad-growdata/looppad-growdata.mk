################################################################################
#
# looppad-growdata
#
# Grows /data to fill the SD card at boot. See src/growdata.c.
#
################################################################################

LOOPPAD_GROWDATA_VERSION = 1.0
LOOPPAD_GROWDATA_SITE = $(BR2_EXTERNAL_LOOPPAD_JACK_PATH)/package/looppad-growdata/src
LOOPPAD_GROWDATA_SITE_METHOD = local
LOOPPAD_GROWDATA_LICENSE = LGPL-3.0+
LOOPPAD_GROWDATA_LICENSE_FILES =

define LOOPPAD_GROWDATA_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -Wall -Wextra -std=gnu11 $(TARGET_LDFLAGS) \
		-o $(@D)/looppad-growdata $(@D)/growdata.c
endef

define LOOPPAD_GROWDATA_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/looppad-growdata \
		$(TARGET_DIR)/usr/bin/looppad-growdata
endef

$(eval $(generic-package))

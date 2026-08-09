################################################################################
#
# rpi-eeprom
#
################################################################################

RPI_EEPROM_VERSION = 1249dd937d06bbff58da60e8c69985a403be04ec
RPI_EEPROM_SITE = $(call github,raspberrypi,rpi-eeprom,$(RPI_EEPROM_VERSION))
RPI_EEPROM_LICENSE = BSD-3-Clause
RPI_EEPROM_LICENSE_FILES = LICENSE
RPI_EEPROM_DEPENDENCIES = python3 rpi-userland

define RPI_EEPROM_BUILD_CMDS
endef

define RPI_EEPROM_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/rpi-eeprom-config \
		$(TARGET_DIR)/usr/bin/rpi-eeprom-config
	$(INSTALL) -D -m 0755 $(@D)/rpi-eeprom-update \
		$(TARGET_DIR)/usr/bin/rpi-eeprom-update
	$(INSTALL) -D -m 0755 $(@D)/rpi-eeprom-digest \
		$(TARGET_DIR)/usr/bin/rpi-eeprom-digest
	$(INSTALL) -d $(TARGET_DIR)/lib/firmware/raspberrypi
	cp -a $(@D)/firmware-2711 \
		$(TARGET_DIR)/lib/firmware/raspberrypi/bootloader-2711
	$(INSTALL) -D -m 0644 /dev/null \
		$(TARGET_DIR)/etc/default/rpi-eeprom-update
	echo 'FIRMWARE_RELEASE_STATUS="default"' \
		> $(TARGET_DIR)/etc/default/rpi-eeprom-update
endef

$(eval $(generic-package))

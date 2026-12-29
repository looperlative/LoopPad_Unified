################################################################################
#
# pusalp1
#
# The LP1 looper that LoopPad_OS ships, in its 64-bit build, so the unified
# image can run it in "pusa" mode. A proprietary program, provided ready built
# in prebuilt/pusalp1 at the top of this repository, with its data files; see
# prebuilt/LICENSE.txt. After replacing it, run "make pusalp1-rebuild".
#
# Installs:
#   /usr/bin/pusalp1               the binary S90pusalp1 falls back to
#   /usr/share/pusalp1/LP1/        factory working-directory contents, copied
#                                  to /data/LP1 by S05firstboot only when
#                                  /data/LP1 does not exist (never over a
#                                  migrated device's loops, config or licence)
#
################################################################################

PUSALP1_SITE = $(BR2_EXTERNAL_LOOPPAD_JACK_PATH)/../prebuilt/pusalp1
PUSALP1_VERSION = $(shell cat $(PUSALP1_SITE)/VERSION)
PUSALP1_SITE_METHOD = local
PUSALP1_LICENSE = Proprietary
PUSALP1_LICENSE_FILES = LICENSE.txt
PUSALP1_REDISTRIBUTE = NO
# Run-time libraries only: libtom and json-c are linked into the binary.
PUSALP1_DEPENDENCIES = alsa-lib i2c-tools

define PUSALP1_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/pusalp1 $(TARGET_DIR)/usr/bin/pusalp1
	mkdir -p $(TARGET_DIR)/usr/share/pusalp1/LP1
	for f in drum1.dat drum2.dat drum3.dat drum4.dat drum5.dat drum6.dat \
		drum7.dat drum8.dat patterns.dat; do \
		$(INSTALL) -m 0644 $(@D)/$$f $(TARGET_DIR)/usr/share/pusalp1/LP1/$$f || exit 1; \
	done
	cp -a $(PUSALP1_PKGDIR)/factory-LP1/. $(TARGET_DIR)/usr/share/pusalp1/LP1/
	echo "$(subst .,_,$(PUSALP1_VERSION))" \
		> $(TARGET_DIR)/usr/share/pusalp1/LP1/pusalp1_version.txt
endef

$(eval $(generic-package))

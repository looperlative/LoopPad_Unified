################################################################################
#
# swh-lv2
#
# Steve Harris's LADSPA plugin collection ported to LV2: reverbs, delays,
# filters, compressors, pitch shift, distortion, ~90 bundles in total.
#
# Plain Makefile, not autotools/meson, so this is a generic-package:
#   - xsltproc (host-libxslt) generates each plugin's C source, manifest.ttl
#     and .ttl from the .xml descriptions at build time.
#   - the mbeq and pitch_scale plugins need single-precision FFTW (fftw3f).
#   - the build stamps the host OS name into the shared object
#     (plugin-Linux.so) and into manifest.ttl via @OS@, and install-really
#     globs for that name, so INSTALL_DIR has to point at the real target dir.
#
################################################################################

SWH_LV2_VERSION = 1.0.16
SWH_LV2_SITE = $(call github,swh,lv2,v$(SWH_LV2_VERSION))
SWH_LV2_LICENSE = GPL-2.0+
SWH_LV2_LICENSE_FILES = COPYING
SWH_LV2_DEPENDENCIES = host-pkgconf host-libxslt lv2 fftw-single

# Upstream's PLUGIN_CFLAGS hardcodes -fstrength-reduce, which GCC dropped years
# ago but still accepts silently, so it needs no special handling. Our CFLAGS
# are appended after it.
define SWH_LV2_BUILD_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) \
		CC="$(TARGET_CC)" \
		CFLAGS="$(TARGET_CFLAGS)" \
		LDFLAGS="$(TARGET_LDFLAGS)"
endef

define SWH_LV2_INSTALL_TARGET_CMDS
	$(TARGET_MAKE_ENV) $(MAKE) -C $(@D) install-system \
		CC="$(TARGET_CC)" \
		CFLAGS="$(TARGET_CFLAGS)" \
		LDFLAGS="$(TARGET_LDFLAGS)" \
		INSTALL_DIR="$(TARGET_DIR)/usr/lib/lv2"
endef

$(eval $(generic-package))

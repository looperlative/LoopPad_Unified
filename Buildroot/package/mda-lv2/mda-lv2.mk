################################################################################
#
# mda-lv2
#
# Paul Kellett's MDA plugin set ported to LV2 by David Robillard. 36 effects
# and instruments: delay, overdrive, dynamics, ambience, combo amp, bandisto,
# leslie, thru-zero flanger, and so on. Small, pure LV2, depends on nothing but
# the LV2 headers, which makes it a good first real plugin set for the chain.
#
# Bundles install to /usr/lib/lv2, alongside the specification bundles and
# example plugins that the lv2 package already puts there.
#
################################################################################

MDA_LV2_VERSION = 1.2.12
MDA_LV2_SITE = https://download.drobilla.net
MDA_LV2_SOURCE = mda-lv2-$(MDA_LV2_VERSION).tar.xz
MDA_LV2_LICENSE = GPL-2.0+
MDA_LV2_LICENSE_FILES = LICENSES/GPL-2.0-or-later.txt
MDA_LV2_DEPENDENCIES = host-pkgconf lv2

MDA_LV2_CONF_OPTS = \
	-Dlv2dir=/usr/lib/lv2 \
	-Dtests=disabled \
	-Dlint=false \
	-Ddev=false

$(eval $(meson-package))

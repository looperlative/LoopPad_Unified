################################################################################
#
# jalv
#
# Minimal LV2 host. Runs one plugin as a JACK client; wire plugins together
# with jack_connect. Useful for evaluating a plugin quickly and as a reference
# implementation to check the in-process serial chain host against.
#
# Pinned to 1.6.8, NOT the current 1.10.0. Newer jalv needs a much newer LV2
# stack than Buildroot 2025.02 ships:
#
#            required by jalv 1.10.0   in Buildroot 2025.02
#   lilv     >= 0.28.0                 0.24.12
#   serd     >= 0.32.2                 0.30.14
#   sord     >= 0.16.16                0.16.12
#   zix      >= 0.8.0                  not packaged at all
#
# 1.6.8 wants lilv >= 0.24.0 / serd >= 0.30.0 / sord >= 0.14.0, which the
# existing stack satisfies. Moving to 1.10.0 would mean packaging zix and
# bumping three libraries that the effects-chain host also links against.
#
################################################################################

JALV_VERSION = 1.6.8
JALV_SITE = https://download.drobilla.net
JALV_SOURCE = jalv-$(JALV_VERSION).tar.xz
JALV_LICENSE = ISC
JALV_LICENSE_FILES = COPYING
JALV_DEPENDENCIES = host-pkgconf jack1 lilv lv2 serd sord sratom

# Headless device: no GUI toolkits, and suil is not packaged in Buildroot
# anyway. portaudio is irrelevant since we drive JACK on the CS4270 card.
JALV_CONF_OPTS = \
	-Djack=enabled \
	-Dgtk2=disabled \
	-Dgtk3=disabled \
	-Dqt5=disabled \
	-Dsuil=disabled \
	-Dportaudio=disabled \
	-Dtests=disabled

$(eval $(meson-package))

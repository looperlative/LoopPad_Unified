################################################################################
#
# jack-example-tools
#
# The command-line JACK tools (jack_lsp, jack_connect, ...). These used to ship
# inside jack1, but were split into their own repository upstream, so jack1
# 0.126.0 has no example-clients directory and Buildroot's jack1 package
# installs only the jackd daemon. This package puts the tools back.
#
# Links against libjack from whichever JACK implementation is selected, so the
# jack1 -> jack2 switch on this branch costs nothing here beyond the dependency
# pick below, and keeping the package means jack_lsp/jack_connect/jack_wait stay
# the same binaries across the switch.
#
################################################################################

JACK_EXAMPLE_TOOLS_VERSION = 4
JACK_EXAMPLE_TOOLS_SITE = $(call github,jackaudio,jack-example-tools,$(JACK_EXAMPLE_TOOLS_VERSION))
JACK_EXAMPLE_TOOLS_LICENSE = GPL-2.0+
JACK_EXAMPLE_TOOLS_LICENSE_FILES = LICENSE
JACK_EXAMPLE_TOOLS_DEPENDENCIES = host-pkgconf alsa-lib

ifeq ($(BR2_PACKAGE_JACK2),y)
JACK_EXAMPLE_TOOLS_DEPENDENCIES += jack2
else
JACK_EXAMPLE_TOOLS_DEPENDENCIES += jack1
endif

# Every optional feature defaults to 'auto', which would silently pull in
# whatever happens to be installed. Pin them off so the build is deterministic
# and the image stays lean:
#   alsa_in_out      needs libsamplerate
#   jack_net         needs libjackserver + netjack
#   jack_netsource   needs opus
#   jack_rec         needs libsndfile
#   readline_support needs readline
#   zalsa            needs zita-alsa-pcmi
# Turn any of these back on by adding the dependency and flipping the option.
JACK_EXAMPLE_TOOLS_CONF_OPTS = \
	-Dalsa_in_out=disabled \
	-Djack_net=disabled \
	-Djack_netsource=disabled \
	-Djack_rec=disabled \
	-Dopus_support=disabled \
	-Dreadline_support=disabled \
	-Dzalsa=disabled

$(eval $(meson-package))

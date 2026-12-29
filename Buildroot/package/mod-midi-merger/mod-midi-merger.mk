################################################################################
#
# mod-midi-merger
#
# Two JACK internal clients, mod-midi-merger.so and mod-midi-broadcaster.so.
# mod-host loads them by name (jack_internal_client_load, src/effects.c) when
# aggregated MIDI is enabled, and unloads them when it is disabled, so they have
# to be internal clients installed where jackd looks - /usr/lib/jack, next to
# mod-host.so. A standalone process of the same name would survive the unload
# and be left orphaned, which is why the standalone binaries this project also
# builds are deliberately not installed.
#
# Upstream is pinned to a commit rather than a release: the project has no tags,
# and CMakeLists.txt still declares 0.1.0 on a tree that has moved well past it.
#
################################################################################

MOD_MIDI_MERGER_VERSION = 2209dbf6259c414384bcdefd7929bab77926d8eb
MOD_MIDI_MERGER_SITE = $(call github,moddevices,mod-midi-merger,$(MOD_MIDI_MERGER_VERSION))
MOD_MIDI_MERGER_LICENSE = ISC
MOD_MIDI_MERGER_LICENSE_FILES = LICENSE
MOD_MIDI_MERGER_DEPENDENCIES = host-pkgconf jack2

# Upstream's CMakeLists.txt hardcodes `set(CMAKE_INSTALL_PREFIX /usr)` after the
# targets are declared, which is late enough that Buildroot's own -DCMAKE_INSTALL_PREFIX
# is overridden rather than honoured. That happens to be the answer we want here,
# but pass it anyway so the intent is on the record and a future upstream that
# drops the line does not silently start installing into /usr/local.
MOD_MIDI_MERGER_CONF_OPTS = -DCMAKE_INSTALL_PREFIX=/usr

$(eval $(cmake-package))

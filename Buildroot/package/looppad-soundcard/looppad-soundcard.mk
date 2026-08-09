################################################################################
#
# looppad-soundcard
#
# Out-of-tree ASoC machine driver (snd-soc-looppad) that binds the CS4270 codec
# to the Raspberry Pi bcm2835-i2s CPU DAI. Built against the configured kernel.
#
################################################################################

LOOPPAD_SOUNDCARD_VERSION = 1.0
LOOPPAD_SOUNDCARD_SITE = $(BR2_EXTERNAL_LOOPPAD_JACK_PATH)/package/looppad-soundcard/src
LOOPPAD_SOUNDCARD_SITE_METHOD = local
LOOPPAD_SOUNDCARD_LICENSE = GPL-2.0
LOOPPAD_SOUNDCARD_LICENSE_FILES =

$(eval $(kernel-module))
$(eval $(generic-package))

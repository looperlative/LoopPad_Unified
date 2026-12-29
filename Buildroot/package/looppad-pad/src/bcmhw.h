/*
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This header file is part of padd, which is licensed under LGPL-2.1 or later.
 *
 * Minimal stand-in for pusalp1's bcmhw.h.
 *
 * pad_led.c is copied from pusalp1, where it pulls in
 * that project's full Broadcom register header for exactly two calls: the
 * GPIO 27 pulse that resets the two LED-driver chips. That header also carries
 * the I2S clock manager, the PCM block and the system timer, none of which
 * belong in this image -- audio here goes through ALSA and JACK, and a second
 * mapping of the PCM registers is a good way to fight the kernel over the
 * sound card.
 *
 * So: declare the two functions pad_led.c actually references, and nothing
 * else. Keeping the names identical is what lets pad_led.c stay byte-identical
 * to the upstream file, which matters more than the naming being pretty --
 * fixes made there should apply here with a plain copy.
 *
 * Implementation is in pad_gpio.c.
 */

#ifndef __bcmhw_h__
#define __bcmhw_h__

#define GPIO_FUNC_INPUT		0x0
#define GPIO_FUNC_OUTPUT	0x1

/* Set the function select field for a GPIO (input, output, alt0-5). */
void bcmhw_gpio_select(int gpio, int function);

/* Drive a GPIO configured as an output high (on != 0) or low. */
void bcmhw_gpio_set(int gpio, int on);

#endif /* __bcmhw_h__ */

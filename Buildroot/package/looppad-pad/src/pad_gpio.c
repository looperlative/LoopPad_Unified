/*
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This header file is part of padd, which is licensed under LGPL-2.1 or later.
 *
 * GPIO access for the pad's LED-driver reset line (GPIO 27).
 *
 * This replaces pusalp1's bcmhw.c, which maps four peripheral windows and
 * detects the Pi model at runtime. We need one register page on one board, so
 * this maps the GPIO block and stops there.
 *
 * Why /dev/mem and not the gpio chardev: the kernel fragment for this image
 * sets CONFIG_GPIO_CDEV=n and CONFIG_GPIO_SYSFS=n (board/looppad_jack/
 * kernel.fragment.in), on the reasoning that the only GPIO consumer was the
 * codec reset, which the cs4270 driver takes via in-kernel gpiod. Turning the
 * chardev back on for a single reset pulse would grow the kernel and give
 * userspace a general-purpose GPIO interface this appliance has no other use
 * for. /dev/mem is already available (CONFIG_DEVMEM=y, and CONFIG_STRICT_DEVMEM
 * is deliberately unset), and the access is one pin, twice, at startup.
 *
 * GPIO 27 is unclaimed: the only pin the device tree binds is GPIO 17, the
 * codec reset (board/looppad_jack/overlays/looppad-cs4270-overlay.dts).
 */

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>

#include "bcmhw.h"

/*
 * BCM2711 (Pi 4) peripheral base. pusalp1 keeps a table indexed by Pi model
 * because the same binary runs on Zero/3/4/5; this image is built for one
 * board, so the constant is the honest thing to write. If this ever has to run
 * on other Pi hardware, that table is the thing to bring across, not a guess.
 */
#define BCM2711_PERI_BASE	0xfe000000UL
#define GPIO_BASE		(BCM2711_PERI_BASE + 0x200000)
#define GPIO_LEN		4096

#define GPFSEL0			0x00
#define GPSET0			0x1c
#define GPCLR0			0x28

static volatile unsigned int *gpio_base;

/*
 * Mapped on first use rather than from an explicit init call, because
 * pad_led_init() calls straight into bcmhw_gpio_select() without one -- that is
 * how the upstream file is written, and changing it would fork pad_led.c.
 */
static int gpio_map(void)
{
    if (gpio_base != NULL)
	return 0;

    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0)
    {
	perror("pad_gpio: open /dev/mem");
	return -1;
    }

    void *p = mmap(NULL, GPIO_LEN, PROT_READ | PROT_WRITE, MAP_SHARED,
		   fd, (off_t) GPIO_BASE);
    close(fd);

    if (p == MAP_FAILED)
    {
	perror("pad_gpio: mmap gpio");
	return -1;
    }

    gpio_base = p;
    return 0;
}

void bcmhw_gpio_select(int gpio, int function)
{
    if (gpio < 0 || gpio > 53 || function < 0 || function > 7)
	return;

    if (gpio_map() < 0)
	return;

    /* Ten pins per GPFSEL register, three bits each. */
    int bank = gpio / 10;
    int shift = (gpio % 10) * 3;

    unsigned int reg = gpio_base[(GPFSEL0 / 4) + bank];
    reg &= ~(7u << shift);
    reg |= ((unsigned int) function) << shift;
    gpio_base[(GPFSEL0 / 4) + bank] = reg;
}

void bcmhw_gpio_set(int gpio, int on)
{
    /*
     * Only bank 0 (GPIO 0-31) is handled, matching pusalp1. GPIO 27 is the only
     * caller and the pad hardware has no pins above 31.
     */
    if (gpio < 0 || gpio > 31)
	return;

    if (gpio_map() < 0)
	return;

    /* Set and clear are separate write-1-to-act registers; no read needed. */
    if (on)
	gpio_base[GPSET0 / 4] = 1u << gpio;
    else
	gpio_base[GPCLR0 / 4] = 1u << gpio;
}

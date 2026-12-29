/*
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This file is part of padd, which is licensed under LGPL-2.1 or later.
 *
 * looppad-bootkeys: which mode, if any, the pad buttons held at power-on ask
 * for. Run once by S06boardvariant, before padd or pusalp1 own the pad.
 *
 *   lower-left  held alone  ->  prints "pusa"
 *   lower-right held alone  ->  prints "jack"
 *   anything else           ->  prints nothing
 *
 * Positions are at the standard pad rotation, the same convention pusalp1
 * uses for its own boot-time button (upper-left: load the factory config),
 * which is why upper-left is not one of these. The rotation setting is not
 * consulted: it lives in each application's own config, and neither has run.
 *
 * Two different buttons, one per mode, rather than one button that toggles:
 * setting a mode is idempotent, so a button still held when the mode-change
 * reboot comes back up asks for the mode the unit is already in, and S06 sees
 * nothing to change. A toggle would reboot for as long as the button was held.
 *
 * The choice has to be unambiguous to count: exactly one of the two buttons,
 * nothing else on the pad, and the same on two reads 100 ms apart. A failed
 * I2C read reports its row as untouched (pad_read_init_buttons), so a
 * disturbed bus cannot select anything either.
 *
 * When a mode is selected the button lights (green for pusa, blue for jack)
 * for about a second, so the player knows it was seen and can let go.
 *
 * Exit status is 0 whether or not a button was held; 1 if the pad could not
 * be initialised (no pad, or not an LP1), which S06 treats the same as no
 * button.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "pad_led.h"

/*
 * Pad positions at the standard rotation. pad_led's "virtual (col,row)" puts
 * the row from the top FIRST and the column from the left second - so
 * upper-right is (0,3), not (3,0) - and pad_read_init_buttons() reports
 * physical bit (p_row + p_col * 4) with p_row = 3 - first (top), p_col = 3 -
 * second (left) (pad_led.c, translate_virtual_to_physical). Checked on a unit: upper-left is
 * bit 15 (pusalp1's factory-config button), upper-right bit 3, lower-right
 * bit 0; lower-left is bit 12.
 */
#define POS_BIT(top, left)  (1u << ((3 - (top)) + (3 - (left)) * 4))

#define LL_TOP   3      /* lower-left:  pusa */
#define LL_LEFT  0
#define LR_TOP   3      /* lower-right: jack */
#define LR_LEFT  3

#define BTN_LOWER_LEFT      POS_BIT(LL_TOP, LL_LEFT)
#define BTN_LOWER_RIGHT     POS_BIT(LR_TOP, LR_LEFT)

_Static_assert(POS_BIT(0, 0) == (1u << 15), "upper-left is bit 15");
_Static_assert(POS_BIT(0, 3) == (1u << 3),  "upper-right is bit 3");
_Static_assert(BTN_LOWER_RIGHT == (1u << 0), "lower-right is bit 0");
_Static_assert(BTN_LOWER_LEFT == (1u << 12), "lower-left is bit 12");

static void sleep_ms(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static void show(int top, int left, int g, int b)
{
    if (pad_led_start() != 0)
        return;

    /* pad_led's (col,row) is (row from top, column from left); see above */
    pad_led_set_color(top, left, 0, g, b, 0);
    sleep_ms(1200);

    /* Leave the pad dark: once the strobing thread stops, whatever column it
     * last drove would otherwise stay lit until padd or pusalp1 reset it. */
    pad_led_set_color(top, left, 0, 0, 0, 0);
    sleep_ms(50);
}

int main(int argc, char **argv)
{
    int quiet_leds = (argc > 1 && strcmp(argv[1], "--no-leds") == 0);

    if (pad_led_init() != 0)
        return 1;

    /* pad_led_init() has just pulsed the expanders' reset; give them a moment
     * before the first scan. */
    sleep_ms(20);

    uint32_t a = pad_read_init_buttons();
    sleep_ms(100);
    uint32_t b = pad_read_init_buttons();

    const char *mode = NULL;
    int top = 0, left = 0, g = 0, bl = 0;

    if (a == b)
    {
        if (a == BTN_LOWER_LEFT)
        {
            mode = "pusa";
            top = LL_TOP; left = LL_LEFT; g = 2;
        }
        else if (a == BTN_LOWER_RIGHT)
        {
            mode = "jack";
            top = LR_TOP; left = LR_LEFT; bl = 2;
        }
    }

    if (a || b)
        fprintf(stderr, "looppad-bootkeys: held 0x%04x / 0x%04x -> %s\n",
                (unsigned) a, (unsigned) b, mode ? mode : "nothing");

    if (mode)
    {
        printf("%s\n", mode);
        fflush(stdout);
        if (!quiet_leds)
            show(top, left, g, bl);
    }

    pad_led_cleanup();
    return 0;
}

/*
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This header file is part of padd, which is licensed under LGPL-2.1 or later.
 *
 * 4x4 button/LED pad driver for the Looperlative LP1 front panel.
 *
 * COPIED from pusalp1. Same author, same hardware. Keep it that way as far as
 * possible: this file is the load-bearing, field-proven part of the pad, and
 * diverging it means fixes stop flowing between the products in either
 * direction. The local addition is bcmhw.h/pad_gpio.c, a two-function stand-in
 * for pusalp1's Broadcom register layer -- deliberately named to match so this
 * file needs no edits for it.
 *
 * ONE DELIBERATE DIVERGENCE, and it is the reason this header no longer says
 * "verbatim": the LED thread's SCHED_FIFO priority, PAD_LED_THREAD_PRIO below,
 * is 40 here where the other copies use sched_get_priority_max(), 99. That is a
 * property of this image, not of the hardware. Here the pad shares a machine
 * with jackd and mod-host, and this image no longer isolates a CPU for them
 * (see board/looppad_jack/kernel.fragment.in), so a 1 kHz thread at 99 would
 * preempt the audio graph on whatever core it landed on. On the other products
 * the pad IS the application and there is nothing above it to protect.
 *
 * The divergence is one #define and the assignment that uses it. Keep it that
 * small, and when merging from pusalp1 take everything else and reapply this.
 *
 * Hardware, for anyone reading this without the other tree to hand:
 *   - Two LED-driver/expander chips on /dev/i2c-1 at 0x20 and 0x24.
 *   - GPIO 27 resets both of them (pulsed low in pad_led_init).
 *   - The 4x4 grid is not individually addressable. A thread strobes one
 *     column per millisecond, ~8 ms for a full refresh, and the button rows are
 *     scanned inside the same loop. Brightness is duty cycle: level 1 lights on
 *     alternate passes, level 2 on every pass.
 *   - Buttons are active low, with a 2-pass debounce on release.
 *
 * Callbacks fire ON THE LED THREAD, which runs SCHED_FIFO. Handlers must not
 * block, allocate or take a lock that anything slow holds. padd.c pushes the
 * event down a pipe and returns.
 */

#include <stdlib.h>
#include <stdint.h>
#include <unistd.h>
#include <stdio.h>
#include <time.h>
#include <fcntl.h>
#include <memory.h>
#include <sys/ioctl.h>
#include <linux/i2c.h>
#include <linux/i2c-dev.h>
#include <i2c/smbus.h>
#include <sys/types.h>
#include <pthread.h>
#include <sched.h>
#include <errno.h>
#include "pad_led.h"
#include "bcmhw.h"

/*
 * SCHED_FIFO priority for the LED/button thread.  See the long note at
 * pad_led_start() for why this is not the maximum, and the divergence note in
 * the file header for why that makes this file no longer a verbatim copy.
 */
#define PAD_LED_THREAD_PRIO 40

// Thread control
static volatile int thread_running = 0;
static pthread_t led_thread_id;
static int is_initialized = 0;

// LED and button hardware
static int leddrv1 = -1;
static int leddrv2 = -1;

// LED color maps
static int redmap[4][4] = {{0}};
static int greenmap[4][4] = {{0}};
static int bluemap[4][4] = {{0}};
static int blinkmap[4][4] = {{0}}; // Track which LEDs should blink

// Rotation state
static int current_rotation = PAD_ROTATION_0; // Default to 0 degrees rotation

// Button state tracking
/*
 * Failed button reads.  Written by the LED thread, polled by the control
 * thread.  Silent I2C failures are what made the phantom press bug invisible,
 * so they are counted and reported.
 */
static volatile unsigned int pad_i2c_errors = 0;

static int btnrow = 0;
static int lastbtnrow = -1;
/* Active low: 0x0f is "nothing held".  Starting from 0 would read as all four
 * buttons of row 0 held, and the first scan would report four releases of
 * buttons nobody pressed. */
static unsigned char lastcdata = 0x0f;
static int keyreleasecnt = 0;

/*
 * Buttons already held when the pad was taken over, by physical bit
 * (row + col * 4), as pad_read_init_buttons() reports them.  Their presses and
 * releases are swallowed until each has been let go once: someone holding a
 * button through boot to select a boot mode is still holding it when the scan
 * starts, and must not have that read as a press (or its release as one).
 * Kept physical, not virtual, because the rotation is set later and can
 * change.  Set before pad_led_start(), then touched only by the LED thread.
 */
static uint32_t held_until_released = 0;

// Button callback
static pad_button_callback global_button_callback = NULL;
static pad_button_callback button_handlers[4][4] = {{NULL}};

// Forward declarations
static void scan_buttons(void);
static void *led_thread(void *arg);
static void translate_virtual_to_physical(int v_col, int v_row, int *p_col, int *p_row);
static void translate_physical_to_virtual(int p_col, int p_row, int *v_col, int *v_row);

/**
 * @brief Initialize the LED and button system
 * @return 0 on success, negative value on error
 */
/**
 * @brief Translate virtual coordinates to physical coordinates based on current rotation
 * @param v_col Virtual column (0-3)
 * @param v_row Virtual row (0-3)
 * @param p_col Pointer to store physical column
 * @param p_row Pointer to store physical row
 */
static void translate_virtual_to_physical(int v_col, int v_row, int *p_col, int *p_row) {
    // For 0 degree rotation, the translation is as follows:
    // (0,0) -> (3,3), (0,1) -> (2,3), (0,2) -> (1,3), (0,3) -> (0,3), (1,0) -> (3,2), etc.

    switch (current_rotation) {
        case PAD_ROTATION_0: // 0 degrees
            *p_col = 3 - v_row;
            *p_row = 3 - v_col;
            break;

        case PAD_ROTATION_90: // 90 degrees clockwise
            *p_col = v_col;
            *p_row = 3 - v_row;
            break;

        case PAD_ROTATION_180: // 180 degrees
            *p_col = v_row;
            *p_row = v_col;
            break;

        case PAD_ROTATION_270: // 270 degrees clockwise
            *p_col = 3 - v_col;
            *p_row = v_row;
            break;

        default: // Default to 0 degrees if invalid rotation
            *p_col = 3 - v_row;
            *p_row = 3 - v_col;
            break;
    }
}

/**
 * @brief Translate physical coordinates to virtual coordinates based on current rotation
 * @param p_col Physical column (0-3)
 * @param p_row Physical row (0-3)
 * @param v_col Pointer to store virtual column
 * @param v_row Pointer to store virtual row
 */
static void translate_physical_to_virtual(int p_col, int p_row, int *v_col, int *v_row) {
    switch (current_rotation) {
        case PAD_ROTATION_0: // 0 degrees
            *v_col = 3 - p_row;
            *v_row = 3 - p_col;
            break;

        case PAD_ROTATION_90: // 90 degrees clockwise
            *v_col = p_col;
            *v_row = 3 - p_row;
            break;

        case PAD_ROTATION_180: // 180 degrees
            *v_col = p_row;
            *v_row = p_col;
            break;

        case PAD_ROTATION_270: // 270 degrees clockwise
            *v_col = 3 - p_col;
            *v_row = p_row;
            break;

        default: // Default to 0 degrees if invalid rotation
            *v_col = 3 - p_row;
            *v_row = 3 - p_col;
            break;
    }
}

/**
 * @brief Set the rotation angle for coordinate translation
 * @param rotation Rotation angle (0, 90, 180, or 270 degrees)
 * @return 0 on success, negative value on error
 */
int pad_set_rotation(int rotation) {
    // Validate rotation value
    if (rotation != PAD_ROTATION_0 && rotation != PAD_ROTATION_90 &&
        rotation != PAD_ROTATION_180 && rotation != PAD_ROTATION_270) {
        return -1;  // Invalid rotation value
    }

    // If rotation is changing and system is initialized, update LED states
    if (is_initialized && rotation != current_rotation) {
        // Store current LED states in temporary arrays
        int temp_redmap[4][4];
        int temp_greenmap[4][4];
        int temp_bluemap[4][4];
        int temp_blinkmap[4][4];

        // Create copy of current state - these are in physical coordinates
        memcpy(temp_redmap, redmap, sizeof(redmap));
        memcpy(temp_greenmap, greenmap, sizeof(greenmap));
        memcpy(temp_bluemap, bluemap, sizeof(bluemap));
        memcpy(temp_blinkmap, blinkmap, sizeof(blinkmap));

        // Clear current maps
        memset(redmap, 0, sizeof(redmap));
        memset(greenmap, 0, sizeof(greenmap));
        memset(bluemap, 0, sizeof(bluemap));
        memset(blinkmap, 0, sizeof(blinkmap));

        // Save old rotation
        int old_rotation = current_rotation;

        // Set new rotation
        current_rotation = rotation;

        // Transfer LED state with adjusted coordinates
        for (int p_col = 0; p_col < 4; p_col++) {
            for (int p_row = 0; p_row < 4; p_row++) {
                // Skip if this LED is off
                if (temp_redmap[p_col][p_row] == 0 &&
                    temp_greenmap[p_col][p_row] == 0 &&
                    temp_bluemap[p_col][p_row] == 0) {
                    continue;
                }

                // Get virtual coordinates based on old rotation
                int v_col, v_row;
                // Temporarily set rotation back to get correct virtual coords
                current_rotation = old_rotation;
                translate_physical_to_virtual(p_col, p_row, &v_col, &v_row);

                // Set rotation back to new value
                current_rotation = rotation;

                // Now translate those virtual coordinates to new physical coordinates
                int new_p_col, new_p_row;
                translate_virtual_to_physical(v_col, v_row, &new_p_col, &new_p_row);

                // Update the LED state in new location
                redmap[new_p_col][new_p_row] = temp_redmap[p_col][p_row];
                greenmap[new_p_col][new_p_row] = temp_greenmap[p_col][p_row];
                bluemap[new_p_col][new_p_row] = temp_bluemap[p_col][p_row];
                blinkmap[new_p_col][new_p_row] = temp_blinkmap[p_col][p_row];
            }
        }
    } else {
        // Just update rotation if not initialized or no change
        current_rotation = rotation;
    }

    return 0;
}

/**
 * @brief Get the current rotation angle
 * @return Current rotation angle (0, 90, 180, or 270 degrees)
 */
int pad_get_rotation(void) {
    return current_rotation;
}

int pad_led_init(void) {
    if (is_initialized) {
        return 0;  // Already initialized
    }

    // Reset LED driver ICs.
    bcmhw_gpio_select(27, GPIO_FUNC_OUTPUT);
    bcmhw_gpio_set(27, 0);
    struct timespec ts = {0, 100 * 1000};
    nanosleep(&ts, NULL);
    bcmhw_gpio_set(27, 1);
    nanosleep(&ts, NULL);

    // Open I2C devices
    leddrv1 = open("/dev/i2c-1", O_RDWR);
    if (leddrv1 < 0) {
        fprintf(stderr, "Failed to open I2C device\n");
        return -1;
    }

    if (ioctl(leddrv1, I2C_SLAVE, 0x20) < 0) {
        fprintf(stderr, "Failed to ioctl I2C device\n");
        close(leddrv1);
        leddrv1 = -1;
        return -2;
    }

    leddrv2 = open("/dev/i2c-1", O_RDWR);
    if (leddrv2 < 0) {
        fprintf(stderr, "Failed to open I2C device\n");
        close(leddrv1);
        leddrv1 = -1;
        return -3;
    }

    if (ioctl(leddrv2, I2C_SLAVE, 0x24) < 0) {
        fprintf(stderr, "Failed to ioctl I2C device\n");
        close(leddrv1);
        close(leddrv2);
        leddrv1 = -1;
        leddrv2 = -1;
        return -4;
    }

    // Configure LED driver
    if (i2c_smbus_write_byte_data(leddrv1, 0x00, 0x00) < 0) {
        fprintf(stderr, "Failed to write to LED device\n");
        close(leddrv1);
        close(leddrv2);
        leddrv1 = -1;
        leddrv2 = -1;
        return -5;
    }

    i2c_smbus_write_byte_data(leddrv1, 0x01, 0x0f);
    i2c_smbus_write_byte_data(leddrv2, 0x00, 0x00);
    i2c_smbus_write_byte_data(leddrv2, 0x01, 0x00);

    i2c_smbus_write_byte_data(leddrv1, 0x14, 0xff);
    i2c_smbus_write_byte_data(leddrv2, 0x15, 0xff);

    // Initialize all LEDs to off state
    for (int col = 0; col < 4; col++) {
        for (int row = 0; row < 4; row++) {
            redmap[col][row] = 0;
            greenmap[col][row] = 0;
            bluemap[col][row] = 0;
            blinkmap[col][row] = 0;
        }
    }

    is_initialized = 1;
    return 0;
}

/**
 * @brief Clean up resources and stop the LED thread
 */
void pad_led_cleanup(void) {
    if (!is_initialized) {
        return;
    }

    // Stop the thread if it's running
    pad_led_stop();

    // Close I2C devices
    if (leddrv1 >= 0) {
        close(leddrv1);
        leddrv1 = -1;
    }

    if (leddrv2 >= 0) {
        close(leddrv2);
        leddrv2 = -1;
    }

    is_initialized = 0;
    current_rotation = PAD_ROTATION_0; // Reset rotation to default
}

/**
 * @brief Start the LED control thread
 * @return 0 on success, negative value on error
 */
int pad_led_start(void) {
    if (!is_initialized) {
        return -1;  // Not initialized
    }

    if (thread_running) {
        return 0;  // Already running
    }

    // Set up thread attributes for high priority
    pthread_attr_t attr;
    struct sched_param param;
    int ret;

    // Initialize thread attributes
    ret = pthread_attr_init(&attr);
    if (ret != 0) {
        fprintf(stderr, "Failed to initialize thread attributes: %s\n", strerror(ret));
        return -2;
    }

    // Set scheduling policy to SCHED_FIFO (real-time)
    ret = pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    if (ret != 0) {
        fprintf(stderr, "Failed to set scheduling policy: %s\n", strerror(ret));
        pthread_attr_destroy(&attr);
        return -3;
    }

    // Set thread to explicitly inherit scheduling attributes
    ret = pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    if (ret != 0) {
        fprintf(stderr, "Failed to set inherit sched: %s\n", strerror(ret));
        pthread_attr_destroy(&attr);
        return -4;
    }

    /*
     * BELOW THE AUDIO GRAPH ON PURPOSE. This used to be
     * sched_get_priority_max(SCHED_FIFO), i.e. 99, which outranked jackd at
     * FIFO 70 and mod-host with it. That was survivable only for as long as
     * cmdline.txt isolated CPU 3 and padd kept itself off it; with the
     * isolation dropped this thread can land on the same core as the audio
     * graph, and a 1 kHz timer at priority 99 doing I2C would preempt the
     * looper every period it felt like.
     *
     * PAD_LED_THREAD_PRIO sits under jackd's 70 so audio always wins, and
     * under the PREEMPT_RT default of 50 for threaded IRQs so the interrupts
     * this thread's own I2C traffic depends on are not held off by it either.
     * It stays SCHED_FIFO rather than dropping to SCHED_OTHER because the
     * refresh still wants to be regular; it just must not be regular at the
     * expense of the audio.
     */
    param.sched_priority = PAD_LED_THREAD_PRIO;

    ret = pthread_attr_setschedparam(&attr, &param);
    if (ret != 0) {
        fprintf(stderr, "Failed to set thread priority: %s\n", strerror(ret));
        pthread_attr_destroy(&attr);
        return -6;
    }

    // Set thread running flag
    thread_running = 1;

    // Create the thread
    ret = pthread_create(&led_thread_id, &attr, led_thread, NULL);
    if (ret != 0) {
        fprintf(stderr, "Failed to create thread: %s\n", strerror(ret));
        thread_running = 0;
        pthread_attr_destroy(&attr);
        return -7;
    }

    // Clean up thread attributes
    pthread_attr_destroy(&attr);

    return 0;
}

/**
 * @brief Stop the LED control thread
 */
void pad_led_stop(void) {
    if (thread_running) {
        thread_running = 0;
        pthread_join(led_thread_id, NULL);
    }
}

/**
 * @brief Set the color of a specific LED
 * @param col Column (0-3) - Virtual column
 * @param row Row (0-3) - Virtual row
 * @param red Red intensity (0=off, 1=dim, 2=bright)
 * @param green Green intensity (0=off, 1=dim, 2=bright)
 * @param blue Blue intensity (0=off, 1=dim, 2=bright)
 * @param blink If non-zero, the LED will blink at a rate of 2Hz
 * @return 0 on success, negative value on error
 */
int pad_led_set_color(int col, int row, int red, int green, int blue, int blink) {
    if (!is_initialized) {
        return -1;  // Not initialized
    }

    if (col < 0 || col > 3 || row < 0 || row > 3) {
        return -2;  // Invalid coordinates
    }

    // Validate intensity levels
    if (red < 0 || red > 2 || green < 0 || green > 2 || blue < 0 || blue > 2) {
        return -3;  // Invalid intensity values
    }

    // Translate virtual coordinates to physical coordinates
    int p_col, p_row;
    translate_virtual_to_physical(col, row, &p_col, &p_row);

    // Update the color maps with physical coordinates
    redmap[p_col][p_row] = red;
    greenmap[p_col][p_row] = green;
    bluemap[p_col][p_row] = blue;
    blinkmap[p_col][p_row] = blink;

    return 0;
}

/**
 * @brief Set custom button callback
 * @param callback Function to call when button event occurs
 * @return 0 on success, negative value on error
 */
int pad_set_button_callback(pad_button_callback callback) {
    if (!is_initialized) {
        return -1;  // Not initialized
    }

    global_button_callback = callback;
    return 0;
}

/**
 * @brief Register a function to be called when a specific button is pressed
 * @param col Column (0-3) - Virtual column
 * @param row Row (0-3) - Virtual row
 * @param callback Function to call when button event occurs
 * @return 0 on success, negative value on error
 */
int pad_register_button_handler(int col, int row, pad_button_callback callback) {
    if (!is_initialized) {
        return -1;  // Not initialized
    }

    if (col < 0 || col > 3 || row < 0 || row > 3) {
        return -2;  // Invalid coordinates
    }

    // Translate virtual coordinates to physical coordinates
    int p_col, p_row;
    translate_virtual_to_physical(col, row, &p_col, &p_row);

    // Store handler using physical coordinates
    button_handlers[p_col][p_row] = callback;
    return 0;
}

/**
 * @brief Synchronously scan all button rows and return bitmask of pressed buttons.
 *        Must be called after pad_led_init() and before pad_led_start().
 *        Returns raw physical coordinates: bit = physical_row + physical_col * 4.
 *        No rotation translation is applied.
 */
unsigned int pad_led_get_i2c_errors(void)
{
    return pad_i2c_errors;
}

int pad_ignore_until_released(uint32_t physical_mask)
{
    if (thread_running)
        return -1;  // Only before pad_led_start(): the LED thread owns it after

    held_until_released = physical_mask & 0xffff;
    return 0;
}

uint32_t pad_read_init_buttons(void)
{
    if (!is_initialized)
        return 0;

    uint32_t pressed = 0;

    for (int row = 0; row < 4; row++)
    {
        unsigned char b = ~(0x10 << row);
        i2c_smbus_write_byte_data(leddrv1, 0x15, b);

        struct timespec ts = {0, 1000 * 1000};
        nanosleep(&ts, NULL);

        /*
         * Negative on error, and must not be truncated into the bitmask -- see
         * the note in scan_buttons().  A phantom press here is worse than one
         * during normal scanning, because held buttons at startup select boot
         * behaviour.  Report the row as untouched rather than guess.
         */
        int rv = i2c_smbus_read_byte_data(leddrv1, 0x13);

        if (rv < 0)
        {
            pad_i2c_errors++;
            continue;
        }

        unsigned char cdata = (unsigned char) rv & 0x0f;

        for (int col = 0; col < 4; col++)
        {
            if (!(cdata & (1 << col)))
                pressed |= (1u << (row + col * 4));
        }
    }

    return pressed;
}

/**
 * @brief Scan buttons and process button events
 */
static void scan_buttons(void) {
    if (btnrow != lastbtnrow) {
        unsigned char b = ~(0x10 << btnrow);
        i2c_smbus_write_byte_data(leddrv1, 0x15, b);
        lastbtnrow = btnrow;
    }

    /*
     * i2c_smbus_read_byte_data() returns __s32 and is negative on error.  It
     * must not be truncated into the button bitmask: buttons are active low, so
     * an error code whose low nibble is not 0xf reads as one or more buttons
     * held down.  -EREMOTEIO (-121) becomes 0x07, one phantom press;
     * -ETIMEDOUT (-110) becomes 0x02, three of them.  Plugging a USB device
     * into the machine dips the rail enough to make the bus NACK, which is
     * exactly how this showed up -- phantom pad presses on hotplug.
     *
     * There is no valid reading to act on here, so abandon the cycle without
     * touching lastcdata, keyreleasecnt or btnrow.  The same row is retried on
     * the next pass, one scan cycle later.
     */
    int rv = i2c_smbus_read_byte_data(leddrv1, 0x13);

    if (rv < 0) {
        pad_i2c_errors++;
        return;
    }

    unsigned char cdata = (unsigned char) rv;
    cdata &= 0x0f;
    if (cdata != lastcdata) {
        if (cdata == 0x0f) {
            keyreleasecnt++;
            if (keyreleasecnt >= 2) {
                // Notify callbacks about button release before changing row
                if (lastcdata != 0x0f) {
                    for (int col = 0; col < 4; col++) {
                        if (!(lastcdata & (1 << col))) {
                            uint32_t bit = 1u << (btnrow + col * 4);

                            // Held since startup: this is its first release,
                            // and it is live from now on, but this is not news.
                            if (held_until_released & bit) {
                                held_until_released &= ~bit;
                                continue;
                            }

                            // Button released at physical [col, btnrow]
                            // Need to translate to virtual coordinates for callbacks
                            int v_col, v_row;
                            translate_physical_to_virtual(col, btnrow, &v_col, &v_row);

                            // Call specific handler if registered
                            if (button_handlers[col][btnrow]) {
                                button_handlers[col][btnrow](v_col, v_row, 0);
                            }

                            // Call global handler if registered
                            if (global_button_callback) {
                                global_button_callback(v_col, v_row, 0);
                            }
                        }
                    }
                }

                lastcdata = cdata;
                keyreleasecnt = 0;

                // Move to next row
                btnrow++;
                btnrow &= 0x03;
            }
        } else {
            lastcdata = cdata;
            keyreleasecnt = 0;

            // Button pressed - notify callbacks
            for (int col = 0; col < 4; col++) {
                if (!(cdata & (1 << col))) {
                    // Still held since startup: not a press
                    if (held_until_released & (1u << (btnrow + col * 4)))
                        continue;

                    // Button pressed at physical [col, btnrow]
                    // Need to translate to virtual coordinates for callbacks
                    int v_col, v_row;
                    translate_physical_to_virtual(col, btnrow, &v_col, &v_row);

                    // Call specific handler if registered (using physical coordinates for lookup)
                    if (button_handlers[col][btnrow]) {
                        button_handlers[col][btnrow](v_col, v_row, 1);
                    }

                    // Call global handler if registered (using virtual coordinates)
                    if (global_button_callback) {
                        global_button_callback(v_col, v_row, 1);
                    }
                }
            }
        }
    } else if (cdata == 0x0f) {
        btnrow++;
        btnrow &= 0x03;
    }
}

/**
 * @brief LED control thread function
 */
static void *led_thread(void *arg) {
    int cycle = 0;
    int blink_counter = 0;
    int blink_state = 1; // Start with LEDs on

    while (thread_running) {
        cycle++;
        cycle &= 0x1;

        // Manage blinking at 2Hz (2 times per second)
        // We execute the loop at roughly 2ms * 4 columns = 8ms per full cycle
        // So we need to toggle every ~63 cycles to get 2Hz (500ms / 8ms)
        blink_counter++;
        if (blink_counter >= 63) {
            blink_counter = 0;
            blink_state = !blink_state;
        }

        for (int col = 0; col < 4; col++) {
            int cred[4];
            int cgreen[4];
            int cblue[4];

            for (int row = 0; row < 4; row++) {
                cred[row] = 0;
                cgreen[row] = 0;
                cblue[row] = 0;

                // Handle intensity levels for each color
                // 0 = off, 1 = dim (flicker based on cycle), 2 = bright (always on)
                // If LED is in blink mode and blink_state is off, all colors are off
                if (blinkmap[col][row] && !blink_state) {
                    // LED is in blinking mode and currently in the off state
                    cred[row] = 0;
                    cgreen[row] = 0;
                    cblue[row] = 0;
                } else {
                    // Normal operation - either not blinking or in the on state
                    switch (redmap[col][row]) {
                        case 0: // Off
                            cred[row] = 0;
                            break;
                        case 1: // Dim - flicker based on cycle
                            cred[row] = (cycle & 0x1) ? 0 : 1;
                            break;
                        case 2: // Bright - always on
                            cred[row] = 1;
                            break;
                    }

                    switch (greenmap[col][row]) {
                        case 0: // Off
                            cgreen[row] = 0;
                            break;
                        case 1: // Dim - flicker based on cycle
                            cgreen[row] = (cycle & 0x1) ? 0 : 1;
                            break;
                        case 2: // Bright - always on
                            cgreen[row] = 1;
                            break;
                    }

                    switch (bluemap[col][row]) {
                        case 0: // Off
                            cblue[row] = 0;
                            break;
                        case 1: // Dim - flicker based on cycle
                            cblue[row] = (cycle & 0x1) ? 0 : 1;
                            break;
                        case 2: // Bright - always on
                            cblue[row] = 1;
                            break;
                    }
                }
            }

            unsigned char b0 = (~(1 << col) & 0x0f);
            unsigned char b1 = 0;

            b0 |= ((cred[0] ? 0x10 : 0) |
                  (cgreen[0] ? 0x20 : 0) |
                  (cblue[0] ? 0x40 : 0) |
                  (cred[1] ? 0x80 : 0));

            b1 |= ((cgreen[1] ? 0x01 : 0) |
                  (cblue[1] ? 0x02 : 0) |
                  (cred[2] ? 0x04 : 0) |
                  (cgreen[2] ? 0x08 : 0) |
                  (cblue[2] ? 0x10 : 0) |
                  (cred[3] ? 0x20 : 0) |
                  (cgreen[3] ? 0x40 : 0) |
                  (cblue[3] ? 0x80 : 0));

            i2c_smbus_write_byte_data(leddrv1, 0x14, b0);
            i2c_smbus_write_byte_data(leddrv2, 0x15, b1);

            // Scan buttons
            scan_buttons();

            struct timespec ts_ms = {0, 1000 * 1000};
            nanosleep(&ts_ms, NULL);

            i2c_smbus_write_byte_data(leddrv1, 0x14, 0x0f);
            i2c_smbus_write_byte_data(leddrv2, 0x15, 0x00);
        }
    }

    return NULL;
}

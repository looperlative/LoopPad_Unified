/*
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This header file is part of padd, which is licensed under LGPL-2.1 or later.
 *
 * Copied verbatim from pusalp1. See the note at the top of pad_led.c before editing either file.
 */

#ifndef PAD_LED_H
#define PAD_LED_H

// Rotation angles - clockwise rotations
#define PAD_ROTATION_0    0
#define PAD_ROTATION_90   1
#define PAD_ROTATION_180  2
#define PAD_ROTATION_270  3

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize the LED and button system
 * @return 0 on success, negative value on error
 */
int pad_led_init(void);

/**
 * @brief Clean up resources and stop the LED thread
 */
void pad_led_cleanup(void);

/**
 * @brief Start the LED control thread
 * @return 0 on success, negative value on error
 */
int pad_led_start(void);

/**
 * @brief Stop the LED control thread
 */
void pad_led_stop(void);

/**
 * @brief Set the color of a specific LED
 * @param col Column (0-3)
 * @param row Row (0-3)
 * @param red Red intensity (0=off, 1=dim, 2=bright)
 * @param green Green intensity (0=off, 1=dim, 2=bright)
 * @param blue Blue intensity (0=off, 1=dim, 2=bright)
 * @param blink If non-zero, the LED will blink at a rate of 2Hz
 * @return 0 on success, negative value on error
 */
int pad_led_set_color(int col, int row, int red, int green, int blue, int blink);

/**
 * @brief Set custom button callback
 * @param callback Function to call when button event occurs
 * @return 0 on success, negative value on error
 */
typedef void (*pad_button_callback)(int col, int row, int pressed);
int pad_set_button_callback(pad_button_callback callback);

/**
 * @brief Register a function to be called when a specific button is pressed
 * @param col Column (0-3)
 * @param row Row (0-3)
 * @param callback Function to call when button event occurs
 * @return 0 on success, negative value on error
 */
int pad_register_button_handler(int col, int row, pad_button_callback callback);

/**
 * @brief Set the rotation angle for coordinate translation
 * @param rotation Rotation angle (0, 90, 180, or 270 degrees)
 * @return 0 on success, negative value on error
 */
uint32_t pad_read_init_buttons(void);

/**
 * @brief Ignore presses and releases of these buttons until each is released
 * @param physical_mask Physical bits (row + col * 4), as pad_read_init_buttons()
 * @return 0 on success, -1 if called after pad_led_start()
 */
int pad_ignore_until_released(uint32_t physical_mask);
int pad_set_rotation(int rotation);

/**
 * @brief Get the current rotation angle
 * @return Current rotation angle (0, 90, 180, or 270 degrees)
 */
int pad_get_rotation(void);

/**
 * @brief Count of button reads that failed on the I2C bus.
 *
 * Monotonic for the life of the process.  A failed read is discarded rather
 * than interpreted, so these do not produce phantom presses, but they do mean
 * the bus is being disturbed -- USB hotplug is one cause.
 */
unsigned int pad_led_get_i2c_errors(void);

#ifdef __cplusplus
}
#endif

#endif /* PAD_LED_H */

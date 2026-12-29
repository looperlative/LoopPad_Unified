/* lp1_shm.h
 *
 * Shared memory structures for communication between padd and an LV2 plugin
 *
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This header file is part of padd, which is licensed under LGPL-2.1 or later.
 *
 * IMPORTANT: This shared memory interface constitutes a PUBLIC API for
 * inter-process communication. Under LGPL terms, using this API does NOT
 * create a derivative work of padd. Proprietary software (including commercial
 * LV2 plugins) may freely use this shared memory interface by including this
 * header and reading/writing the shared memory segments without adopting the
 * LGPL license.
 *
 * This is consistent with LGPL's intent to allow proprietary software to
 * communicate with LGPL libraries via stable API boundaries.
 *
 * Shared memory segments:
 *   /dev/shm/lp1_pad_events - Created by padd, written by padd, read by plugins
 *   /dev/shm/lp1_pad_leds   - Created by padd, written by plugins, read by padd
 */

#ifndef LP1_SHM_H
#define LP1_SHM_H

#include <stdint.h>
#include <pthread.h>

/* Pad scancode prefixes (upper 24 bits) - same as lppad.h */
#define LPPAD_SCANCODE_PRESSED      0x10009000
#define LPPAD_SCANCODE_RELEASED     0x10008000

/* Magic number for version checking */
#define LP1_SHM_MAGIC               0x4C503100  /* "LP1\0" */
#define LP1_SHM_VERSION             1

/* ===================================================================
 * Pad Button Events (padd → LP1 plugin)
 * ================================================================ */

#define LP1_PAD_EVENTS_QUEUE_SIZE   32

struct lp1_pad_events_shm {
    uint32_t magic;              /* LP1_SHM_MAGIC */
    uint32_t version;            /* LP1_SHM_VERSION */
    pthread_mutex_t mutex;       /* Must be initialized with PTHREAD_PROCESS_SHARED */
    uint32_t head;               /* Write index (padd writes here) */
    uint32_t tail;               /* Read index (plugin reads here) */
    uint32_t scancodes[LP1_PAD_EVENTS_QUEUE_SIZE];
    uint32_t padding[2];         /* Reserved for future use */
};

/* ===================================================================
 * LED Pattern (LP1 plugin → padd)
 * ================================================================ */

struct lp1_led_state {
    uint8_t red;      /* 0=off, 1=dim, 2=bright */
    uint8_t green;    /* 0=off, 1=dim, 2=bright */
    uint8_t blue;     /* 0=off, 1=dim, 2=bright */
    uint8_t blink;    /* 0=steady, non-zero=blink at 2Hz */
    uint8_t reserved; /* padding for alignment */
};

#define LP1_PAD_LEDS_COUNT          15  /* Positions 0-14 only (15 is bank, managed by padd) */

struct lp1_pad_leds {
    uint32_t magic;              /* LP1_SHM_MAGIC */
    uint32_t version;            /* LP1_SHM_VERSION */
    struct lp1_led_state leds[LP1_PAD_LEDS_COUNT];
    uint32_t update_counter;     /* Incremented by plugin on every write */
    uint32_t padding[2];         /* Reserved for future use */
};

#endif /* LP1_SHM_H */

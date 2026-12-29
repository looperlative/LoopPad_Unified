/*
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This header file is part of padd, which is licensed under LGPL-2.1 or later.
 *
 * sysmsg -- the /sys_msgs shared-memory channel, padd's end of it.
 *
 * This is how a plugin drives an LED on one of our actuators. The path is:
 *
 *   plugin  --LV2_HMI__WidgetControl-->  mod-host
 *   mod-host  --/sys_msgs shm ring-->    padd
 *
 * and NOT through mod-ui. mod-ui's HMI protocol has no per-actuator colour
 * command at all (CMD_LED exists in mod_protocol.py but is never sent); all it
 * ever tells us about an addressed control is its value, with "s <hw_id> <v>".
 * Colour and blink live entirely on this second channel.
 *
 * Upstream the reader is mod-system-control, which this image does not have.
 * The shm layout, the framing and sys_serial_read() itself come from mod-host's
 * own headers, vendored verbatim in modhost/ -- see the note there.
 *
 * WE ARE THE SERVER. mod-host opens the segment without O_CREAT and never
 * retries, so it must exist before mod-host starts. S59padd runs before
 * S65modhost, which is what makes that true; do not renumber them.
 *
 * The ring is semaphore-driven, so it cannot go into padd's poll() set
 * directly. A reader thread waits on the semaphore and re-frames each message
 * into a pipe, exactly as the pad's LED thread does with evpipe, and the main
 * loop drains that pipe. Nothing else in padd needs to know a thread exists.
 */

#ifndef SYSMSG_H
#define SYSMSG_H

#include <stdint.h>

/*
 * The subset of sys_serial_event_type that padd acts on.
 *
 * Spelled out here rather than pulling in modhost/sys_host.h, which is
 * SERVER_MODE-sensitive and drags in the semaphore and mmap machinery. sysmsg.c
 * static-asserts that these agree with the real enum, so they cannot drift.
 *
 * Payloads, all decimal ASCII, first field always the assignment id:
 *
 *   SPECIAL_REQ      "restart" at mod-host startup, "pages" on remove-all
 *   UNASSIGN         "<id>"
 *   LED_BLINK        "<id> <colour> <on_ms> <off_ms>"   colour = LV2_HMI_LED_Colour
 *   LED_BRIGHTNESS   "<id> <colour> <brightness>"
 *   LED_RGB          "<id> <r> <g> <b> <on_ms> <off_ms>"  ours, 8-bit channels
 *
 * THE ASSIGNMENT ID IS OUR hw_id. mod-host stores the hw_id it was given in
 * hmi_map straight into hmi_addressing_t.actuator_id and sends that back
 * (effects.c: `const int assignment_id = addressing->actuator_id;`). There is
 * no second id space and no translation table -- the lookup is the identity.
 */
enum {
    SYSMSG_SPECIAL_REQ		= 0x80 + 's',
    SYSMSG_UNASSIGN		= 0x80 + 'x',
    SYSMSG_LED_BLINK		= 0x80 + 'l',
    SYSMSG_LED_BRIGHTNESS	= 0x80 + 'h',
    SYSMSG_LED_RGB		= 0x80 + 'R'
};

/*
 * One decoded message, delivered on the MAIN thread from sysmsg_drain().
 *
 * `etype` is a sys_serial_event_type. `msg` is NUL-terminated and only valid
 * for the duration of the call. `page`/`subpage` are whatever mod-ui passed to
 * mod-host's hmi_map for this addressing; we do not paginate, so they are 0.
 */
typedef void (*sysmsg_cb)(int etype, uint8_t page, uint8_t subpage,
			  const char *msg, void *user);

/*
 * Create or adopt /sys_msgs. Call once, early, and before hmi_link_open().
 * Returns 0 on success, -1 on failure -- in which case padd still runs, it just
 * never sees a plugin-driven LED. Logs what it did and the sem_t size it
 * computed, because a size disagreement with mod-host is silent otherwise.
 */
int sysmsg_open(void);

/* Start the reader thread. Returns 0, or -1 if the thread could not start. */
int sysmsg_start(sysmsg_cb cb, void *user);

/* Read end of the pipe, for the poll() set. -1 if not started. */
int sysmsg_fd(void);

/* Deliver every complete message currently in the pipe. Main thread only. */
void sysmsg_drain(void);

/*
 * Stop the reader and unmap.
 *
 * Deliberately does NOT shm_unlink(). mod-host keeps its mapping across a padd
 * restart (looppad-hmi-restart restarts mod-ui and padd, never mod-host), so
 * unlinking here would leave it writing into an orphaned segment forever, with
 * no error on either side. sysmsg_open() resets the ring indices instead.
 */
void sysmsg_close(void);

#endif /* SYSMSG_H */

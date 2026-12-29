/*
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This header file is part of padd, which is licensed under LGPL-2.1 or later.
 *
 * lp_midi -- USB MIDI transport for the Novation Launchpad, over ALSA rawmidi.
 *
 * Deliberately libasound-free. The Launchpad is a class-compliant USB MIDI
 * device, so snd-usb-audio gives it a plain character device at
 * /dev/snd/midiC<card>D0 that read(), write() and poll() all work on. That is
 * everything this daemon needs, and it keeps padd's dependency list at libc +
 * libi2c + libm.
 *
 * TWO PORTS, AND IT MATTERS. The Mini MK3 presents two USB MIDI interfaces --
 * ALSA calls them subdevices of the one rawmidi device, and the card's
 * "midi0" file under /proc/asound lists them as "Output 0/1" and "Input 0/1".
 * Novation calls them the DAW port and the MIDI port. A plain open() gets the first
 * free one, subdevice 0, and that is enough to drive the LEDs -- but on this
 * unit no grid note ever arrived on it (its input counter sat at exactly 9
 * bytes, the programmer-mode confirmation echo, while the pads were played).
 *
 * So: LEDs go out on port 0, and BOTH ports are read. Whichever one first
 * delivers a grid note is latched as the input port and the other is ignored
 * from then on, which also covers the case of a device that mirrors notes on
 * both -- without the latch a mirrored press would toggle the effect twice and
 * look exactly like a dead button.
 *
 * Selecting a specific subdevice is the one thing a bare open() cannot do. It
 * needs SNDRV_CTL_IOCTL_RAWMIDI_PREFER_SUBDEVICE on the card's control device
 * first; see open_subdevice() in lp_midi.c. That is precisely what alsa-lib
 * does internally for a "hw:1,0,1" device string.
 *
 * Hotplug is by rescan: lp_midi_scan() walks /proc/asound/cards looking for a
 * card whose id or description mentions "Launchpad". padd calls it from its
 * poll loop when inotify reports a change under /dev/snd, and from a slow timer
 * as a backstop.
 */

#ifndef LP_MIDI_H
#define LP_MIDI_H

#include <stddef.h>

#define LP_MIDI_PORTS	2

/*
 * How the Launchpad is recognised, case-insensitively, in /proc/asound/cards.
 *
 * Also what padd hands to jackd in /run/looppad-midi-ignore to keep this device
 * out of the JACK MIDI graph while it is being used as a control surface -- the
 * ALSA sequencer client name matched there is the same product string. One
 * spelling, so the two cannot drift apart and leave the device claimed by both
 * or by neither.
 */
#define LP_DEVICE_MATCH	"launchpad"

struct lp_midi_port {
    int fd;			/* -1 when this port is not open */

    /* Running-status parser state, per port. Not touched by callers. */
    unsigned char status;
    unsigned char data[2];
    int		  ndata;
    int		  in_sysex;
};

struct lp_midi {
    struct lp_midi_port port[LP_MIDI_PORTS];
    int card;			/* ALSA card number of the open device */
    int note_port;		/* port that delivered a note first, or -1 */
};

/* note: 11..88 in the MK3's programmer-mode numbering. pressed: 1 down, 0 up. */
typedef void (*lp_midi_note_cb)(int note, int pressed, void *user);

/*
 * ALSA card number whose id or description contains `match`, case
 * insensitively, or -1 if there is none.
 *
 * Exposed because padd opens a second, unrelated rawmidi device the same way:
 * the snd-virmidi loopback it sends unaddressed button presses out on. See
 * proxy_send_note() in padd.c.
 */
int lp_midi_find_card(const char *match);

/*
 * Open one subdevice of a card's rawmidi device 0, O_RDWR and non-blocking.
 * Returns the fd, or -1.
 *
 * A bare open() takes the first free subdevice, which is right for the first
 * port and wrong for the second, so this sets the kernel's per-open preference
 * first -- see the comment on the implementation.
 */
int lp_midi_open_port(int card, int sub);

void lp_midi_init(struct lp_midi *m);

static inline int lp_midi_connected(const struct lp_midi *m)
{
    return m->port[0].fd >= 0;
}

/* Poll fd for port `index`, or -1 if that port is not open. Port 0 is always
 * open on a connected device; port 1 may legitimately be absent. */
int lp_midi_fd(const struct lp_midi *m, int index);

/*
 * Look for a Launchpad and open it. Returns 1 if a device was newly opened, 0
 * if nothing was found or one is already open, -1 on an unexpected error.
 * Cheap enough to call once a second.
 */
int lp_midi_scan(struct lp_midi *m);

void lp_midi_close(struct lp_midi *m);

/* Writes to port 0. Returns 0, or -1 if the device went away (already closed). */
int lp_midi_write(struct lp_midi *m, const void *buf, size_t len);

/*
 * Drain every open port, invoking cb for each note on/off. Returns 0, or -1 if
 * the device went away -- in which case it has already been closed and the
 * caller should drop its poll fds and go back to scanning. Losing only the
 * second port is not "gone": that port is closed and 0 is returned.
 */
int lp_midi_read(struct lp_midi *m, lp_midi_note_cb cb, void *user);

#endif /* LP_MIDI_H */

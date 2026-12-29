/*
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This header file is part of padd, which is licensed under LGPL-2.1 or later.
 *
 * lp_midi -- see lp_midi.h.
 */

#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>

#include "lp_midi.h"

#define CARDS_FILE	"/proc/asound/cards"

/*
 * From <sound/asound.h>. Declared here rather than pulled in, so this file
 * needs no kernel headers beyond what libc ships.
 *
 * Mind the number: 0x41 is RAWMIDI_INFO and 0x42 is PREFER_SUBDEVICE. Getting
 * it wrong costs you an ENOTTY, not a wrong subdevice, because the ioctl number
 * encodes the request.
 */
#define SNDRV_CTL_IOCTL_RAWMIDI_PREFER_SUBDEVICE	_IOW('U', 0x42, int)

/*
 * How long lp_midi_write() will wait for the device to accept a message before
 * giving up on it. The Launchpad drains a handful of SysEx bytes in
 * microseconds; if it has not moved in half a second something is wrong with
 * the device or the bus, and the caller is better served by a clean disconnect
 * (which triggers a rescan and a full redraw) than by a stale LED.
 */
#define WRITE_TIMEOUT_MS	500

void lp_midi_init(struct lp_midi *m)
{
    memset(m, 0, sizeof(*m));

    for (int i = 0; i < LP_MIDI_PORTS; i++)
	m->port[i].fd = -1;

    m->card = -1;
    m->note_port = -1;
}

int lp_midi_fd(const struct lp_midi *m, int index)
{
    if (index < 0 || index >= LP_MIDI_PORTS)
	return -1;

    return m->port[index].fd;
}

void lp_midi_close(struct lp_midi *m)
{
    int was_open = (m->port[0].fd >= 0);
    int card = m->card;

    for (int i = 0; i < LP_MIDI_PORTS; i++)
	if (m->port[i].fd >= 0)
	    close(m->port[i].fd);

    lp_midi_init(m);

    if (was_open)
    {
	printf("lp_midi: Launchpad on card %d disconnected\n", card);
	fflush(stdout);
    }
}

/*
 * Find the ALSA card number of an attached Launchpad, or -1.
 *
 * /proc/asound/cards puts each card on two lines:
 *
 *    1 [MK3            ]: USB-Audio - Launchpad Mini MK3
 *                         Focusrite - Novation Launchpad Mini MK3 at usb-...
 *
 * The name can land on either line depending on how the descriptor strings come
 * out -- on this unit the card id is only "MK3" -- so the match is against
 * both: a line that starts "<n> [" opens a new card, and every line up to the
 * next one belongs to it.
 */
int lp_midi_find_card(const char *match)
{
    FILE *f = fopen(CARDS_FILE, "r");
    if (f == NULL)
	return -1;

    char line[256];
    int cur = -1;
    int found = -1;

    while (found < 0 && fgets(line, sizeof(line), f) != NULL)
    {
	const char *p = line;

	while (*p == ' ' || *p == '\t')
	    p++;

	if (*p >= '0' && *p <= '9')
	{
	    char *end = NULL;
	    long n = strtol(p, &end, 10);

	    /* "<n> [" is the header line; anything else is a continuation. */
	    while (*end == ' ')
		end++;

	    if (*end == '[' && n >= 0)
		cur = (int) n;
	}

	if (cur >= 0 && strcasestr(line, match) != NULL)
	    found = cur;
    }

    fclose(f);

    return found;
}

/*
 * Open one subdevice of the card's rawmidi device 0.
 *
 * A bare open() takes the first free subdevice, which is fine for the first
 * port and wrong for the second. The kernel's way to ask for a specific one is
 * to set a preference on the card's control device and then open the rawmidi
 * node; the preference applies to the next open and is not sticky.
 */
int lp_midi_open_port(int card, int sub)
{
    char path[64];

    snprintf(path, sizeof(path), "/dev/snd/controlC%d", card);

    int ctl = open(path, O_RDONLY | O_CLOEXEC);
    if (ctl < 0)
	return -1;

    int want = sub;
    int rv = ioctl(ctl, SNDRV_CTL_IOCTL_RAWMIDI_PREFER_SUBDEVICE, &want);

    close(ctl);

    if (rv < 0)
	return -1;

    snprintf(path, sizeof(path), "/dev/snd/midiC%dD0", card);

    return open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
}

int lp_midi_scan(struct lp_midi *m)
{
    if (m->port[0].fd >= 0)
	return 0;

    int card = lp_midi_find_card(LP_DEVICE_MATCH);
    if (card < 0)
	return 0;

    char path[64];
    snprintf(path, sizeof(path), "/dev/snd/midiC%dD0", card);

    /*
     * The card can appear in /proc before its device nodes are created, so a
     * missing node here is a normal transient, not an error worth logging --
     * the next scan will pick it up.
     */
    struct stat st;
    if (stat(path, &st) != 0)
	return 0;

    int fd0 = lp_midi_open_port(card, 0);
    if (fd0 < 0)
    {
	/* EBUSY: something else holds the port. Retry silently next scan. */
	if (errno != EBUSY && errno != ENOENT)
	    fprintf(stderr, "lp_midi: open %s: %s\n", path, strerror(errno));
	return 0;
    }

    lp_midi_init(m);
    m->port[0].fd = fd0;
    m->card = card;

    /*
     * The second port is optional: a one-port Launchpad, or a kernel that
     * enumerated only one interface, still works for LEDs and may still be the
     * one sending notes. Not being able to open it is not a failure.
     */
    m->port[1].fd = lp_midi_open_port(card, 1);

    printf("lp_midi: Launchpad found on card %d (%s), %d port(s) open\n",
	   card, path, m->port[1].fd >= 0 ? 2 : 1);
    fflush(stdout);

    return 1;
}

int lp_midi_write(struct lp_midi *m, const void *buf, size_t len)
{
    int fd = m->port[0].fd;

    if (fd < 0)
	return -1;

    const unsigned char *p = buf;
    size_t sent = 0;

    while (sent < len)
    {
	ssize_t n = write(fd, p + sent, len - sent);

	if (n > 0)
	{
	    sent += (size_t) n;
	    continue;
	}

	if (n < 0 && errno == EINTR)
	    continue;

	if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
	{
	    struct pollfd pfd = { .fd = fd, .events = POLLOUT };
	    int rv = poll(&pfd, 1, WRITE_TIMEOUT_MS);

	    if (rv > 0 && !(pfd.revents & (POLLERR | POLLHUP | POLLNVAL)))
		continue;

	    if (rv == 0)
		fprintf(stderr, "lp_midi: write timed out, dropping device\n");
	}
	else if (n < 0)
	{
	    fprintf(stderr, "lp_midi: write: %s\n", strerror(errno));
	}

	lp_midi_close(m);
	return -1;
    }

    return 0;
}

/*
 * Feed one byte to a port's running-status parser, dispatching note on/off.
 *
 * Note-on with velocity 0 is note-off; the Launchpad uses velocity 127/0 for
 * press/release and the velocity is meaningless to us beyond that. Control
 * changes (the top row) and everything else are consumed to keep the parser in
 * step, then discarded.
 */
static void feed_byte(struct lp_midi *m, int index, unsigned char b,
		      lp_midi_note_cb cb, void *user)
{
    struct lp_midi_port *p = &m->port[index];

    if (b >= 0xf8)		/* realtime: legal anywhere, including mid-message */
	return;

    if (p->in_sysex)
    {
	if (b == 0xf7)
	    p->in_sysex = 0;
	else if (b >= 0x80)	/* a status byte aborts an unterminated SysEx */
	    p->in_sysex = 0;
	else
	    return;
    }

    if (b == 0xf0)
    {
	p->in_sysex = 1;
	p->status = 0;		/* SysEx cancels running status */
	p->ndata = 0;
	return;
    }

    if (b >= 0x80)
    {
	/* System common (0xf1..0xf6) also cancels running status; leaving
	 * status at 0 makes the following data bytes fall on the floor, which
	 * is exactly what we want for messages we do not care about. */
	p->status = (b < 0xf0) ? b : 0;
	p->ndata = 0;
	return;
    }

    if (p->status == 0)
	return;

    unsigned char type = p->status & 0xf0;
    int want = (type == 0xc0 || type == 0xd0) ? 1 : 2;

    p->data[p->ndata++] = b;

    if (p->ndata < want)
	return;

    p->ndata = 0;		/* running status: next data byte starts a new message */

    if (type != 0x90 && type != 0x80)
	return;

    /*
     * Latch the first port that sends a note and ignore the other from then on.
     * Which of the two carries the grid is a property of the device and its
     * mode, and a device that mirrors notes on both would otherwise toggle
     * every effect twice per press -- indistinguishable from a dead button.
     */
    if (m->note_port < 0)
    {
	m->note_port = index;
	printf("lp_midi: grid input is on port %d\n", index);
	fflush(stdout);
    }
    else if (m->note_port != index)
	return;

    cb(p->data[0], (type == 0x90 && p->data[1] > 0), user);
}

/* Returns 0, or -1 if this port died. */
static int read_port(struct lp_midi *m, int index, lp_midi_note_cb cb, void *user)
{
    struct lp_midi_port *p = &m->port[index];

    for (;;)
    {
	unsigned char buf[128];
	ssize_t n = read(p->fd, buf, sizeof(buf));

	if (n > 0)
	{
	    for (ssize_t i = 0; i < n; i++)
		feed_byte(m, index, buf[i], cb, user);

	    /* A short read means the device buffer is empty; asking again would
	     * just return EAGAIN. */
	    if ((size_t) n < sizeof(buf))
		return 0;

	    continue;
	}

	if (n < 0 && errno == EINTR)
	    continue;

	if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
	    return 0;

	/* 0 (EOF) or a real error: this port is gone. */
	if (n < 0)
	    fprintf(stderr, "lp_midi: read port %d: %s\n", index, strerror(errno));

	return -1;
    }
}

int lp_midi_read(struct lp_midi *m, lp_midi_note_cb cb, void *user)
{
    if (m->port[0].fd < 0)
	return -1;

    for (int i = 0; i < LP_MIDI_PORTS; i++)
    {
	if (m->port[i].fd < 0)
	    continue;

	if (read_port(m, i, cb, user) == 0)
	    continue;

	/* Port 0 going away is the device going away. Losing the second port on
	 * its own leaves a working device with one fewer place to listen. */
	if (i == 0)
	{
	    lp_midi_close(m);
	    return -1;
	}

	close(m->port[i].fd);
	m->port[i].fd = -1;
    }

    return 0;
}

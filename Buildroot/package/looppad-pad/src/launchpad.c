/*
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This header file is part of padd, which is licensed under LGPL-2.1 or later.
 *
 * launchpad -- see launchpad.h.
 */

#include <stdio.h>
#include <string.h>

#include "launchpad.h"

/*
 * Note number of the left-most pad of each row, top row first. This is the
 * MK3's programmer-mode layout: note = <row digit><column digit>, 11 at the
 * bottom left and 88 at the top right.
 */
static const unsigned char launchpad_rows[LP_ROWS] = { 81, 71, 61, 51, 41, 31, 21, 11 };

/* SysEx header shared by every message: manufacturer 00 20 29, MK3 02 0D. */
#define LP_HDR			0xf0, 0x00, 0x20, 0x29, 0x02, 0x0d
#define LP_HDR_LEN		6

#define LP_CMD_MODE		0x00
#define LP_CMD_COLOUR		0x03

#define LP_LIGHT_STATIC		0
#define LP_LIGHT_FLASH		1
#define LP_LIGHT_RGB		3

/*
 * 0xff is not a legal SysEx data byte, so it can never be a real colour. That
 * makes it a safe "never drawn" sentinel: after an invalidate every pad
 * compares unequal and gets written.
 */
#define LP_UNKNOWN		0xff

/* Pads written per colour-spec message. The device accepts a variable number of
 * entries; 24 keeps the message under 80 bytes for the palette form, which is
 * comfortably inside any USB MIDI buffer, and a full-grid redraw costs three
 * messages. An RGB entry is 5 bytes rather than 3, so the flush works to a byte
 * budget and simply fits fewer of them per message. */
#define LP_BATCH		24
#define LP_MSG_MAX		(LP_HDR_LEN + 1 + LP_BATCH * 5 + 1)

/* The longest a single pad can add: a palette entry plus its flash entry. */
#define LP_ENTRY_MAX		6

/* Which form a pad is drawn in. Tracked per pad because the two cannot be
 * mixed within one pad, and because a mode change alone must force a rewrite
 * even when the nominal colour is unchanged. */
#define LP_MODE_PALETTE		0
#define LP_MODE_RGB		1

static unsigned char want_colour[LP_NBUTTONS];
static unsigned char want_flash[LP_NBUTTONS];
static unsigned char want_mode[LP_NBUTTONS];
static unsigned char want_rgb[LP_NBUTTONS][3];
static unsigned char have_colour[LP_NBUTTONS];
static unsigned char have_flash[LP_NBUTTONS];
static unsigned char have_mode[LP_NBUTTONS];
static unsigned char have_rgb[LP_NBUTTONS][3];

int launchpad_note_to_index(int note)
{
    int r = note / 10;
    int c = note % 10;

    /* c == 9 is the right-hand scene column, r == 9 the top CC row. Neither is
     * part of the 8x8 grid and neither is addressable from mod-ui. */
    if (r < 1 || r > 8 || c < 1 || c > 8)
	return -1;

    return (8 - r) * LP_COLS + (c - 1);
}

int launchpad_index_to_note(int index)
{
    if (index < 0 || index >= LP_NBUTTONS)
	return -1;

    return launchpad_rows[index / LP_COLS] + (index % LP_COLS);
}

void launchpad_index_label(int index, char *buf, size_t buflen)
{
    if (buflen == 0)
	return;

    if (index < 0 || index >= LP_NBUTTONS)
    {
	snprintf(buf, buflen, "??");
	return;
    }

    snprintf(buf, buflen, "%c%d", 'A' + index / LP_COLS, index % LP_COLS + 1);
}

void launchpad_invalidate(void)
{
    memset(have_colour, LP_UNKNOWN, sizeof(have_colour));
    memset(have_flash, LP_UNKNOWN, sizeof(have_flash));
    memset(have_mode, LP_UNKNOWN, sizeof(have_mode));
    memset(have_rgb, LP_UNKNOWN, sizeof(have_rgb));
}

void launchpad_set(int index, unsigned char colour, int flash)
{
    if (index < 0 || index >= LP_NBUTTONS)
	return;

    want_mode[index] = LP_MODE_PALETTE;
    want_colour[index] = colour;
    want_flash[index] = flash ? 1 : 0;
}

void launchpad_set_rgb(int index, unsigned char r, unsigned char g, unsigned char b)
{
    if (index < 0 || index >= LP_NBUTTONS)
	return;

    /*
     * SysEx data bytes must have the top bit clear: a value of 0x80 or more
     * would terminate the message early and leave the device's parser out of
     * step with us for everything that followed. Callers work in 8-bit, so the
     * halving happens here rather than at every call site.
     */
    want_mode[index] = LP_MODE_RGB;
    want_rgb[index][0] = r >> 1;
    want_rgb[index][1] = g >> 1;
    want_rgb[index][2] = b >> 1;
    want_flash[index] = 0;	/* blinking is done by repainting, not by the device */
}

int launchpad_configure(struct lp_midi *m)
{
    static const unsigned char programmer[] = {
	LP_HDR, LP_CMD_MODE, 0x7f, 0xf7
    };

    if (lp_midi_write(m, programmer, sizeof(programmer)) != 0)
	return -1;

    /*
     * Blank the grid a row at a time. Not strictly required -- the flush below
     * would overwrite every pad anyway -- but it means the device is dark from
     * the instant it is plugged in rather than showing whatever the last host
     * left behind, which is what a player notices.
     */
    for (int row = 0; row < LP_ROWS; row++)
    {
	unsigned char clear[LP_HDR_LEN + 1 + LP_COLS * 3 + 1] = { LP_HDR, LP_CMD_COLOUR };
	size_t n = LP_HDR_LEN + 1;

	for (int col = 0; col < LP_COLS; col++)
	{
	    clear[n++] = LP_LIGHT_STATIC;
	    clear[n++] = (unsigned char) (launchpad_rows[row] + col);
	    clear[n++] = LP_COLOR_OFF;
	}

	clear[n++] = 0xf7;

	if (lp_midi_write(m, clear, n) != 0)
	    return -1;
    }

    /*
     * Not launchpad_invalidate(): the clear above is what the device is now
     * showing, and recording that saves redrawing 64 dark pads on every
     * reconnect. Only the pads that are actually lit get written.
     */
    memset(have_colour, LP_COLOR_OFF, sizeof(have_colour));
    memset(have_flash, 0, sizeof(have_flash));
    memset(have_mode, LP_MODE_PALETTE, sizeof(have_mode));
    memset(have_rgb, 0, sizeof(have_rgb));

    printf("launchpad: programmer mode set, grid cleared\n");
    fflush(stdout);

    return 0;
}

int launchpad_flush(struct lp_midi *m)
{
    if (!lp_midi_connected(m))
	return -1;

    unsigned char msg[LP_MSG_MAX] = { LP_HDR, LP_CMD_COLOUR };
    size_t n = LP_HDR_LEN + 1;
    int pending = 0;

    for (int i = 0; i < LP_NBUTTONS; i++)
    {
	int dirty;

	if (want_mode[i] != have_mode[i])
	    dirty = 1;			/* a mode change always needs rewriting */
	else if (want_mode[i] == LP_MODE_RGB)
	    dirty = memcmp(want_rgb[i], have_rgb[i], 3) != 0;
	else
	    dirty = want_colour[i] != have_colour[i] || want_flash[i] != have_flash[i];

	if (!dirty)
	    continue;

	int note = launchpad_index_to_note(i);

	/*
	 * Entries are 3 bytes (palette), 5 (RGB) or 6 (palette plus its flash),
	 * so budget in bytes rather than counting entries, and leave room for
	 * the terminating 0xf7. Checking afterwards would overrun msg.
	 */
	if (n + LP_ENTRY_MAX + 1 > sizeof(msg))
	{
	    msg[n++] = 0xf7;

	    if (lp_midi_write(m, msg, n) != 0)
	    {
		launchpad_invalidate();
		return -1;
	    }

	    n = LP_HDR_LEN + 1;
	    pending = 0;
	}

	if (want_mode[i] == LP_MODE_RGB)
	{
	    msg[n++] = LP_LIGHT_RGB;
	    msg[n++] = (unsigned char) note;
	    msg[n++] = want_rgb[i][0];
	    msg[n++] = want_rgb[i][1];
	    msg[n++] = want_rgb[i][2];
	    pending++;
	}
	else
	{
	    /*
	     * The static write goes out first in both cases. On its own it is
	     * the whole update for a steady pad, and it also cancels any
	     * flashing the pad was doing, so a flash-to-steady transition needs
	     * nothing else.
	     */
	    msg[n++] = LP_LIGHT_STATIC;
	    msg[n++] = (unsigned char) note;
	    msg[n++] = want_colour[i];
	    pending++;

	    if (want_flash[i])
	    {
		/* Alternates with the pad's static colour. Note padd does its
		 * own blinking by repainting, so this path is only reached by a
		 * caller that asks for the device's flash explicitly. */
		msg[n++] = LP_LIGHT_FLASH;
		msg[n++] = (unsigned char) note;
		msg[n++] = LP_COLOR_OFF;
		pending++;
	    }
	}

	have_colour[i] = want_colour[i];
	have_flash[i] = want_flash[i];
	have_mode[i] = want_mode[i];
	memcpy(have_rgb[i], want_rgb[i], 3);
    }

    if (pending > 0)
    {
	msg[n++] = 0xf7;

	if (lp_midi_write(m, msg, n) != 0)
	{
	    launchpad_invalidate();
	    return -1;
	}
    }

    return 0;
}

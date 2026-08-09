/*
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

/*
 * 0xff is not a legal SysEx data byte, so it can never be a real colour. That
 * makes it a safe "never drawn" sentinel: after an invalidate every pad
 * compares unequal and gets written.
 */
#define LP_UNKNOWN		0xff

/* Pads written per colour-spec message. The device accepts a variable number of
 * triples; 24 keeps the message under 80 bytes, which is comfortably inside any
 * USB MIDI buffer, and a full-grid redraw costs three messages. */
#define LP_BATCH		24

static unsigned char want_colour[LP_NBUTTONS];
static unsigned char want_flash[LP_NBUTTONS];
static unsigned char have_colour[LP_NBUTTONS];
static unsigned char have_flash[LP_NBUTTONS];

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
}

void launchpad_set(int index, unsigned char colour, int flash)
{
    if (index < 0 || index >= LP_NBUTTONS)
	return;

    want_colour[index] = colour;
    want_flash[index] = flash ? 1 : 0;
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

    printf("launchpad: programmer mode set, grid cleared\n");
    fflush(stdout);

    return 0;
}

int launchpad_flush(struct lp_midi *m)
{
    if (!lp_midi_connected(m))
	return -1;

    unsigned char msg[LP_HDR_LEN + 1 + LP_BATCH * 3 + 1] = { LP_HDR, LP_CMD_COLOUR };
    size_t n = LP_HDR_LEN + 1;
    int pending = 0;

    for (int i = 0; i < LP_NBUTTONS; i++)
    {
	if (want_colour[i] == have_colour[i] && want_flash[i] == have_flash[i])
	    continue;

	int note = launchpad_index_to_note(i);

	/* A flashing pad costs two triples, so make room for two before
	 * appending either -- checking afterwards would overrun msg. */
	if (pending + 2 > LP_BATCH)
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

	/*
	 * The static write goes out first in both cases. On its own it is the
	 * whole update for a steady pad, and it also cancels any flashing the
	 * pad was doing, so a flash-to-steady transition needs nothing else.
	 */
	msg[n++] = LP_LIGHT_STATIC;
	msg[n++] = (unsigned char) note;
	msg[n++] = want_colour[i];
	pending++;

	if (want_flash[i])
	{
	    /* Flashing alternates the pad's static colour with this one, so a
	     * colour of "off" gives a plain blink at the device's own rate. */
	    msg[n++] = LP_LIGHT_FLASH;
	    msg[n++] = (unsigned char) note;
	    msg[n++] = LP_COLOR_OFF;
	    pending++;
	}

	have_colour[i] = want_colour[i];
	have_flash[i] = want_flash[i];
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

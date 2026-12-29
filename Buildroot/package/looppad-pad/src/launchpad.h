/*
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This header file is part of padd, which is licensed under LGPL-2.1 or later.
 *
 * launchpad -- the Novation Launchpad Mini MK3 8x8 grid as an LED surface.
 *
 * The protocol constants here (programmer-mode SysEx, the row table, the
 * colour-spec message layout, the palette indices) come from the driver in
 * pusalp1. Everything that program does with them is looper
 * state, so only the constants and the diff-against-shadow idea came across.
 *
 * Grid indices run 0..63 in reading order: index 0 is the TOP-LEFT pad, index 7
 * the top-right, index 63 the bottom-right. That matches how the pads are
 * labelled to the player (A1..H8, A being the top row) and how mod-ui's
 * actuator list is ordered. It does NOT match the device's own note numbering,
 * which counts rows upwards from the bottom -- launchpad_index_to_note() is the
 * only place that difference is allowed to matter.
 */

#ifndef LAUNCHPAD_H
#define LAUNCHPAD_H

#include "lp_midi.h"

#define LP_ROWS			8
#define LP_COLS			8
#define LP_NBUTTONS		(LP_ROWS * LP_COLS)

/* Mini MK3 palette indices, not RGB. */
#define LP_COLOR_OFF		0
#define LP_COLOR_WHITE		3
#define LP_COLOR_RED		5
#define LP_COLOR_YELLOW		13
#define LP_COLOR_GREEN		21
#define LP_COLOR_CYAN		33
#define LP_COLOR_BLUE		45
#define LP_COLOR_MAGENTA	53

/* Grid index <-> programmer-mode note number. -1 for anything off the 8x8 grid,
 * which is how the top CC row (91..98) and the right scene column (x9) get
 * rejected. */
int  launchpad_note_to_index(int note);
int  launchpad_index_to_note(int index);

/* "A1".."H8" into a caller-supplied buffer of at least 3 bytes. */
void launchpad_index_label(int index, char *buf, size_t buflen);

/*
 * Put the device into programmer mode and blank the grid. Also invalidates the
 * shadow state, because the blank means the device no longer agrees with it.
 * Idempotent -- safe to call on every reconnect, and on a device that is
 * already configured.
 */
int  launchpad_configure(struct lp_midi *m);

/* Forget what the device is showing, so the next flush redraws everything. */
void launchpad_invalidate(void);

/* Record the wanted state for one pad. Nothing goes out until the flush. */
void launchpad_set(int index, unsigned char colour, int flash);

/*
 * Record the wanted state as arbitrary 8-bit RGB, which the Mini MK3 supports
 * natively (lighting type 3) at 7-bit resolution per channel -- the halving
 * happens here, because a SysEx data byte of 0x80 or more would terminate the
 * message and desynchronise the device's parser.
 *
 * No flash argument: the device's Flashing type alternates two PALETTE entries
 * and cannot be combined with this, so blinking is done by repainting instead.
 */
void launchpad_set_rgb(int index, unsigned char r, unsigned char g, unsigned char b);

/* Send whatever changed since the last flush. Returns -1 if the device went
 * away (lp_midi has already closed it). */
int  launchpad_flush(struct lp_midi *m);

#endif /* LAUNCHPAD_H */

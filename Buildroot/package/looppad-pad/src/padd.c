/*
 * padd -- the LP1's control surfaces, presented to mod-ui as its HMI.
 *
 * Two surfaces, one daemon:
 *
 *   pad        the built-in 4x4 button/LED grid, over I2C.
 *   launchpad  a Novation Launchpad Mini MK3 on USB MIDI, 8x8.
 *
 * Both are optional and either can be missing at runtime. Effects are assigned
 * to buttons through the web UI's ordinary "address to hardware" dialog rather
 * than a config file here; the assignment then lives in the pedalboard bundle
 * like every other addressing and survives reboots without padd knowing
 * anything about it.
 *
 * It has to be one daemon: mod-ui takes a single MOD_HMI_SERIAL_PORT, opens it
 * once at startup and never retries. A second surface therefore cannot be a
 * second process with its own pty -- it multiplexes behind this one.
 *
 * LED policy, which is the whole point of the exercise:
 *
 *     nothing addressed to the button   dark
 *     effect on                         bright green
 *     effect bypassed                   bright red
 *
 * Actuator numbering is FIXED and does not depend on what is enabled:
 *
 *     hw_id  0..15   /hmi/footswitch1 ..16    pad, reading order
 *     hw_id 16..79   /hmi/footswitch17..80    launchpad, A1..H8, A at the top
 *
 * Disabling a surface omits it from the descriptor but never renumbers the
 * other. This matters more than it looks: mod-ui's Addressings.load() SILENTLY
 * DROPS any addressing whose actuator uri is absent from the descriptor, and
 * the next pedalboard save makes the loss permanent. Shifting ids when a
 * surface is switched off would quietly eat the player's assignments.
 *
 * Layout:
 *
 *   pad_led.c    pad hardware. SCHED_FIFO thread, ~8 ms refresh, button scan.
 *   pad_gpio.c   the GPIO 27 reset pulse those chips need.
 *   lp_midi.c    the Launchpad's rawmidi device: discovery, hotplug, parsing.
 *   launchpad.c  the Mini MK3 protocol and its LED shadow state.
 *   hmi_link.c   the pty and the protocol framing.
 *   padd.c       this file: config, the descriptor, bindings, and the loop.
 *
 * Threading: the pad's button callback runs on the LED thread at max FIFO
 * priority. It writes one byte to a pipe and returns. Everything else -- I/O,
 * parsing, LED updates, the Launchpad -- happens on the main thread's poll
 * loop, so there is exactly one writer of the binding table and no locking
 * anywhere. Keep it that way.
 *
 * Protocol notes worth keeping (see mod-ui's mod/hmi.py and mod/mod_protocol.py):
 *
 *   - Messages are NUL-terminated, not newline-terminated, in both directions.
 *   - Every message is acknowledged. mod-ui's acks start with "r"/"resp"; ours
 *     are "r 0". Acking an ack would loop forever, so replies are recognised
 *     and dropped.
 *   - Text fields (labels, units, scale-point names) are wrapped in double
 *     quotes by mod-ui's normalize_for_hw() and CAN CONTAIN SPACES. Splitting
 *     on whitespace alone silently shifts every field after the label.
 *   - The ping ("pi") must be answered. If the port opens but nothing replies,
 *     mod-ui retries forever in call_ping() and never finishes starting, taking
 *     the web UI down with it. Nothing in this loop may block ahead of it.
 */

#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <poll.h>
#include <math.h>
#include <sched.h>
#include <stdint.h>
#include <sys/inotify.h>
#include <sys/timerfd.h>
#include <sys/stat.h>

#include "pad_led.h"
#include "hmi_link.h"
#include "lp_midi.h"
#include "launchpad.h"

#define HMI_PORT		"/dev/ttyHMI0"

/*
 * Overridable so a bench build can run against a scratch directory instead of a
 * real /data, and without the restart helper reaching for the init scripts of
 * whatever machine it is being tested on.
 */
#ifndef CONFIG_DIR
#define CONFIG_DIR		"/data/config"
#endif

#define ROTATION_FILE		CONFIG_DIR "/pad_rotation"
#define PAD_ENABLE_FILE		CONFIG_DIR "/pad_enabled"
#define LP_ENABLE_FILE		CONFIG_DIR "/launchpad_enabled"
#define DESCRIPTOR_FILE		CONFIG_DIR "/mod-hardware-descriptor.json"
#ifndef RESTART_HELPER
#define RESTART_HELPER		"/usr/bin/looppad-hmi-restart"
#endif

/*
 * Which board this is: "lp1" or "pisound", written by /etc/init.d/S06boardvariant
 * early in boot. The Pisound board has no 4x4 pad at all.
 */
#ifndef VARIANT_FILE
#define VARIANT_FILE		"/run/looppad-variant"
#endif
#define HAT_PRODUCT_FILE	"/proc/device-tree/hat/product"

#define SND_DIR			"/dev/snd"

#define PAD_NBUTTONS		16
#define PAD_HW_BASE		0
#define LP_HW_BASE		PAD_NBUTTONS
#define NACTUATORS		(PAD_NBUTTONS + LP_NBUTTONS)	/* 80 */

/* Hotplug backstop, in case the /dev/snd watch misses something. */
#define RESCAN_INTERVAL_SEC	2

/* Intensity levels understood by pad_led_set_color(): 0 off, 1 dim, 2 bright. */
#define LED_OFF			0
#define LED_BRIGHT		2

/*
 * Control type flags from mod-ui's mod_protocol.py, arriving in the var_type
 * field of the control_add command.
 */
#define FLAG_CONTROL_BYPASS	0x001
#define FLAG_CONTROL_TRIGGER	0x010
#define FLAG_CONTROL_TOGGLED	0x020
#define FLAG_CONTROL_REVERSE	0x100
#define FLAG_CONTROL_MOMENTARY	0x200

struct binding {
    int   addressed;
    int   type;			/* var_type flags from control_add */
    float value;
    float minimum;
    float maximum;
    char  label[40];
};

static struct binding bindings[NACTUATORS];
static struct hmi_link hmi;

/*
 * Enabled is what the config says; present is what the hardware turned out to
 * be. Enabled-but-absent is an ordinary state, not an error: the pad may be
 * enabled on a board with no I2C, or the Launchpad simply not plugged in yet.
 */
static int pad_enabled = 1;
static int pad_present = 0;
static int lp_enabled = 1;

/*
 * Does this board physically HAVE a pad? A third thing again, and the reason it
 * is separate from the two above: on the Pisound variant there is no pad and no
 * LED-driver reset line, so pad_led_init() must not run at all. It would do a
 * raw /dev/mem read-modify-write of GPFSEL2 to drive GPIO 27, and GPFSEL2 also
 * holds GPIO 24, 25 and 26 - all three of which the pisound driver claims.
 * Writing that register bypasses pinctrl entirely, so nothing would stop it.
 *
 * This deliberately does NOT feed write_descriptor(): see the comment there.
 */
static int pad_hw_supported = 1;
static char board_variant[16] = "lp1";

static struct lp_midi lp;
static int lp_dirty = 0;		/* LED state changed, not yet sent */

/* Button events cross from the LED thread to the poll loop through here. */
static int evpipe[2] = { -1, -1 };

static int inotify_fd = -1;
static int wd_config = -1;
static int wd_snd = -1;

static int restart_pending = 0;

static volatile sig_atomic_t running = 1;

static void on_signal(int sig)
{
    (void) sig;
    running = 0;
}

/* ---------------------------------------------------------------- config -- */

/*
 * One value per file under /data/config, the same idiom as pad_rotation,
 * hostname and network_mode. The rootfs is read-only; /data is not.
 *
 * A missing file means the default, so a device that has never been configured
 * comes up with both surfaces enabled.
 */
static int read_flag(const char *path, int dflt)
{
    FILE *f = fopen(path, "r");
    if (f == NULL)
	return dflt;

    char word[16] = { 0 };
    int got = fscanf(f, "%15s", word);
    fclose(f);

    if (got != 1)
	return dflt;

    /* Accept what a person or a shell script is likely to have put there.
     * Note "off" and "on" differ only after the first character, so this
     * cannot be shortened to a first-letter test. */
    static const char *off[] = { "0", "no", "n", "false", "off", NULL };

    for (int i = 0; off[i] != NULL; i++)
	if (strcasecmp(word, off[i]) == 0)
	    return 0;

    return 1;
}

/*
 * Work out which board this is.
 *
 * S06boardvariant writes /run/looppad-variant early in boot, well before this
 * daemon starts. The HAT ID EEPROM is the fallback, so a hand-started padd or
 * an image without that script still does the right thing on a Pisound; and the
 * default is lp1, which is what every board did before this existed.
 */
static void read_variant(void)
{
    FILE *f = fopen(VARIANT_FILE, "r");
    if (f != NULL)
    {
	char word[sizeof(board_variant)] = { 0 };
	int got = fscanf(f, "%15s", word);
	fclose(f);

	if (got == 1 && word[0] != '\0')
	{
	    snprintf(board_variant, sizeof(board_variant), "%s", word);
	    pad_hw_supported = (strcasecmp(board_variant, "pisound") != 0);
	    return;
	}
    }

    f = fopen(HAT_PRODUCT_FILE, "r");
    if (f != NULL)
    {
	char product[64] = { 0 };
	size_t n = fread(product, 1, sizeof(product) - 1, f);
	fclose(f);

	if (n > 0 && strcasestr(product, "pisound") != NULL)
	    snprintf(board_variant, sizeof(board_variant), "pisound");
    }

    pad_hw_supported = (strcasecmp(board_variant, "pisound") != 0);
}

static void read_config(int *pad_on, int *lp_on)
{
    *pad_on = read_flag(PAD_ENABLE_FILE, 1);
    *lp_on  = read_flag(LP_ENABLE_FILE, 1);
}

/* ------------------------------------------------------------ descriptor -- */

/*
 * mod-ui reads the actuator list exactly once, in Addressings.__init__, and
 * nothing ever calls it again. So the descriptor has to be correct before
 * mod-ui starts -- which it is, because S59padd runs before S66modui -- and a
 * change to it can only take effect by restarting mod-ui.
 *
 * The "looppad_*" keys are ours. Unknown keys on an HMI actuator survive the
 * trip to the browser untouched (Addressings.get_actuators() returns a copy of
 * the parsed list; only Control Chain actuators get rebuilt field by field), so
 * the patched buildDeviceTable() in hardware.js can read them straight out of
 * HARDWARE_PROFILE and lay each surface out as a grid instead of a 90-row list.
 */
static void write_actuator(FILE *f, int hw_id, const char *name,
			   const char *grid, int cols, const char *label,
			   int last)
{
    fprintf(f,
	    "    {\n"
	    "      \"uri\": \"/hmi/footswitch%d\",\n"
	    "      \"id\": %d,\n"
	    "      \"name\": \"%s\",\n"
	    "      \"modes\": \":bypass:toggled:trigger:\",\n"
	    "      \"steps\": [],\n"
	    "      \"max_assigns\": 1,\n"
	    "      \"feedback\": true,\n"
	    "      \"widgets\": [],\n"
	    "      \"looppad_grid\": \"%s\",\n"
	    "      \"looppad_cols\": %d,\n"
	    "      \"looppad_label\": \"%s\"\n"
	    "    }%s\n",
	    hw_id + 1, hw_id, name, grid, cols, label, last ? "" : ",");
}

static int write_descriptor(int pad_on, int lp_on)
{
    char tmp[sizeof(DESCRIPTOR_FILE) + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", DESCRIPTOR_FILE);

    FILE *f = fopen(tmp, "w");
    if (f == NULL)
    {
	fprintf(stderr, "padd: %s: %s -- mod-ui will fall back to "
			"/etc/mod-hardware-descriptor.json\n",
		tmp, strerror(errno));
	return -1;
    }

    fprintf(f,
	    "{\n"
	    "  \"_comment\": \"GENERATED BY padd AT STARTUP -- edits are lost. "
	    "Which surfaces appear is controlled by " PAD_ENABLE_FILE " and "
	    LP_ENABLE_FILE ", both settable from the web UI's settings page. "
	    "See Buildroot/README.md.\",\n"
	    "  \"name\": \"%s\",\n"
	    "  \"model\": \"%s\",\n"
	    /*
	     * platform stays "looppad" on BOTH boards. mod-ui branches on it
	     * (host.py, webserver.py) as a software-family key, not a hardware
	     * model; name and model are display-only, and are the quickest way
	     * to see from a browser which variant a unit decided it is.
	     */
	    "  \"platform\": \"looppad\",\n"
	    "  \"actuators\": [\n",
	    pad_hw_supported ? "Looperlative LP1" : "Looperlative LP1 (Pisound)",
	    pad_hw_supported ? "LP1" : "LP1-PISOUND");

    /*
     * pad_on is pad_enabled, NOT pad_present and NOT pad_hw_supported, and that
     * is deliberate - do not "fix" it. Pad 1-16 are published identically on
     * both boards, inert on the Pisound, because mod-ui's Addressings.load()
     * silently drops any addressing whose actuator uri is missing from this
     * file and the next pedalboard save makes the loss permanent. A pedalboard
     * authored on the LP1 has to survive a round trip through the Pisound box.
     */
    int written = 0;
    int total = (pad_on ? PAD_NBUTTONS : 0) + (lp_on ? LP_NBUTTONS : 0);

    if (pad_on)
    {
	for (int i = 0; i < PAD_NBUTTONS; i++)
	{
	    char name[16], label[8];

	    snprintf(name, sizeof(name), "Pad %d", i + 1);
	    snprintf(label, sizeof(label), "%d", i + 1);
	    write_actuator(f, PAD_HW_BASE + i, name, "LoopPad", 4, label,
			   ++written == total);
	}
    }

    if (lp_on)
    {
	for (int i = 0; i < LP_NBUTTONS; i++)
	{
	    char name[16], label[8];

	    launchpad_index_label(i, label, sizeof(label));
	    snprintf(name, sizeof(name), "LP %s", label);
	    write_actuator(f, LP_HW_BASE + i, name, "Launchpad", LP_COLS, label,
			   ++written == total);
	}
    }

    fprintf(f, "  ]\n}\n");

    int err = ferror(f);
    if (fclose(f) != 0 || err)
    {
	fprintf(stderr, "padd: writing %s failed\n", tmp);
	unlink(tmp);
	return -1;
    }

    /* Rename rather than write in place: mod-ui may be reading it, and a
     * half-written descriptor would leave the device with no HMI at all. */
    if (rename(tmp, DESCRIPTOR_FILE) != 0)
    {
	fprintf(stderr, "padd: rename %s: %s\n", DESCRIPTOR_FILE, strerror(errno));
	unlink(tmp);
	return -1;
    }

    printf("padd: wrote %s (%d actuators: pad %s, launchpad %s)\n",
	   DESCRIPTOR_FILE, total, pad_on ? "on" : "off", lp_on ? "on" : "off");
    fflush(stdout);

    return 0;
}

/*
 * A surface was enabled or disabled. The actuator list has to change, which
 * only a mod-ui restart can pick up, and restarting mod-ui behind a running
 * padd leaves padd holding a dead pty (which it treats as fatal anyway). So
 * hand both restarts to a helper that does them in the right order and let it
 * kill us as part of that -- there is no state here worth preserving across it.
 */
static void request_restart(void)
{
    if (restart_pending)
	return;

    restart_pending = 1;

    printf("padd: HMI config changed, restarting mod-ui and padd\n");
    fflush(stdout);

    pid_t pid = fork();

    if (pid < 0)
    {
	perror("padd: fork");
	restart_pending = 0;
	return;
    }

    if (pid == 0)
    {
	/* Out of padd's process group, so the helper survives padd being
	 * stopped by the very script it is running. */
	setsid();

	/* SIG_IGN survives exec. The helper is a shell script that needs the
	 * exit status of start-stop-daemon, and a shell that cannot reap its
	 * own children does not get one. */
	signal(SIGCHLD, SIG_DFL);

	execl(RESTART_HELPER, RESTART_HELPER, (char *) NULL);
	fprintf(stderr, "padd: exec %s: %s\n", RESTART_HELPER, strerror(errno));
	_exit(127);
    }
}

/* ------------------------------------------------------------------ LEDs -- */

/*
 * Descriptor actuator id N -> a pad button, in pad_led's "virtual" coordinate
 * space (i.e. after pad_set_rotation() has been applied).
 *
 * Pads are numbered in reading order: Pad 1 top-left, 1-2-3-4 across the top
 * row, 5 starting the second row. That is what the web UI's actuator list
 * implies and the only numbering a player can work out by looking at the unit.
 *
 * NOTE THE AXES. On this chassis pad_led's "col" runs VERTICALLY and its "row"
 * runs horizontally -- the obvious `col = N%4, row = N/4` numbers the pads down
 * the first column instead of across the top row. This is a transpose, not a
 * rotation, so pad_set_rotation() cannot express it and it has to live here.
 * pad_set_rotation() remains for how the unit is physically mounted.
 */
static void hw_id_to_colrow(int hw_id, int *col, int *row)
{
    *col = hw_id / 4;
    *row = hw_id % 4;
}

/* Exact inverse of hw_id_to_colrow(). Keep the two together: if they disagree,
 * presses land on a different effect than the LED they lit. */
static int colrow_to_hw_id(int col, int row)
{
    return col * 4 + row;
}

/* "Pad 3" / "LP B5", for logs. */
static void actuator_label(int hw_id, char *buf, size_t buflen)
{
    if (hw_id < LP_HW_BASE)
    {
	snprintf(buf, buflen, "Pad %d", hw_id + 1);
	return;
    }

    char cell[8];
    launchpad_index_label(hw_id - LP_HW_BASE, cell, sizeof(cell));
    snprintf(buf, buflen, "LP %s", cell);
}

/*
 * Is the addressed control currently "on", in the sense the player means?
 *
 * For a bypass addressing the value is the BYPASS state, so it reads inverted:
 * mod-ui's hmi_parameter_set() does `bypassed = bool(value)`, so 1.0 means the
 * effect is switched out and 0.0 means it is running. Getting this backwards
 * gives a pad that is green exactly when the effect is silent, which looks
 * plausible until you listen to it.
 *
 * Any other toggle is read the plain way: at the maximum is on.
 */
static int binding_is_on(const struct binding *b)
{
    if (b->type & FLAG_CONTROL_BYPASS)
	return b->value == 0.0f;

    return fabsf(b->value - b->maximum) < fabsf(b->value - b->minimum);
}

/*
 * 0 unaddressed, 1 on, 2 bypassed. The two surfaces render these with different
 * hardware but the policy is shared, so it is decided once, here.
 */
static int binding_state(int hw_id)
{
    const struct binding *b = &bindings[hw_id];

    if (!b->addressed)
	return 0;

    return binding_is_on(b) ? 1 : 2;
}

static void repaint(int hw_id)
{
    if (hw_id < 0 || hw_id >= NACTUATORS)
	return;

    int state = binding_state(hw_id);

    if (hw_id < LP_HW_BASE)
    {
	/* Writing to the I2C driver when it never initialised is the one way
	 * an absent pad could take the daemon down. */
	if (!pad_present)
	    return;

	int col, row;
	hw_id_to_colrow(hw_id, &col, &row);

	switch (state)
	{
	case 1:  pad_led_set_color(col, row, LED_OFF, LED_BRIGHT, LED_OFF, 0); break;
	case 2:  pad_led_set_color(col, row, LED_BRIGHT, LED_OFF, LED_OFF, 0); break;
	default: pad_led_set_color(col, row, LED_OFF, LED_OFF, LED_OFF, 0); break;
	}

	return;
    }

    /*
     * The Launchpad's wanted state is kept even while it is unplugged, so
     * whatever mod-ui said in the meantime is on screen the moment it comes
     * back -- launchpad_configure() invalidates the shadow, and the next flush
     * paints the lot.
     */
    unsigned char colour = (state == 1) ? LP_COLOR_GREEN
			 : (state == 2) ? LP_COLOR_RED
			 : LP_COLOR_OFF;

    launchpad_set(hw_id - LP_HW_BASE, colour, 0);
    lp_dirty = 1;
}

static void repaint_all(void)
{
    for (int i = 0; i < NACTUATORS; i++)
	repaint(i);
}

static void lp_flush(void)
{
    if (!lp_dirty || !lp_midi_connected(&lp))
	return;

    lp_dirty = 0;
    launchpad_flush(&lp);	/* a failure here has already closed the device */
}

static void clear_all_bindings(void)
{
    memset(bindings, 0, sizeof(bindings));
    repaint_all();
}

/* --------------------------------------------------------------- buttons -- */

static void handle_button(int hw_id, int pressed)
{
    if (hw_id < 0 || hw_id >= NACTUATORS)
	return;

    struct binding *b = &bindings[hw_id];

    if (!b->addressed)
	return;

    int momentary = (b->type & FLAG_CONTROL_MOMENTARY) != 0;
    float target;

    if (momentary)
    {
	/*
	 * Momentary: hold to act. FLAG_CONTROL_REVERSE swaps which end is the
	 * held state (mod-ui's "momentary off" mode).
	 */
	int reverse = (b->type & FLAG_CONTROL_REVERSE) != 0;
	int active = reverse ? !pressed : pressed;
	target = active ? b->maximum : b->minimum;
    }
    else
    {
	/* Latching: act on press, ignore the release. Flip to whichever end
	 * of the range we are not currently nearer to. */
	if (!pressed)
	    return;

	target = (fabsf(b->value - b->maximum) < fabsf(b->value - b->minimum))
		 ? b->minimum : b->maximum;
    }

    /*
     * Repaint immediately rather than waiting for mod-ui to echo the change
     * back. The pad is a physical switch and has to feel like one; if the write
     * is rejected, mod-ui's own control_set will correct us a moment later.
     */
    b->value = target;
    repaint(hw_id);

    hmi_link_send(&hmi, "s %d %f", hw_id, target);
}

/*
 * Runs on the LED thread. Anything slow here delays the pad refresh and steals
 * from an RT-priority thread, so: encode and hand off, nothing more.
 */
static void button_event(int col, int row, int pressed)
{
    if (col < 0 || col > 3 || row < 0 || row > 3)
	return;

    unsigned char ev = (unsigned char) ((col << 4) | (row << 1) | (pressed ? 1 : 0));

    ssize_t n = write(evpipe[1], &ev, 1);
    (void) n;	/* A full pipe means the main loop is wedged; dropping the
		 * event is better than blocking the LED thread on it. */
}

static void drain_button_events(void)
{
    unsigned char buf[64];

    for (;;)
    {
	ssize_t n = read(evpipe[0], buf, sizeof(buf));

	if (n < 0)
	{
	    if (errno == EINTR)
		continue;
	    return;	/* EAGAIN: drained */
	}

	if (n == 0)
	    return;

	for (ssize_t i = 0; i < n; i++)
	{
	    int col = (buf[i] >> 4) & 0x03;
	    int row = (buf[i] >> 1) & 0x03;
	    int pressed = buf[i] & 0x01;

	    handle_button(PAD_HW_BASE + colrow_to_hw_id(col, row), pressed);
	}
    }
}

/* Runs on the main thread, straight out of lp_midi_read(). */
static void lp_note_event(int note, int pressed, void *user)
{
    (void) user;

    int index = launchpad_note_to_index(note);

    /* The top CC row and the right-hand scene column are not addressable. */
    if (index < 0)
	return;

    handle_button(LP_HW_BASE + index, pressed);
}

/* -------------------------------------------------------------- protocol -- */

static int parse_hw_id(const char *s)
{
    char *end = NULL;
    long v = strtol(s, &end, 10);

    if (end == s || v < 0 || v >= NACTUATORS)
	return -1;

    return (int) v;
}

/* The label is only ever logged; quotes were already stripped by the parser. */
static void copy_label(char *dst, size_t dstlen, const char *src)
{
    size_t n = strlen(src);

    if (n >= dstlen)
	n = dstlen - 1;

    memcpy(dst, src, n);
    dst[n] = '\0';
}

/*
 * control_add:
 *   a <hw_id> "<LABEL>" <var_type> "<UNIT>" <value> <max> <min> <steps> <opts>
 *
 * Note the order: value, then MAX, then MIN. It reads backwards and it is easy
 * to swap; mod/hmi.py's send() at the bottom of control_add() is the reference.
 */
static void cmd_control_add(struct hmi_msg *m)
{
    if (m->argc < 7)
    {
	fprintf(stderr, "padd: control_add with %d args, ignoring\n", m->argc);
	return;
    }

    int hw_id = parse_hw_id(m->argv[0]);
    if (hw_id < 0)
	return;

    struct binding *b = &bindings[hw_id];

    b->addressed = 1;
    b->type      = (int) strtol(m->argv[2], NULL, 10);
    b->value     = strtof(m->argv[4], NULL);
    b->maximum   = strtof(m->argv[5], NULL);
    b->minimum   = strtof(m->argv[6], NULL);
    copy_label(b->label, sizeof(b->label), m->argv[1]);

    char who[16];
    actuator_label(hw_id, who, sizeof(who));

    printf("padd: %s <- %s (type 0x%x, value %g, range %g..%g)\n",
	   who, b->label, b->type, b->value, b->minimum, b->maximum);
    fflush(stdout);

    repaint(hw_id);
}

/* control_set: s <hw_id> <value> -- the value changed somewhere else. */
static void cmd_control_set(struct hmi_msg *m)
{
    if (m->argc < 2)
	return;

    int hw_id = parse_hw_id(m->argv[0]);
    if (hw_id < 0 || !bindings[hw_id].addressed)
	return;

    bindings[hw_id].value = strtof(m->argv[1], NULL);
    repaint(hw_id);
}

/* control_rm: d <hw_id> [<hw_id> ...] */
static void cmd_control_rm(struct hmi_msg *m)
{
    for (int i = 0; i < m->argc; i++)
    {
	int hw_id = parse_hw_id(m->argv[i]);
	if (hw_id < 0)
	    continue;

	memset(&bindings[hw_id], 0, sizeof(bindings[hw_id]));
	repaint(hw_id);
    }
}

static void on_message(struct hmi_msg *m, void *user)
{
    (void) user;

    /*
     * Replies to things we sent. Not commands -- acking them would put the two
     * sides in a permanent exchange of acknowledgements.
     */
    if (strcmp(m->cmd, "r") == 0 || strcmp(m->cmd, "resp") == 0)
	return;

    if (strcmp(m->cmd, "a") == 0)
	cmd_control_add(m);
    else if (strcmp(m->cmd, "s") == 0)
	cmd_control_set(m);
    else if (strcmp(m->cmd, "d") == 0)
	cmd_control_rm(m);
    else if (strcmp(m->cmd, "pcl") == 0)
	/* pedalboard_clear. mod-ui sends this immediately after the ping
	 * handshake, so it is also how a mod-ui restart announces itself. */
	clear_all_bindings();

    /*
     * Everything else -- ping, initial state, banks, pedalboard and snapshot
     * listings, tuner, menus, display writes -- gets an unconditional OK. This
     * pad has no screen and no banks, and mod-ui only needs to know the command
     * was received. Answering blind is what keeps the ping alive no matter what
     * else arrives.
     */
    hmi_link_send(&hmi, "r 0");
}

/* -------------------------------------------------------------- hotplug -- */

/*
 * Try to pick up a Launchpad. Configuring it blanks the grid and invalidates
 * the LED shadow, so the follow-up flush repaints every binding we already know
 * about -- including ones mod-ui told us about while the device was unplugged.
 */
static void lp_rescan(void)
{
    if (!lp_enabled || lp_midi_connected(&lp))
	return;

    if (lp_midi_scan(&lp) != 1)
	return;

    if (launchpad_configure(&lp) != 0)
	return;

    lp_dirty = 1;
    lp_flush();
}

static void watch_init(void)
{
    inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);

    if (inotify_fd < 0)
    {
	/* Not fatal: the rescan timer still finds hotplugged devices, and
	 * config changes then wait for the next restart. */
	perror("padd: inotify_init1");
	return;
    }

    wd_config = inotify_add_watch(inotify_fd, CONFIG_DIR,
				  IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE);
    if (wd_config < 0)
	fprintf(stderr, "padd: watch %s: %s\n", CONFIG_DIR, strerror(errno));

    wd_snd = inotify_add_watch(inotify_fd, SND_DIR, IN_CREATE | IN_DELETE);
    if (wd_snd < 0)
	fprintf(stderr, "padd: watch %s: %s\n", SND_DIR, strerror(errno));
}

/*
 * Drain the inotify queue. Which file changed does not matter -- both watches
 * are cheap to act on -- so this only sorts events by watch descriptor.
 */
static void drain_watch_events(int *config_changed, int *snd_changed)
{
    char buf[4096] __attribute__ ((aligned(__alignof__(struct inotify_event))));

    for (;;)
    {
	ssize_t n = read(inotify_fd, buf, sizeof(buf));

	if (n <= 0)
	{
	    if (n < 0 && errno == EINTR)
		continue;
	    return;
	}

	for (char *p = buf; p < buf + n; )
	{
	    const struct inotify_event *ev = (const struct inotify_event *) p;

	    if (ev->wd == wd_config)
		*config_changed = 1;
	    else if (ev->wd == wd_snd)
		*snd_changed = 1;

	    p += sizeof(struct inotify_event) + ev->len;
	}
    }
}

static void config_changed(void)
{
    int pad_on, lp_on;

    read_config(&pad_on, &lp_on);

    if (pad_on == pad_enabled && lp_on == lp_enabled)
	return;		/* something else under /data/config moved */

    /*
     * Adopt the new values before writing. write_descriptor() renames into this
     * very directory, which fires the watch again; without this the next pass
     * would still see a difference and write it a second time.
     */
    pad_enabled = pad_on;
    lp_enabled = lp_on;

    write_descriptor(pad_on, lp_on);
    request_restart();
}

/* ------------------------------------------------------------------ init -- */

static int read_rotation(void)
{
    FILE *f = fopen(ROTATION_FILE, "r");
    if (f == NULL)
	return PAD_ROTATION_0;

    int deg = 0;
    int got = fscanf(f, "%d", &deg);
    fclose(f);

    if (got != 1)
	return PAD_ROTATION_0;

    switch (deg)
    {
    case 0:   return PAD_ROTATION_0;
    case 90:  return PAD_ROTATION_90;
    case 180: return PAD_ROTATION_180;
    case 270: return PAD_ROTATION_270;
    default:
	fprintf(stderr, "padd: %s says %d, expected 0/90/180/270; using 0\n",
		ROTATION_FILE, deg);
	return PAD_ROTATION_0;
    }
}

/*
 * Bring up the pad, if it is wanted and there.
 *
 * A failure here is reported and then ignored. The pad being absent or its I2C
 * bus unavailable must not stop the Launchpad from working, and on a board
 * without the pad hardware at all this is the normal path.
 */
static void pad_start(void)
{
    /*
     * Above the pad_enabled check on purpose, so the log says which of the two
     * reasons applies. This is the gate that keeps the Pisound board out of
     * /dev/mem and off i2c-1 entirely: pad_led_init() is the only path to
     * either, so nothing below here needs a second check.
     */
    if (!pad_hw_supported)
    {
	printf("padd: board variant '%s' has no 4x4 pad; skipping the GPIO 27 "
	       "reset pulse and the i2c-1 probe. Pad 1-16 stay in the "
	       "descriptor, inert, so a shared pedalboard keeps its "
	       "addressings.\n", board_variant);
	return;
    }

    if (!pad_enabled)
    {
	printf("padd: pad disabled in %s\n", PAD_ENABLE_FILE);
	return;
    }

    if (pad_led_init() != 0)
    {
	fprintf(stderr, "padd: pad_led_init failed -- check /dev/i2c-1 and that "
			"this is running as root (the GPIO reset needs /dev/mem). "
			"Continuing without the pad.\n");
	return;
    }

    pad_set_rotation(read_rotation());
    pad_set_button_callback(button_event);

    if (pad_led_start() != 0)
    {
	fprintf(stderr, "padd: pad_led_start failed, continuing without the pad\n");
	pad_led_cleanup();
	return;
    }

    pad_present = 1;
}

static void pad_stop(void)
{
    if (!pad_present)
	return;

    for (int i = 0; i < PAD_NBUTTONS; i++)
    {
	int col, row;
	hw_id_to_colrow(i, &col, &row);
	pad_led_set_color(col, row, LED_OFF, LED_OFF, LED_OFF, 0);
    }
    usleep(20000);		/* let the refresh thread push the dark frame */

    pad_present = 0;
    pad_led_cleanup();
}

/*
 * The selftest's own note handler: light what is pressed, and say so. It
 * deliberately does not go through handle_button(), which needs bindings that
 * only mod-ui can supply.
 */
static void selftest_note(int note, int pressed, void *user)
{
    (void) user;

    int index = launchpad_note_to_index(note);

    if (index < 0)
    {
	printf("padd: launchpad note %d (not on the 8x8 grid)\n", note);
	fflush(stdout);
	return;
    }

    char who[16];
    actuator_label(LP_HW_BASE + index, who, sizeof(who));

    printf("padd: %s (hw_id %d, note %d) %s\n",
	   who, LP_HW_BASE + index, note, pressed ? "down" : "up");
    fflush(stdout);

    launchpad_set(index, pressed ? LP_COLOR_GREEN : LP_COLOR_OFF, 0);
    lp_dirty = 1;
}

/*
 * Hardware check with no MOD stack involved. Walks every LED through the three
 * states this daemon actually uses and reports presses, which is enough to
 * confirm the I2C driver, the GPIO reset, the Launchpad's MIDI path and both
 * coordinate mappings in one go.
 */
static int selftest(void)
{
    static const struct { int r, g, b; unsigned char lp; const char *name; } steps[] = {
	{ LED_BRIGHT, LED_OFF,    LED_OFF, LP_COLOR_RED,   "red (bypassed)" },
	{ LED_OFF,    LED_BRIGHT, LED_OFF, LP_COLOR_GREEN, "green (on)" },
	{ LED_OFF,    LED_OFF,    LED_OFF, LP_COLOR_OFF,   "off (unassigned)" },
    };

    printf("padd: selftest -- pad %s, launchpad %s\n",
	   pad_present ? "present"
			: !pad_hw_supported ? "not on this board"
			: (pad_enabled ? "ABSENT" : "disabled"),
	   lp_midi_connected(&lp) ? "present" : (lp_enabled ? "ABSENT" : "disabled"));
    printf("padd: press buttons to see their name; Ctrl-C to stop\n");

    for (unsigned s = 0; s < sizeof(steps) / sizeof(steps[0]) && running; s++)
    {
	printf("padd: all %s\n", steps[s].name);
	fflush(stdout);

	if (pad_present)
	    for (int i = 0; i < PAD_NBUTTONS; i++)
	    {
		int col, row;
		hw_id_to_colrow(i, &col, &row);
		pad_led_set_color(col, row, steps[s].r, steps[s].g, steps[s].b, 0);
	    }

	for (int i = 0; i < LP_NBUTTONS; i++)
	    launchpad_set(i, steps[s].lp, 0);

	lp_dirty = 1;
	lp_flush();

	sleep(2);
    }

    /* Walk one at a time so the hw_id -> physical button mapping is visible. */
    printf("padd: lighting each actuator in turn\n");

    for (int i = 0; i < NACTUATORS && running; i++)
    {
	char who[16];
	actuator_label(i, who, sizeof(who));

	if (i < LP_HW_BASE)
	{
	    if (!pad_present)
		continue;

	    int col, row;
	    hw_id_to_colrow(i, &col, &row);
	    pad_led_set_color(col, row, LED_OFF, LED_BRIGHT, LED_OFF, 0);
	    printf("padd: %s (hw_id %d, col %d, row %d)\n", who, i, col, row);
	    fflush(stdout);
	    sleep(1);
	    pad_led_set_color(col, row, LED_OFF, LED_OFF, LED_OFF, 0);
	}
	else
	{
	    if (!lp_midi_connected(&lp))
		continue;

	    int index = i - LP_HW_BASE;

	    launchpad_set(index, LP_COLOR_GREEN, 0);
	    lp_dirty = 1;
	    lp_flush();
	    printf("padd: %s (hw_id %d, note %d)\n",
		   who, i, launchpad_index_to_note(index));
	    fflush(stdout);
	    usleep(120000);	/* 64 pads: a full second each is a long wait */
	    launchpad_set(index, LP_COLOR_OFF, 0);
	    lp_dirty = 1;
	    lp_flush();
	}
    }

    printf("padd: press buttons now\n");
    fflush(stdout);

    while (running)
    {
	struct pollfd pfds[1 + LP_MIDI_PORTS];
	int nfds = 0;

	pfds[nfds].fd = evpipe[0];
	pfds[nfds].events = POLLIN;
	nfds++;

	int lp_first = nfds;
	for (int i = 0; i < LP_MIDI_PORTS; i++)
	{
	    int fd = lp_midi_fd(&lp, i);

	    if (fd < 0)
		continue;

	    pfds[nfds].fd = fd;
	    pfds[nfds].events = POLLIN;
	    nfds++;
	}

	if (poll(pfds, nfds, 500) <= 0)
	{
	    lp_rescan();	/* replug should light the grid back up */
	    continue;
	}

	if (pfds[0].revents & POLLIN)
	{
	    unsigned char buf[64];
	    ssize_t n = read(evpipe[0], buf, sizeof(buf));

	    for (ssize_t i = 0; i < (n > 0 ? n : 0); i++)
	    {
		int col = (buf[i] >> 4) & 0x03;
		int row = (buf[i] >> 1) & 0x03;
		int pressed = buf[i] & 0x01;
		int hw_id = PAD_HW_BASE + colrow_to_hw_id(col, row);

		char who[16];
		actuator_label(hw_id, who, sizeof(who));
		printf("padd: %s (hw_id %d, col %d, row %d) %s\n",
		       who, hw_id, col, row, pressed ? "down" : "up");
		fflush(stdout);

		if (pad_present)
		    pad_led_set_color(col, row, LED_OFF,
				      pressed ? LED_BRIGHT : LED_OFF, LED_OFF, 0);
	    }
	}

	for (int i = lp_first; i < nfds; i++)
	{
	    if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR))
	    {
		lp_midi_read(&lp, selftest_note, NULL);
		lp_flush();
		break;
	    }
	}
    }

    return 0;
}

/*
 * Keep off the CPUs reserved for audio.
 *
 * The LED thread runs SCHED_FIFO at the maximum priority and wakes every
 * millisecond to strobe the next column. That is above jackd's -P70, so on a
 * shared core it wins every contest -- a 1 kHz high-priority timer on the audio
 * CPU is a recipe for xruns.
 *
 * cmdline.txt isolates CPU 3 (isolcpus/nohz_full/rcu_nocbs) and jackd's RT
 * threads live there. Rather than hardcode "not 3", read the set the kernel was
 * actually booted with, so this keeps working if that ever changes. If the file
 * is missing or empty -- no isolation configured -- there is nothing to avoid
 * and the default affinity is right.
 */
static void avoid_isolated_cpus(void)
{
    FILE *f = fopen("/sys/devices/system/cpu/isolated", "r");
    if (f == NULL)
	return;

    char spec[128] = { 0 };
    char *got = fgets(spec, sizeof(spec), f);
    fclose(f);

    if (got == NULL)
	return;

    spec[strcspn(spec, "\r\n")] = '\0';

    cpu_set_t isolated;
    CPU_ZERO(&isolated);

    /* Format is a range list, e.g. "3" or "2-3,5". */
    for (char *p = spec; *p != '\0'; )
    {
	char *end = NULL;
	long lo = strtol(p, &end, 10);

	if (end == p)
	    break;

	long hi = lo;
	p = end;

	if (*p == '-')
	{
	    hi = strtol(p + 1, &end, 10);
	    if (end == p + 1)
		break;
	    p = end;
	}

	for (long c = lo; c <= hi && c < CPU_SETSIZE; c++)
	    CPU_SET((int) c, &isolated);

	if (*p == ',')
	    p++;
	else
	    break;
    }

    if (CPU_COUNT(&isolated) == 0)
	return;

    cpu_set_t current;
    CPU_ZERO(&current);

    if (sched_getaffinity(0, sizeof(current), &current) != 0)
    {
	perror("padd: sched_getaffinity");
	return;
    }

    cpu_set_t allowed;
    CPU_ZERO(&allowed);

    for (int c = 0; c < CPU_SETSIZE; c++)
	if (CPU_ISSET(c, &current) && !CPU_ISSET(c, &isolated))
	    CPU_SET(c, &allowed);

    /* Every CPU is isolated: stay where we are rather than pin to nothing. */
    if (CPU_COUNT(&allowed) == 0)
    {
	fprintf(stderr, "padd: all CPUs isolated (%s), leaving affinity alone\n",
		spec);
	return;
    }

    if (sched_setaffinity(0, sizeof(allowed), &allowed) != 0)
	perror("padd: sched_setaffinity");
    else
	printf("padd: avoiding isolated CPUs (%s), running on %d CPU(s)\n",
	       spec, CPU_COUNT(&allowed));
}

static void usage(const char *argv0)
{
    fprintf(stderr,
	    "usage: %s [--selftest] [--port PATH]\n"
	    "\n"
	    "  --selftest   exercise the LEDs and print button presses, then exit\n"
	    "  --port PATH  symlink to create for mod-ui (default %s)\n"
	    "\n"
	    "Which surfaces are enabled comes from %s and %s\n"
	    "(one digit each, default on). The actuator list mod-ui reads is\n"
	    "generated into %s at startup.\n",
	    argv0, HMI_PORT, PAD_ENABLE_FILE, LP_ENABLE_FILE, DESCRIPTOR_FILE);
}

int main(int argc, char **argv)
{
    const char *port = HMI_PORT;
    int do_selftest = 0;

    for (int i = 1; i < argc; i++)
    {
	if (strcmp(argv[i], "--selftest") == 0)
	{
	    do_selftest = 1;
	}
	else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc)
	{
	    port = argv[++i];
	}
	else
	{
	    usage(argv[0]);
	    return 1;
	}
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);	/* a closed pty must not kill the daemon */
    signal(SIGCHLD, SIG_IGN);	/* the restart helper is never waited for */

    /* Before pad_led_start(): threads inherit the affinity of their creator,
     * and it is the LED thread this is really meant to constrain. */
    avoid_isolated_cpus();

    if (pipe2(evpipe, O_NONBLOCK | O_CLOEXEC) < 0)
    {
	perror("padd: pipe2");
	return 1;
    }

    read_variant();
    read_config(&pad_enabled, &lp_enabled);
    lp_midi_init(&lp);
    launchpad_invalidate();

    pad_start();
    lp_rescan();

    repaint_all();		/* everything dark until mod-ui says otherwise */
    lp_flush();

    if (do_selftest)
    {
	int rv = selftest();
	lp_midi_close(&lp);
	pad_stop();
	return rv;
    }

    /*
     * Before hmi_link_open(), so the descriptor is on disk well before S66modui
     * runs a few scripts later. mod-ui reads it once and never again.
     */
    write_descriptor(pad_enabled, lp_enabled);

    watch_init();

    int timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (timer_fd >= 0)
    {
	struct itimerspec its = {
	    .it_interval = { .tv_sec = RESCAN_INTERVAL_SEC, .tv_nsec = 0 },
	    .it_value    = { .tv_sec = RESCAN_INTERVAL_SEC, .tv_nsec = 0 },
	};

	if (timerfd_settime(timer_fd, 0, &its, NULL) != 0)
	{
	    perror("padd: timerfd_settime");
	    close(timer_fd);
	    timer_fd = -1;
	}
    }
    else
	perror("padd: timerfd_create");

    if (hmi_link_open(&hmi, port) != 0)
    {
	lp_midi_close(&lp);
	pad_stop();
	return 1;
    }

    printf("padd: ready, waiting for mod-ui on %s\n", port);
    fflush(stdout);

    int rv = 0;

    while (running)
    {
	struct pollfd pfds[4 + LP_MIDI_PORTS];
	int nfds = 0;
	int slot_hmi, slot_btn, slot_watch = -1, slot_timer = -1;
	int slot_lp[LP_MIDI_PORTS];

	slot_hmi = nfds;
	pfds[nfds].fd = hmi.fd;
	pfds[nfds].events = POLLIN;
	nfds++;

	slot_btn = nfds;
	pfds[nfds].fd = evpipe[0];
	pfds[nfds].events = POLLIN;
	nfds++;

	if (inotify_fd >= 0)
	{
	    slot_watch = nfds;
	    pfds[nfds].fd = inotify_fd;
	    pfds[nfds].events = POLLIN;
	    nfds++;
	}

	if (timer_fd >= 0)
	{
	    slot_timer = nfds;
	    pfds[nfds].fd = timer_fd;
	    pfds[nfds].events = POLLIN;
	    nfds++;
	}

	/* Both Launchpad ports: which one carries the grid is a device quirk
	 * that lp_midi sorts out for itself. */
	for (int i = 0; i < LP_MIDI_PORTS; i++)
	{
	    int fd = lp_midi_fd(&lp, i);

	    slot_lp[i] = -1;

	    if (fd < 0)
		continue;

	    slot_lp[i] = nfds;
	    pfds[nfds].fd = fd;
	    pfds[nfds].events = POLLIN;
	    nfds++;
	}

	int n = poll(pfds, nfds, -1);

	if (n < 0)
	{
	    if (errno == EINTR)
		continue;
	    perror("padd: poll");
	    rv = 1;
	    break;
	}

	/*
	 * Buttons first. If several are ready, a press that is already in the
	 * pipe should not wait behind a burst of protocol traffic.
	 */
	if (pfds[slot_btn].revents & POLLIN)
	    drain_button_events();

	/* One drain covers every port, so just decide whether any is ready. */
	for (int i = 0; i < LP_MIDI_PORTS; i++)
	{
	    if (slot_lp[i] < 0)
		continue;

	    if (pfds[slot_lp[i]].revents & (POLLIN | POLLHUP | POLLERR))
	    {
		lp_midi_read(&lp, lp_note_event, NULL);
		break;
	    }
	}

	if (slot_watch >= 0 && (pfds[slot_watch].revents & POLLIN))
	{
	    int cfg = 0, snd = 0;

	    drain_watch_events(&cfg, &snd);

	    if (snd)
		lp_rescan();

	    if (cfg)
		config_changed();
	}

	if (slot_timer >= 0 && (pfds[slot_timer].revents & POLLIN))
	{
	    uint64_t ticks;
	    ssize_t got = read(timer_fd, &ticks, sizeof(ticks));
	    (void) got;

	    lp_rescan();
	}

	if (pfds[slot_hmi].revents & (POLLIN | POLLHUP | POLLERR))
	{
	    if (hmi_link_read(&hmi, on_message, NULL) != 0)
	    {
		fprintf(stderr, "padd: link failed, exiting\n");
		rv = 1;
		break;
	    }
	}

	/* One write per loop pass rather than one per repaint: a pedalboard
	 * load can touch every binding, and that is 64 pads' worth of SysEx
	 * best sent as three messages instead of sixty-four. */
	lp_flush();
    }

    printf("padd: shutting down\n");

    if (lp_midi_connected(&lp))
    {
	for (int i = 0; i < LP_NBUTTONS; i++)
	    launchpad_set(i, LP_COLOR_OFF, 0);

	lp_dirty = 1;
	lp_flush();
	lp_midi_close(&lp);
    }

    pad_stop();

    if (timer_fd >= 0)
	close(timer_fd);
    if (inotify_fd >= 0)
	close(inotify_fd);

    hmi_link_close(&hmi, port);

    return rv;
}

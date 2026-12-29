/*
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This header file is part of padd, which is licensed under LGPL-2.1 or later.
 *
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
#include <time.h>
#include <dirent.h>
#include <sys/inotify.h>
#include <sys/timerfd.h>
#include <sys/stat.h>
#include <sys/mman.h>

#include "pad_led.h"
#include "hmi_link.h"
#include "lp_midi.h"
#include "launchpad.h"
#include "sysmsg.h"
#include "lp1_shm.h"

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
#define BANK_FILE		CONFIG_DIR "/pad_bank"
#define TRACE_BUTTONS_FILE	CONFIG_DIR "/trace_buttons"
#define DESCRIPTOR_FILE		CONFIG_DIR "/mod-hardware-descriptor.json"
#ifndef RESTART_HELPER
#define RESTART_HELPER		"/usr/bin/looppad-hmi-restart"
#endif

/*
 * WiFi AP mode, the same as pusalp1 does it in pusa mode: hold the bank button
 * for AP_HOLD_MS and release it. The network work is all in the helper script.
 * The mark lives in /run (tmpfs) so the boot reset runs once per boot and not
 * on every padd restart. See looppad-wifi.
 */
#ifndef WIFI_HELPER
#define WIFI_HELPER		"/usr/bin/looppad-wifi"
#endif
#ifndef WIFI_RESET_MARK
#define WIFI_RESET_MARK		"/run/looppad-wifi-reset"
#endif
#define AP_HOLD_MS		3000

/*
 * Which board this is: "lp1" or "pisound", written by /etc/init.d/S06boardvariant
 * early in boot. The Pisound board has no 4x4 pad at all.
 */
#ifndef VARIANT_FILE
#define VARIANT_FILE		"/run/looppad-variant"
#endif
#define HAT_PRODUCT_FILE	"/proc/device-tree/hat/product"

#define SND_DIR			"/dev/snd"

/*
 * Read by jackd's ALSA MIDI bridge, written by write_midi_ignore(). Not under
 * CONFIG_DIR: this is runtime state that must not survive a reboot, and /data
 * is the one filesystem that does.
 */
#ifndef MIDI_IGNORE_FILE
#define MIDI_IGNORE_FILE	"/run/looppad-midi-ignore"
#endif

#define PAD_NBUTTONS		16
#define PAD_HW_BASE		0
#define LP_HW_BASE		PAD_NBUTTONS
#define NACTUATORS		(PAD_NBUTTONS + LP_NBUTTONS)	/* 80 */

/* Hotplug backstop, in case the /dev/snd watch misses something. */
#define RESCAN_INTERVAL_SEC	2

/* Half-period of a blinking LED. Matches the LP1's own Launchpad driver. */
#define BLINK_INTERVAL_MS	250

/*
 * How often the LP1 plugin's LED segment is checked while that plugin owns the
 * pad. Nothing signals us when its update counter moves, so this is the whole
 * latency budget for everything it draws. 10 ms is what PADD-BANKS-PLAN.md
 * specified and is comfortably shorter than the plugin's own 50 ms idle pass,
 * so the pad shows a track state change within one of the plugin's frames.
 * It costs nothing in the default bank, where the poll still blocks.
 */
#define LP1_LED_POLL_MS		10

/*
 * The snd-virmidi loopback that unaddressed button presses go out on, matched
 * in /proc/asound/cards the same way the Launchpad is. S45sound loads the
 * module; if it is absent nothing here fails, the presses simply go nowhere.
 *
 * The name must NOT contain "launchpad". padd writes that token into
 * /run/looppad-midi-ignore to keep the real device out of the JACK graph, and
 * the patched jackd bridge matches it as a substring of the ALSA sequencer
 * client name -- so a virtual port named after the Launchpad would hide itself
 * from the very graph it exists to reach.
 */
#define VMIDI_DEVICE_MATCH	"VirMIDI"

/* Intensity levels understood by pad_led_set_color(): 0 off, 1 dim, 2 bright. */
#define LED_OFF			0
#define LED_DIM			1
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

/*
 * Write end of the virtual MIDI port. Presses of buttons that no plugin has
 * claimed go out here as ordinary notes, which is what lets one Launchpad be
 * both a control surface and the LP1's grid: mod-ui owns the pads that are
 * addressed, and everything else reaches the looper as MIDI.
 *
 * Write only, so it needs no poll slot and no parser -- padd never reads it.
 */
static int vmidi_fd = -1;

/* Button events cross from the LED thread to the poll loop through here. */
static int evpipe[2] = { -1, -1 };

static int inotify_fd = -1;
static int wd_config = -1;
static int wd_snd = -1;

static int restart_pending = 0;

/* hostapd is running: the bank LED blinks. Checked on the rescan timer. */
static int wifi_ap_active = 0;

/* The bank button acts on release, so a long hold can mean AP mode instead. */
static int bank_btn_held = 0;
static struct timespec bank_btn_press_time;

static volatile sig_atomic_t running = 1;

/* --------------------------------------------------------- bank support -- */

/* Bank numbers and their LED colors (RGB 0-2: off, dim, bright)
 * Must match bank_colors[] in lv2lp1.c */
enum {
    BANK_0_BLUE = 0,     /* 0: Blue - LP1 plugin */
    BANK_1_YELLOW,       /* 1: Yellow - LP1 plugin */
    BANK_2_MAGENTA,      /* 2: Magenta - mod-host (default) */
    BANK_3_CYAN,         /* 3: Cyan - LP1 plugin */
    BANK_4_ORANGE,       /* 4: Orange - LP1 plugin */
    BANK_5_PEACH,        /* 5: Peach - LP1 plugin */
    BANK_6_GREEN,        /* 6: Green - LP1 plugin */
    BANK_7_RED,          /* 7: Red - LP1 plugin */
    NUM_BANKS
};

static const struct {
    uint8_t r, g, b;
} bank_colors[NUM_BANKS] = {
    [BANK_0_BLUE]    = { 0, 0, 2 },  /* Blue */
    [BANK_1_YELLOW]  = { 2, 2, 0 },  /* Yellow */
    [BANK_2_MAGENTA] = { 2, 0, 2 },  /* Magenta */
    [BANK_3_CYAN]    = { 0, 2, 2 },  /* Cyan */
    [BANK_4_ORANGE]  = { 2, 1, 0 },  /* Orange */
    [BANK_5_PEACH]   = { 2, 1, 1 },  /* Peach */
    [BANK_6_GREEN]   = { 0, 2, 0 },  /* Green */
    [BANK_7_RED]     = { 2, 0, 0 },  /* Red */
};

static int active_bank = BANK_2_MAGENTA;  /* Default to mod-host bank */
static int selecting_bank_mode = 0;       /* Flag: in bank selection mode */

/* Bit per hw_id whose press was consumed by bank selection, so the release that
 * pairs with it can be swallowed too. See drain_button_events(). */
static unsigned int bank_press_consumed = 0;

/* Shared memory for LP1 plugin communication */
static int pad_events_shm_fd = -1;
static struct lp1_pad_events_shm *pad_events_shm = NULL;
static int pad_leds_shm_fd = -1;
static struct lp1_pad_leds *pad_leds_shm = NULL;
static uint32_t pad_leds_last_counter = 0;

/* ------------------------------------------------- shared memory setup -- */

/*
 * Create and initialize shared memory segments for LP1 plugin communication.
 * Called during startup. Failures are non-fatal - padd will run in mod-host-only
 * mode without LP1 plugin support.
 */
static void init_lp1_shm(void)
{
    /* Clean up any stale shared memory segments from previous runs */
    shm_unlink("/lp1_pad_events");
    shm_unlink("/lp1_pad_leds");

    /* Create pad events shared memory (padd → LP1 plugin) */
    pad_events_shm_fd = shm_open("/lp1_pad_events",
				  O_CREAT | O_RDWR | O_EXCL,
				  0666);
    if (pad_events_shm_fd < 0)
    {
	perror("padd: shm_open lp1_pad_events");
	goto skip_events;
    }

    if (ftruncate(pad_events_shm_fd, sizeof(struct lp1_pad_events_shm)) < 0)
    {
	perror("padd: ftruncate lp1_pad_events");
	close(pad_events_shm_fd);
	pad_events_shm_fd = -1;
	shm_unlink("/lp1_pad_events");
	goto skip_events;
    }

    pad_events_shm = mmap(NULL, sizeof(struct lp1_pad_events_shm),
			  PROT_READ | PROT_WRITE, MAP_SHARED,
			  pad_events_shm_fd, 0);
    if (pad_events_shm == MAP_FAILED)
    {
	perror("padd: mmap lp1_pad_events");
	close(pad_events_shm_fd);
	pad_events_shm_fd = -1;
	pad_events_shm = NULL;
	shm_unlink("/lp1_pad_events");
	goto skip_events;
    }

    /* Initialize the structure */
    memset(pad_events_shm, 0, sizeof(*pad_events_shm));
    pad_events_shm->magic = LP1_SHM_MAGIC;
    pad_events_shm->version = LP1_SHM_VERSION;

    /* Initialize mutex with PTHREAD_PROCESS_SHARED */
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    pthread_mutex_init(&pad_events_shm->mutex, &attr);
    pthread_mutexattr_destroy(&attr);

    printf("padd: LP1 pad events shared memory created\n");

skip_events:
    /* Create pad LEDs shared memory (LP1 plugin → padd) */
    pad_leds_shm_fd = shm_open("/lp1_pad_leds",
				O_CREAT | O_RDWR | O_EXCL,
				0666);
    if (pad_leds_shm_fd < 0)
    {
	perror("padd: shm_open lp1_pad_leds");
	return;
    }

    if (ftruncate(pad_leds_shm_fd, sizeof(struct lp1_pad_leds)) < 0)
    {
	perror("padd: ftruncate lp1_pad_leds");
	close(pad_leds_shm_fd);
	pad_leds_shm_fd = -1;
	shm_unlink("/lp1_pad_leds");
	return;
    }

    pad_leds_shm = mmap(NULL, sizeof(struct lp1_pad_leds),
			PROT_READ | PROT_WRITE, MAP_SHARED,
			pad_leds_shm_fd, 0);
    if (pad_leds_shm == MAP_FAILED)
    {
	perror("padd: mmap lp1_pad_leds");
	close(pad_leds_shm_fd);
	pad_leds_shm_fd = -1;
	pad_leds_shm = NULL;
	shm_unlink("/lp1_pad_leds");
	return;
    }

    /* Initialize the structure */
    memset(pad_leds_shm, 0, sizeof(*pad_leds_shm));
    pad_leds_shm->magic = LP1_SHM_MAGIC;
    pad_leds_shm->version = LP1_SHM_VERSION;

    printf("padd: LP1 pad LEDs shared memory created\n");
}

/*
 * Write a pad button scancode to the LP1 plugin shared memory queue.
 * Called when a button event occurs in a non-mod-host bank.
 */
static void send_pad_scancode(int pad_position, int pressed)
{
    if (pad_events_shm == NULL)
	return;  /* Shared memory not available */

    if (pad_position < 0 || pad_position > 14)
	return;  /* Invalid position (15 is bank toggle, handled separately) */

    /* Generate note number: pad_position + active_bank × 16 */
    int note_number = pad_position + active_bank * 16;

    /* Create scancode with pressed/released prefix */
    uint32_t scancode = (pressed ? LPPAD_SCANCODE_PRESSED : LPPAD_SCANCODE_RELEASED)
			| (note_number & 0x7F);

    /* Write to ring buffer under mutex */
    pthread_mutex_lock(&pad_events_shm->mutex);

    uint32_t next_head = (pad_events_shm->head + 1) % LP1_PAD_EVENTS_QUEUE_SIZE;

    /* Check for overflow - if queue is full, drop oldest entry */
    if (next_head == pad_events_shm->tail)
    {
	/* Queue full: advance tail to drop oldest */
	pad_events_shm->tail = (pad_events_shm->tail + 1) % LP1_PAD_EVENTS_QUEUE_SIZE;
    }

    /* Write scancode and advance head */
    pad_events_shm->scancodes[pad_events_shm->head] = scancode;
    pad_events_shm->head = next_head;

    pthread_mutex_unlock(&pad_events_shm->mutex);
}

/*
 * Clean up shared memory segments during shutdown.
 */
static void cleanup_lp1_shm(void)
{
    if (pad_events_shm != NULL)
    {
	pthread_mutex_destroy(&pad_events_shm->mutex);
	munmap(pad_events_shm, sizeof(*pad_events_shm));
	pad_events_shm = NULL;
    }
    if (pad_events_shm_fd >= 0)
    {
	close(pad_events_shm_fd);
	shm_unlink("/lp1_pad_events");
	pad_events_shm_fd = -1;
    }

    if (pad_leds_shm != NULL)
    {
	munmap(pad_leds_shm, sizeof(*pad_leds_shm));
	pad_leds_shm = NULL;
    }
    if (pad_leds_shm_fd >= 0)
    {
	close(pad_leds_shm_fd);
	shm_unlink("/lp1_pad_leds");
	pad_leds_shm_fd = -1;
    }
}

/* ---------------------------------------------------------------- config -- */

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
 * Read the active bank from config file, defaulting to BANK_2_MAGENTA
 * (mod-host) if the file doesn't exist.
 */
static int read_bank(void)
{
    FILE *f = fopen(BANK_FILE, "r");
    if (f == NULL)
	return BANK_2_MAGENTA;

    int bank = BANK_2_MAGENTA;
    int got = fscanf(f, "%d", &bank);
    fclose(f);

    if (got != 1 || bank < 0 || bank >= NUM_BANKS)
	return BANK_2_MAGENTA;

    return bank;
}

/*
 * Save the active bank to config file for persistence across reboots.
 */
static void write_bank(int bank)
{
    if (bank < 0 || bank >= NUM_BANKS)
	return;

    FILE *f = fopen(BANK_FILE, "w");
    if (f == NULL)
	return;

    fprintf(f, "%d\n", bank);
    fclose(f);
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

/*
 * Off unless /data/config/trace_buttons says otherwise. When a press does not
 * reach the plugin there are three places it can die -- the Launchpad MIDI
 * read, this process, or everything downstream of the pty -- and from the
 * outside they are indistinguishable: the button simply does nothing. This
 * logs both ends of padd's own path so the three can be told apart by counting.
 *
 * Deliberately not a compile-time flag. The failure is intermittent, so it has
 * to be switchable on a box that is already misbehaving, without a rebuild.
 */
static int trace_buttons = 0;

static void read_config(int *pad_on, int *lp_on)
{
    *pad_on = read_flag(PAD_ENABLE_FILE, 1);
    *lp_on  = read_flag(LP_ENABLE_FILE, 1);
    trace_buttons = read_flag(TRACE_BUTTONS_FILE, 0);
    active_bank = read_bank();  /* Load persisted bank */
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
 *
 * "widgets": ["led"] is what lets a plugin colour one of these buttons. mod-ui
 * turns that list into the caps bitmask it passes to mod-host's hmi_map, which
 * reaches the plugin as LV2_HMI_AddressingInfo.caps; an empty list means caps
 * is 0 and a well-behaved plugin does not try. The colour itself comes back
 * over /sys_msgs rather than the pty -- see sysmsg.h for why there are two
 * channels at all.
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
	    "      \"widgets\": [\"led\"],\n"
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
 * Tell jackd which MIDI devices it must not touch.
 *
 * The Launchpad has two mutually exclusive jobs. As a control surface it is ours:
 * we hold its rawmidi device open and drive the grid over it, and it must not
 * also turn up in the pedalboard as an instrument input. Switched off as a
 * control surface, it is an ordinary USB MIDI device and should behave like one.
 *
 * Exclusive rawmidi access does not decide this by itself -- whoever opens the
 * device first wins, and if jackd's ALSA MIDI bridge wins, our open fails with
 * EBUSY and the grid quietly stops working. S59padd runs before S60jackd so we
 * win at boot, but a Launchpad plugged in later is a race. Stating the exclusion
 * in a file settles it in one direction, every time. The patched bridge reads
 * this file before it registers a port; see board/looppad_jack/patches/jack2.
 *
 * Always written, including empty, so the file's contents are the whole story
 * and a stale one from a previous boot is never mistaken for current policy.
 */
static void write_midi_ignore(int lp_on)
{
    char tmp[sizeof(MIDI_IGNORE_FILE) + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", MIDI_IGNORE_FILE);

    FILE *f = fopen(tmp, "w");

    if (f == NULL)
    {
	/*
	 * Not fatal. Losing this only costs us the guarantee: the rawmidi open
	 * still excludes one side or the other, it just depends on who got
	 * there first.
	 */
	fprintf(stderr, "padd: %s: %s -- the Launchpad may also appear as a "
			"JACK MIDI device\n",
		tmp, strerror(errno));
	return;
    }

    fprintf(f, "# Written by padd. MIDI devices the jackd ALSA seq bridge\n"
	       "# must leave alone, one case-insensitive substring per line,\n"
	       "# matched against the ALSA sequencer client name.\n");

    if (lp_on)
	fprintf(f, "%s\n", LP_DEVICE_MATCH);

    if (fclose(f) != 0)
    {
	fprintf(stderr, "padd: %s: %s\n", tmp, strerror(errno));
	unlink(tmp);
	return;
    }

    if (rename(tmp, MIDI_IGNORE_FILE) != 0)
    {
	fprintf(stderr, "padd: rename %s: %s\n", MIDI_IGNORE_FILE, strerror(errno));
	unlink(tmp);
	return;
    }

    printf("padd: wrote %s (launchpad %s)\n",
	   MIDI_IGNORE_FILE, lp_on ? "reserved for the HMI" : "available as MIDI");
    fflush(stdout);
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

/* ------------------------------------------------------------------ WiFi -- */

/*
 * Run looppad-wifi detached, the same way as the restart helper: it can take
 * seconds and padd never waits for it (SIGCHLD is ignored, so no zombie).
 */
static void spawn_wifi_helper(const char *arg)
{
    printf("padd: %s %s\n", WIFI_HELPER, arg);
    fflush(stdout);

    pid_t pid = fork();

    if (pid < 0)
    {
	perror("padd: fork");
	return;
    }

    if (pid == 0)
    {
	setsid();
	signal(SIGCHLD, SIG_DFL);

	execl(WIFI_HELPER, WIFI_HELPER, arg, (char *) NULL);
	fprintf(stderr, "padd: exec %s: %s\n", WIFI_HELPER, strerror(errno));
	_exit(127);
    }
}

/*
 * AP mode lasts until the next reboot: the first padd of each boot puts WiFi
 * back into client mode. Later padd restarts (looppad-hmi-restart after a
 * Control Surfaces change) find the mark and leave the AP alone.
 */
static void wifi_boot_reset(void)
{
    int fd = open(WIFI_RESET_MARK, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);

    if (fd < 0)
    {
	if (errno != EEXIST)
	    fprintf(stderr, "padd: %s: %s\n", WIFI_RESET_MARK, strerror(errno));
	return;
    }

    close(fd);
    spawn_wifi_helper("boot-reset");
}

/* Is hostapd running? A /proc scan rather than forking pgrep every tick. */
static int hostapd_running(void)
{
    DIR *d = opendir("/proc");

    if (d == NULL)
	return 0;

    struct dirent *de;
    int found = 0;

    while (!found && (de = readdir(d)) != NULL)
    {
	if (de->d_name[0] < '1' || de->d_name[0] > '9')
	    continue;

	char path[sizeof(de->d_name) + 16];
	char comm[32];

	snprintf(path, sizeof(path), "/proc/%s/comm", de->d_name);

	int fd = open(path, O_RDONLY | O_CLOEXEC);

	if (fd < 0)
	    continue;

	ssize_t n = read(fd, comm, sizeof(comm) - 1);

	close(fd);

	if (n > 0)
	{
	    comm[n] = '\0';
	    found = (strcmp(comm, "hostapd\n") == 0);
	}
    }

    closedir(d);
    return found;
}

/* The bank LED picks up the change at the end of the loop pass. */
static void wifi_ap_check(void)
{
    int ap = hostapd_running();

    if (ap != wifi_ap_active)
    {
	wifi_ap_active = ap;
	printf("padd: WiFi AP mode %s\n", ap ? "on" : "off");
	fflush(stdout);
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

    /*
     * A trigger has no off state. It is an action, not a switch: the port sits
     * at its default and pulses to the maximum for one process callback, so
     * asking binding_is_on() gives "off" for all but a millisecond of its life
     * and the pad sits red as though the effect were bypassed. Report it as on,
     * so an addressed trigger looks available rather than broken.
     *
     * A plugin that drives this pad itself through LV2_HMI__WidgetControl
     * overrides the colour anyway; this is only the default for one that does
     * not.
     */
    if (b->type & FLAG_CONTROL_TRIGGER)
	return 1;

    return binding_is_on(b) ? 1 : 2;
}

/*
 * What an actuator should be showing, as 8-bit RGB plus a blink flag.
 *
 * Two things can want a pad, and they are strictly ordered:
 *
 *   1. a plugin that has painted it through /sys_msgs        (hmi_led, below)
 *   2. otherwise the binding policy above, green/red/dark    (binding_state)
 *
 * A plugin only ever gets a say about an actuator it is addressed to, because
 * mod-host will not hand it an addressing handle otherwise, and it must stop
 * having one the moment the addressing goes away -- hence led_clear_hmi().
 *
 * RGB rather than the palette because the LP1's own scheme encodes track
 * selection as brightness on top of state-as-colour, and the palette cannot
 * express that. pusalp1 does the same.
 */
struct led_rgb {
    unsigned char r, g, b;
    int		  blink;
};

/* 1 shows the colour, 0 shows dark. Flipped by blink_tick() every 250 ms. */
static int blink_phase = 1;

/* Valid only while .valid is set; cleared on unassign and on any rebinding. */
static struct {
    int			valid;
    struct led_rgb	c;
} hmi_led[NACTUATORS];

static int led_desired(int hw_id, struct led_rgb *out)
{
    if (hmi_led[hw_id].valid)
    {
	*out = hmi_led[hw_id].c;
	return 1;
    }

    switch (binding_state(hw_id))
    {
    case 1:
	*out = (struct led_rgb) { 0, 255, 0, 0 };	/* on	     */
	return 1;
    case 2:
	*out = (struct led_rgb) { 255, 0, 0, 0 };	/* bypassed  */
	return 1;
    default:
	*out = (struct led_rgb) { 0, 0, 0, 0 };		/* unaddressed */
	return 0;
    }
}

/*
 * The pad's channels are three levels, not 256. Quantise explicitly: a >> 7
 * would map 255 to 1 and collapse the surface to lit/dark, losing exactly the
 * brightness distinction the RGB path exists to carry.
 */
static int pad_intensity(unsigned char v)
{
    if (v >= 255)
	return LED_BRIGHT;

    return v ? LED_DIM : LED_OFF;
}

static void repaint(int hw_id)
{
    if (hw_id < 0 || hw_id >= NACTUATORS)
	return;

    /* Position 15 is reserved for bank indicator, never repaint it */
    if (hw_id == 15)
	return;

    struct led_rgb c;

    led_desired(hw_id, &c);

    if (hw_id < LP_HW_BASE)
    {
	/* Writing to the I2C driver when it never initialised is the one way
	 * an absent pad could take the daemon down. */
	if (!pad_present)
	    return;

	int col, row;
	hw_id_to_colrow(hw_id, &col, &row);

	pad_led_set_color(col, row,
			  pad_intensity(c.r), pad_intensity(c.g), pad_intensity(c.b),
			  c.blink);
	return;
    }

    /*
     * The Launchpad's wanted state is kept even while it is unplugged, so
     * whatever mod-ui said in the meantime is on screen the moment it comes
     * back -- launchpad_configure() invalidates the shadow, and the next flush
     * paints the lot.
     *
     * Blinking is ours, not the device's. The Mini MK3 has a Flashing lighting
     * type, but it alternates between two PALETTE entries, so it cannot be
     * combined with the RGB writes the LP1's colour scheme needs -- and asking
     * it to alternate with LP_COLOR_OFF does not visibly flash in any case.
     * Toggling here costs one timerfd and works the same for both paths. The
     * LP1's own launchpad.c does the same thing for the same reason.
     */
    unsigned char r = c.r, g = c.g, b = c.b;

    if (c.blink && !blink_phase)
	r = g = b = 0;

    /* RGB natively: the MK3 takes it (lighting type 3) and the palette cannot
     * carry brightness, which is half of what the LP1's scheme says. */
    launchpad_set_rgb(hw_id - LP_HW_BASE, r, g, b);
    lp_dirty = 1;
}

/*
 * Flip the blink phase and repaint whatever is blinking.
 *
 * Only the Launchpad participates: the 4x4 pad's own controller does the
 * blinking in hardware from pad_led_set_color()'s last argument, so its pads
 * are already handled and must not be repainted on the phase.
 */
static void blink_tick(void)
{
    blink_phase = !blink_phase;

    for (int i = LP_HW_BASE; i < NACTUATORS; i++)
    {
	struct led_rgb c;

	led_desired(i, &c);

	if (c.blink)
	    repaint(i);
    }
}

static void repaint_all(void)
{
    for (int i = 0; i < NACTUATORS; i++)
	repaint(i);
}

/*
 * Position 15, the bank button: the active bank's colour, blinking (in the pad
 * controller) while WiFi is in AP mode. Callers check pad_present.
 */
static void paint_bank_led(void)
{
    pad_led_set_color(3, 3,
		      bank_colors[active_bank].r,
		      bank_colors[active_bank].g,
		      bank_colors[active_bank].b,
		      wifi_ap_active);
}

/*
 * Poll LP1 plugin LED feedback via shared memory and update pad LEDs.
 * Only active in non-mod-host banks when not in bank selection mode.
 */
static void poll_lp1_leds(void)
{
    if (!pad_present || pad_leds_shm == NULL)
	return;

    /* Don't override bank selection mode or mod-host bank */
    if (selecting_bank_mode || active_bank == BANK_2_MAGENTA)
	return;

    /* Check if LED pattern has been updated by plugin */
    if (pad_leds_shm->update_counter == pad_leds_last_counter)
	return;  /* No change */

    pad_leds_last_counter = pad_leds_shm->update_counter;

    /* Update LEDs for positions 0-14 (position 15 is reserved for bank indicator) */
    for (int i = 0; i < LP1_PAD_LEDS_COUNT; i++)
    {
	struct lp1_led_state *led = &pad_leds_shm->leds[i];
	int col = i & 3;
	int row = i / 4;

	pad_led_set_color(col, row, led->red, led->green, led->blue, led->blink);
    }

    /* Always maintain position 15 as bank indicator when not in bank mode */
    paint_bank_led();
}

/*
 * Update bank-related LEDs on the pad:
 * - Position 15: ALWAYS shows current bank color (when NOT in bank mode)
 * - Positions 8-14 (rows 2-3): show all 8 bank colors when in bank selection mode
 * - Layout matches pusalp1: right-to-left, bottom 2 rows
 */
static void update_bank_leds(void)
{
    if (!pad_present)
	return;

    if (selecting_bank_mode)
    {
	/* Show all 8 bank colors on bottom 2 rows (rows 2-3), right to left
	 * Match pusalp1: iterate row then col, call with (row, col) */
	int bank = 0;
	for (int row = 3; row >= 2; row--)
	{
	    for (int col = 3; col >= 0; col--)
	    {
		pad_led_set_color(row, col,
				  bank_colors[bank].r,
				  bank_colors[bank].g,
				  bank_colors[bank].b,
				  0);  /* no blink */
		bank++;
	    }
	}

	/* Turn off top 2 rows when in bank mode */
	for (int row = 0; row < 2; row++)
	{
	    for (int col = 0; col < 4; col++)
	    {
		pad_led_set_color(row, col, 0, 0, 0, 0);
	    }
	}
    }
    else
    {
	/* Position 15: show current bank color when not in bank mode */
	paint_bank_led();
    }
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

    /* An HMI override outlives its addressing otherwise, and the pad would keep
     * showing a colour for a plugin that is no longer bound to it. */
    memset(hmi_led, 0, sizeof(hmi_led));

    repaint_all();
}

/* --------------------------------------------------------------- buttons -- */

/* Defined below, with the rest of the virtual MIDI port. */
static void proxy_send_note(int index, int pressed);

/* How often at most to complain that the HMI link is eating presses. */
#define HMI_DROP_LOG_SECS	10

/*
 * A press only counts if the frame actually left. hmi_link_send() drops it and
 * returns -1 when the pty backs up -- mod-ui not draining, or nobody holding
 * the slave open -- and for addressing state that is the right call, because
 * the next control_add resends it. A button press is not resent. It is a
 * one-shot event, and a dropped one is a press the player made and the box
 * ignored, with b->value already updated as though it had worked and nothing
 * anywhere saying otherwise.
 *
 * Rate limited because the failure mode is a wedged pty: unthrottled this
 * would put a line in the log for every press for as long as it stays wedged.
 * Count them all, report at most once per HMI_DROP_LOG_SECS with the tally.
 */
static void send_control_value(int hw_id, float value)
{
    static unsigned long dropped;
    static time_t last_report;

    if (hmi_link_send(&hmi, "s %d %f", hw_id, value) == 0)
    {
	if (trace_buttons)
	{
	    /* The other end of padd's path. A press counted here but absent
	     * from the plugin died downstream, in mod-ui or mod-host. */
	    static unsigned long sent;

	    char who[16];
	    actuator_label(hw_id, who, sizeof(who));

	    printf("padd: trace sent %s = %g (#%lu)\n", who, (double) value, ++sent);
	    fflush(stdout);
	}

	return;
    }

    dropped++;

    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
	return;

    if (last_report != 0 && now.tv_sec - last_report < HMI_DROP_LOG_SECS)
	return;

    char who[16];
    actuator_label(hw_id, who, sizeof(who));

    fprintf(stderr,
	    "padd: HMI link dropped a press (%s), %lu since start "
	    "-- is mod-ui draining the pty?\n",
	    who, dropped);
    fflush(stderr);

    last_report = now.tv_sec;
}

static void handle_button(int hw_id, int pressed)
{
    if (hw_id < 0 || hw_id >= NACTUATORS)
	return;

    struct binding *b = &bindings[hw_id];

    if (!b->addressed)
    {
	/*
	 * Nothing has claimed this button, so it is not an actuator right now
	 * -- it is just a key on a MIDI controller. Forward it and let whatever
	 * is patched to the virtual port decide what it means.
	 *
	 * Launchpad only. The 4x4 pad has no note numbering of its own and
	 * forwarding it here would collide with the grid.
	 */
	if (hw_id >= LP_HW_BASE)
	    proxy_send_note(hw_id - LP_HW_BASE, pressed);

	return;
    }

    int momentary = (b->type & FLAG_CONTROL_MOMENTARY) != 0;
    int trigger   = (b->type & FLAG_CONTROL_TRIGGER) != 0;
    float target;

    if (trigger)
    {
	/*
	 * Trigger: every press is the same event, so always send the maximum
	 * and never the minimum. mod-host does the same on its MIDI path
	 * (effects.c, "now triggered, always maximum") and puts the port back
	 * to its default itself, in the process callback right after the
	 * plugin has run.
	 *
	 * This has to come before the latching branch, and it must not flip
	 * against b->value. mod-host's reset is deliberately NOT echoed to us:
	 * mod-ui suppresses it ("Careful not to actually send the change to
	 * the host, it's not needed"), so our cache stays at the maximum after
	 * the first press. Flipping against it would send the minimum on the
	 * second press, mod-host would drop that as a request for the value it
	 * already holds, and the press would vanish with no error anywhere --
	 * every second press of a given button doing nothing.
	 */
	if (!pressed)
	    return;

	target = b->maximum;
    }
    else if (momentary)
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
     *
     * A trigger is the exception: what we cache is the port's RESTING value,
     * not the pulse we just sent. mod-host puts the port back to its default
     * one process callback later and nobody tells us, so caching the maximum
     * would leave binding_is_on() reading true for ever -- a pad lit from the
     * first press until the addressing is removed. The minimum stands in for
     * the default here, which control_add does not give us; for a trigger port
     * the two are the same by construction, since a trigger rests at its
     * default and fires to its maximum.
     */
    b->value = trigger ? b->minimum : target;
    repaint(hw_id);

    send_control_value(hw_id, target);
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
	    int hw_id = PAD_HW_BASE + colrow_to_hw_id(col, row);

	    /*
	     * hw_id 15, the bank button. It acts on release, as in pusalp1, so
	     * that a hold of AP_HOLD_MS or more can mean "WiFi AP mode" instead
	     * of opening bank selection. A release with no press seen (the
	     * button was held when padd started) does nothing.
	     */
	    if (hw_id == 15)
	    {
		if (pressed)
		{
		    clock_gettime(CLOCK_MONOTONIC, &bank_btn_press_time);
		    bank_btn_held = 1;
		    continue;
		}

		if (!bank_btn_held)
		    continue;

		bank_btn_held = 0;

		struct timespec now;

		clock_gettime(CLOCK_MONOTONIC, &now);

		long held_ms = (now.tv_sec - bank_btn_press_time.tv_sec) * 1000L +
		    (now.tv_nsec - bank_btn_press_time.tv_nsec) / 1000000L;

		if (held_ms >= AP_HOLD_MS)
		{
		    spawn_wifi_helper("ap");
		    continue;
		}

		if (selecting_bank_mode)
		{
		    /* In bank mode: position 15 selects bank 0 (Blue) */
		    active_bank = BANK_0_BLUE;

		    /* Exit bank mode: clear all LEDs and show selected bank */
		    if (pad_present)
		    {
			for (int r = 0; r < 4; r++)
			{
			    for (int c = 0; c < 4; c++)
			    {
				pad_led_set_color(r, c, 0, 0, 0, 0);
			    }
			}
			/* Show bank 0 color on position 15 */
			paint_bank_led();
		    }

		    selecting_bank_mode = 0;
		    write_bank(active_bank);
		    printf("padd: bank changed to %d\n", active_bank);
		}
		else
		{
		    /* Not in bank mode: toggle bank selection mode */
		    selecting_bank_mode = 1;
		    /* LED update will show bank selection mode in poll loop */
		}
		continue;  /* Don't call handle_button for bank toggle */
	    }

	    /*
	     * Bank selection eats the whole button, both edges.
	     *
	     * The press either picks a bank (8-14) or does nothing, but either
	     * way the release that follows it must not be dispatched. By the
	     * time it arrives selecting_bank_mode is already back to 0 and
	     * active_bank may have changed, so it would go out against the new
	     * bank as a release with no press to match -- to the plugin as a
	     * scancode for a pad that was never pressed, or, if the new bank is
	     * 2, to mod-host as a spurious release on whatever is addressed
	     * there. That happened on every single bank change.
	     *
	     * pusalp1 has always done this; it is was_selecting_bank_mode in
	     * lppad.c. The mask rather than a single flag so that several
	     * buttons held at once each get their own release swallowed.
	     */
	    if (!pressed && (bank_press_consumed & (1u << hw_id)))
	    {
		bank_press_consumed &= ~(1u << hw_id);
		continue;
	    }

	    if (selecting_bank_mode && pressed)
		bank_press_consumed |= (1u << hw_id);

	    /* If in bank selection mode, positions 8-14 (rows 2-3, cols 0-2) select banks
	     * Formula from pusalp1: bank = (3 - col) * 4 + (3 - row) */
	    if (selecting_bank_mode && pressed && hw_id >= 8 && hw_id <= 14)
	    {
		/* Convert hw_id to col,row */
		int sel_col, sel_row;
		hw_id_to_colrow(hw_id, &sel_col, &sel_row);

		/* Calculate bank number: matches pusalp1 */
		active_bank = (3 - sel_col) * 4 + (3 - sel_row);

		selecting_bank_mode = 0;  /* Exit bank mode after selection */

		/* Clear all LEDs first */
		if (pad_present)
		{
		    for (int r = 0; r < 4; r++)
		    {
			for (int c = 0; c < 4; c++)
			{
			    pad_led_set_color(r, c, 0, 0, 0, 0);
			}
		    }
		}

		/* If switching to mod-host bank, restore addressing state */
		if (active_bank == BANK_2_MAGENTA)
		{
		    repaint_all();  /* Show current HMI addressing state */
		}
		else if (pad_present)
		{
		    /* For LP1 plugin banks, just show bank color on position 15 */
		    paint_bank_led();
		}

		write_bank(active_bank);  /* Persist bank choice */
		printf("padd: bank changed to %d\n", active_bank);
		continue;  /* Don't call handle_button */
	    }

	    /* Any other button pressed while picking a bank does nothing at all,
	     * but it is still consumed rather than dispatched -- the top two
	     * rows are dark in this mode, so a press there means nothing. */
	    if (selecting_bank_mode && pressed)
		continue;

	    /* Route based on active bank */
	    if (active_bank == BANK_2_MAGENTA)
	    {
		/* Bank 2 (Magenta) - route to mod-host via handle_button */
		handle_button(hw_id, pressed);
	    }
	    else
	    {
		/* Banks 0-1, 3-7 - route to LP1 plugin via shared memory */
		send_pad_scancode(hw_id, pressed);
	    }
	}
    }
}

/* Runs on the main thread, straight out of lp_midi_read(). */
static void lp_note_event(int note, int pressed, void *user)
{
    (void) user;

    int index = launchpad_note_to_index(note);

    if (trace_buttons)
    {
	/* The most upstream point we have: one line per decoded note, before
	 * anything can filter it. If a press the player made is missing from
	 * here, it never made it out of the Launchpad or the MIDI decoder. */
	static unsigned long seen;

	printf("padd: trace note %d %-4s (#%lu, index %d)\n",
	       note, pressed ? "down" : "up", ++seen, index);
	fflush(stdout);
    }

    /* The top CC row and the right-hand scene column are not addressable. */
    if (index < 0)
	return;

    handle_button(LP_HW_BASE + index, pressed);
}

/* ------------------------------------------------------- plugin-driven LEDs -- */

/*
 * A message from mod-host on the /sys_msgs channel, on the main thread out of
 * sysmsg_drain(). This is the only way a plugin can say anything about one of
 * our LEDs; mod-ui's own protocol carries values and nothing else.
 *
 * The first field of every LED payload is the assignment id, which IS the hw_id
 * we published in the descriptor -- see the note in sysmsg.h. So the only
 * validation needed is a range check.
 */
static void led_set_hmi(int hw_id, struct led_rgb c)
{
    if (hw_id < 0 || hw_id >= NACTUATORS)
	return;

    hmi_led[hw_id].valid = 1;
    hmi_led[hw_id].c = c;
    repaint(hw_id);
}

static void led_clear_hmi(int hw_id)
{
    if (hw_id < 0 || hw_id >= NACTUATORS)
	return;

    hmi_led[hw_id].valid = 0;
    repaint(hw_id);
}

static void led_clear_hmi_all(void)
{
    for (int i = 0; i < NACTUATORS; i++)
	hmi_led[i].valid = 0;

    repaint_all();
}

/*
 * LV2_HMI_LED_Colour, from mod-host's lv2-hmi.h. The plugin picks one of these
 * eight; we render it at full brightness and let set_led_rgb carry anything
 * finer.
 */
/* The wire carries plain integers; a plugin could send anything. */
static unsigned char clamp_u8(int v)
{
    if (v < 0)
	return 0;

    return v > 255 ? 255 : (unsigned char) v;
}

static struct led_rgb hmi_colour_to_rgb(int colour, int blink)
{
    static const unsigned char table[8][3] = {
	{   0,   0,   0 },	/* Off	   */
	{ 255,   0,   0 },	/* Red	   */
	{   0, 255,   0 },	/* Green   */
	{   0,   0, 255 },	/* Blue	   */
	{   0, 255, 255 },	/* Cyan	   */
	{ 255,   0, 255 },	/* Magenta */
	{ 255, 255,   0 },	/* Yellow  */
	{ 255, 255, 255 },	/* White   */
    };

    if (colour < 0 || colour > 7)
	colour = 0;

    return (struct led_rgb) { table[colour][0], table[colour][1],
			      table[colour][2], blink };
}

static void on_sysmsg(int etype, uint8_t page, uint8_t subpage,
		      const char *msg, void *user)
{
    (void) page;
    (void) subpage;
    (void) user;

    int id, colour, a, b;

    switch (etype)
    {
    case SYSMSG_SPECIAL_REQ:
	/*
	 * "restart" means mod-host has just come up and knows about no
	 * addressings yet; "pages" follows a remove-all. Either way nothing
	 * currently has a claim, so drop every override and let the binding
	 * policy show through until a plugin says otherwise.
	 */
	led_clear_hmi_all();
	break;

    case SYSMSG_UNASSIGN:
	if (sscanf(msg, "%d", &id) == 1)
	    led_clear_hmi(id);
	break;

    case SYSMSG_LED_BLINK:
	/* "<id> <colour> <on_ms> <off_ms>". Negative on_ms is one of the
	 * LV2_HMI_LED_Blink_* speeds; either way non-zero means blinking, and
	 * the rate is the surface's own. */
	if (sscanf(msg, "%d %d %d %d", &id, &colour, &a, &b) == 4)
	    led_set_hmi(id, hmi_colour_to_rgb(colour, a != 0));
	break;

    case SYSMSG_LED_RGB:
	/* "<id> <r> <g> <b> <on_ms> <off_ms>", ours. The only call that can
	 * express the LP1's scheme, which needs hue and brightness at once. */
	{
	    int r, g, bl, on, off;

	    if (sscanf(msg, "%d %d %d %d %d %d", &id, &r, &g, &bl, &on, &off) == 6)
		led_set_hmi(id, (struct led_rgb) {
		    clamp_u8(r), clamp_u8(g), clamp_u8(bl), on != 0 });
	}
	break;

    case SYSMSG_LED_BRIGHTNESS:
	/* "<id> <colour> <brightness>". Brightness 0 is off regardless of
	 * colour; the pad has three levels and the Launchpad palette none, so
	 * anything finer waits for set_led_rgb. */
	if (sscanf(msg, "%d %d %d", &id, &colour, &a) == 3)
	{
	    struct led_rgb c = hmi_colour_to_rgb(a == 0 ? 0 : colour, 0);

	    if (a > 0 && a < 50)
	    {
		c.r /= 2;
		c.g /= 2;
		c.b /= 2;
	    }

	    led_set_hmi(id, c);
	}
	break;

    default:
	break;
    }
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
	hmi_led[hw_id].valid = 0;	/* see clear_all_bindings() */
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

/*
 * Open the virtual MIDI port if it is not open already. Called from the same
 * places as lp_rescan(), so the module appearing late is handled the same way a
 * Launchpad being plugged in late is.
 *
 * Only meaningful while the Launchpad is a control surface: with it disabled
 * the device is an ordinary MIDI input and every button already reaches the
 * graph directly, so there is nothing to forward.
 */
static void vmidi_rescan(void)
{
    if (!lp_enabled || vmidi_fd >= 0)
	return;

    int card = lp_midi_find_card(VMIDI_DEVICE_MATCH);

    if (card < 0)
	return;

    vmidi_fd = lp_midi_open_port(card, 0);

    if (vmidi_fd >= 0)
    {
	printf("padd: unaddressed buttons go out on card %d (%s)\n",
	       card, VMIDI_DEVICE_MATCH);
	fflush(stdout);
    }
}

/*
 * One unclaimed button press or release, as a note on the virtual port.
 *
 * The note number is the Launchpad's own programmer-mode numbering, so a
 * mapping already written for a directly connected Launchpad keeps meaning what
 * it meant. Nothing on the other end needs to know where the note came from --
 * the looper matches it in its ordinary MIDI button table.
 *
 * Both edges are sent. A release is a real note-off rather than a note-on with
 * velocity 0; the ALSA sequencer bridge normalises one into the other anyway,
 * but sending it plainly is one less thing to explain.
 */
static void proxy_send_note(int index, int pressed)
{
    if (vmidi_fd < 0)
	return;

    int note = launchpad_index_to_note(index);

    if (note < 0)
	return;

    unsigned char msg[3] = {
	(unsigned char) (pressed ? 0x90 : 0x80),
	(unsigned char) note,
	(unsigned char) (pressed ? 127 : 0)
    };

    ssize_t n = write(vmidi_fd, msg, sizeof(msg));

    if (n != (ssize_t) sizeof(msg))
    {
	/* The loopback has no reader, or the module went away. Drop the port
	 * and let the rescan pick it up again rather than logging per press. */
	close(vmidi_fd);
	vmidi_fd = -1;
    }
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

    const int lp_was_enabled = lp_enabled;

    /*
     * Adopt the new values before writing. write_descriptor() renames into this
     * very directory, which fires the watch again; without this the next pass
     * would still see a difference and write it a second time.
     */
    pad_enabled = pad_on;
    lp_enabled = lp_on;

    write_descriptor(pad_on, lp_on);
    write_midi_ignore(lp_on);

    /*
     * The file is current, but jackd only reads it when it registers a port,
     * which for an already-attached device happened at startup. The Launchpad's
     * role therefore does not actually change until the audio stack is rebuilt,
     * and request_restart() deliberately does not go that far -- restarting
     * jackd tears down every plugin and connection in the pedalboard, which is
     * far more than a settings toggle should do to someone who is playing.
     */
    if (lp_on != lp_was_enabled)
    {
	printf("padd: launchpad %s -- reboot to change its MIDI role\n",
	       lp_on ? "enabled as a control surface" : "released as a MIDI device");
	fflush(stdout);
    }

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

    /*
     * Whatever is already held is not a press: ignore it until it has been
     * released once. The case this exists for is the boot-time mode buttons
     * (looppad-bootkeys, run by S06boardvariant): someone holding lower-right
     * through boot to choose jack mode is still holding it when padd starts.
     * Same for a button held across a padd restart. pad_led.c does the
     * ignoring, as in pusalp1.
     */
    uint32_t held = pad_read_init_buttons();
    if (held)
    {
	printf("padd: buttons held at start (physical 0x%04x) ignored until "
	       "released\n", (unsigned) held);
	pad_ignore_until_released(held);
    }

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
 * Keep off any CPUs reserved for audio.
 *
 * ON THIS IMAGE THIS IS CURRENTLY A NO-OP, AND THAT IS FINE. cmdline.txt used
 * to carry isolcpus=3 nohz_full=3 rcu_nocbs=3 and this note used to say jackd's
 * RT threads lived on the isolated core. They never did -- nothing was ever
 * pinned there -- so the isolation was dropped rather than made real; see
 * board/looppad_jack/kernel.fragment.in for the reasoning. The kernel now
 * reports an empty isolated set, this function returns without touching the
 * affinity, and padd is free to run anywhere.
 *
 * The code stays because the isolation can be switched back on from cmdline.txt
 * alone. Reading the set the kernel was actually booted with, rather than
 * hardcoding "not 3", is what makes that possible with no change here.
 *
 * What keeps this process out of the audio graph's way is now priority rather
 * than placement. The LED thread wakes every millisecond to strobe the next
 * column and used to run SCHED_FIFO at the maximum, 99, which beat jackd's -P70
 * on any core they shared. It runs at PAD_LED_THREAD_PRIO (40) instead, below
 * both the audio graph and the threaded IRQs.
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

    /*
     * Create shared memory segments for LP1 plugin communication. Must be
     * early so the plugin can open them when loaded by mod-host.
     */
    init_lp1_shm();

    /*
     * Well before S65modhost. mod-host opens /sys_msgs without O_CREAT and
     * never retries, so if the segment is not there when it starts, no plugin
     * can drive an LED until something restarts mod-host. Unconditional and
     * early for the same reason: a failure to find the pad or the Launchpad
     * must not cost us the channel.
     *
     * A failure here is not fatal. padd runs exactly as it did before, with
     * LEDs following mod-ui's addressing state and nothing else.
     */
    if (sysmsg_open() == 0)
	sysmsg_start(on_sysmsg, NULL);

    /*
     * Before lp_rescan() opens anything, and well before S60jackd starts: the
     * bridge has to be able to read this the first time it looks at a device.
     */
    write_midi_ignore(lp_enabled);

    lp_midi_init(&lp);
    launchpad_invalidate();

    pad_start();
    lp_rescan();
    vmidi_rescan();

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

    /*
     * Blink phase. Separate from the rescan timer because a two-second blink is
     * not a blink; 250 ms matches the rate the LP1's own Launchpad driver uses,
     * so a pad driven by the looper looks the same whichever side is drawing.
     *
     * Left running rather than armed on demand: it is four wakeups a second on
     * a thread already pinned off the isolated CPUs, and blink_tick() returns
     * without touching the device when nothing is blinking, so an idle daemon
     * still sends no MIDI.
     */
    int blink_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (blink_fd >= 0)
    {
	struct itimerspec its = {
	    .it_interval = { .tv_sec = 0, .tv_nsec = BLINK_INTERVAL_MS * 1000000L },
	    .it_value    = { .tv_sec = 0, .tv_nsec = BLINK_INTERVAL_MS * 1000000L },
	};

	if (timerfd_settime(blink_fd, 0, &its, NULL) != 0)
	{
	    perror("padd: blink timerfd_settime");
	    close(blink_fd);
	    blink_fd = -1;
	}
    }
    else
	perror("padd: blink timerfd_create");

    if (hmi_link_open(&hmi, port) != 0)
    {
	lp_midi_close(&lp);
	pad_stop();
	return 1;
    }

    wifi_boot_reset();
    wifi_ap_check();

    printf("padd: ready, waiting for mod-ui on %s\n", port);
    fflush(stdout);

    int rv = 0;

    while (running)
    {
	struct pollfd pfds[6 + LP_MIDI_PORTS];
	int nfds = 0;
	int slot_hmi, slot_btn, slot_watch = -1, slot_timer = -1;
	int slot_sys = -1, slot_blink = -1;
	int slot_lp[LP_MIDI_PORTS];

	slot_hmi = nfds;
	pfds[nfds].fd = hmi.fd;
	pfds[nfds].events = POLLIN;
	nfds++;

	slot_btn = nfds;
	pfds[nfds].fd = evpipe[0];
	pfds[nfds].events = POLLIN;
	nfds++;

	/* The shm ring is semaphore-driven, so what lands here is the reader
	 * thread's pipe, not the ring itself. */
	if (sysmsg_fd() >= 0)
	{
	    slot_sys = nfds;
	    pfds[nfds].fd = sysmsg_fd();
	    pfds[nfds].events = POLLIN;
	    nfds++;
	}

	if (inotify_fd >= 0)
	{
	    slot_watch = nfds;
	    pfds[nfds].fd = inotify_fd;
	    pfds[nfds].events = POLLIN;
	    nfds++;
	}

	if (blink_fd >= 0)
	{
	    slot_blink = nfds;
	    pfds[nfds].fd = blink_fd;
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

	/*
	 * Blocking forever is right whenever something else owns the pad's
	 * LEDs, because then every repaint is driven by an fd that is already
	 * in this set. It is wrong while the LP1 plugin owns them: that path is
	 * a poll of a shared memory counter, nothing wakes us when it moves,
	 * and the only periodic wakeup otherwise in this loop is the 250 ms
	 * blink tick. A beat flash is shorter than that, so at 250 ms the
	 * plugin's MIDI clock indicator aliases into nonsense and every other
	 * LED lags a quarter second behind the audio.
	 *
	 * So take a timeout only when the plugin is actually driving, which is
	 * never the case in the default bank. An idle mod-host bank still
	 * sleeps until something happens.
	 */
	int timeout = (pad_leds_shm != NULL &&
		       active_bank != BANK_2_MAGENTA &&
		       !selecting_bank_mode) ? LP1_LED_POLL_MS : -1;

	int n = poll(pfds, nfds, timeout);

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

	/* Then LED updates, so a colour change and the press that caused it are
	 * rendered by the same lp_flush() at the bottom of the pass. */
	if (slot_sys >= 0 && (pfds[slot_sys].revents & POLLIN))
	    sysmsg_drain();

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
	    {
		lp_rescan();
		vmidi_rescan();
	    }

	    if (cfg)
		config_changed();
	}

	if (slot_timer >= 0 && (pfds[slot_timer].revents & POLLIN))
	{
	    uint64_t ticks;
	    ssize_t got = read(timer_fd, &ticks, sizeof(ticks));
	    (void) got;

	    lp_rescan();
	    vmidi_rescan();
	    wifi_ap_check();
	}

	if (slot_blink >= 0 && (pfds[slot_blink].revents & POLLIN))
	{
	    uint64_t ticks;
	    ssize_t got = read(blink_fd, &ticks, sizeof(ticks));
	    (void) got;

	    blink_tick();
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

	/* Poll LP1 plugin LED feedback via shared memory */
	poll_lp1_leds();

	/* Update bank indicator LED and bank selection mode if active */
	update_bank_leds();

	/* One write per loop pass rather than one per repaint: a pedalboard
	 * load can touch every binding, and that is 64 pads' worth of SysEx
	 * best sent as three messages instead of sixty-four. */
	lp_flush();
    }

    printf("padd: shutting down\n");

    /* Stops the reader thread and unmaps, but leaves /sys_msgs in place so
     * mod-host's mapping stays valid across a padd restart. */
    sysmsg_close();

    if (vmidi_fd >= 0)
    {
	close(vmidi_fd);
	vmidi_fd = -1;
    }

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

    if (blink_fd >= 0)
	close(blink_fd);
    if (inotify_fd >= 0)
	close(inotify_fd);

    hmi_link_close(&hmi, port);

    /* Clean up LP1 shared memory segments */
    cleanup_lp1_shm();

    return rv;
}

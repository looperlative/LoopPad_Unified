/*
 * looppad-midi-router: where every hardware MIDI port goes.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * A MIDI device is either SHARED or SEPARATE, for the whole unit.
 *
 *   Shared (the default): its inputs go to mod-midi-merger ("All MIDI In") and
 *   mod-midi-broadcaster ("All MIDI Out") goes to its outputs.
 *
 *   Separate: it is listed in SEPARATE_FILE, and has PERMANENT ports here,
 *   which exist whether or not it is plugged in:
 *
 *       hardware -> capture_<dev>_<n>_hw   ->  capture_<dev>_<n>  -> pedalboard
 *       pedalboard -> playback_<dev>_<n>   ->  playback_<dev>_<n>_hw -> hardware
 *
 *   A pedalboard is cabled to the permanent port, so loading and saving it do
 *   not depend on what is plugged in. mod-host listens to the merger only, so
 *   nothing a separate device sends can move an assigned control, change a
 *   pedalboard or drive the tempo.
 *
 * Devices are known by name. Two of the same model have the same name and are
 * therefore always together: both shared, or both on one set of ports.
 *
 * This client makes ALL the links between hardware and those ports; the merger
 * and the broadcaster no longer attach themselves. One place decides, so a port
 * cannot be claimed twice. It works by comparison, not by event: every trigger
 * (a port appeared, the file changed) runs reconcile(), which looks at every
 * hardware port and corrects its link.
 *
 * A port's name is no use for recognising a device: system:midi_capture_N is
 * renumbered on every replug. The alias is what counts, and jack2's ALSA bridge
 * sets it just AFTER registering the port, so the registration callback always
 * runs too early to see it. A port without an alias is left alone and looked at
 * again shortly after.
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <unistd.h>

#include <jack/jack.h>
#include <jack/midiport.h>

/* Written by mod-ui. One device per line: name, tab, inputs, tab, outputs. The
   name is as in the port alias. */
#define SEPARATE_FILE	"/data/config/midi_separate"

/* Devices driven directly by a plugin's midi_out_<tag> port (mod-host patch
   0011). All MIDI Out must stay off them: an APC mini mk2 that was sent the LED
   stream on both its cables hung after a few hours. One case-insensitive
   substring per line. */
#define OWNED_FILE	"/etc/looppad-midi-owned"

#define MERGER_IN	"mod-midi-merger:in"
#define BROADCASTER_OUT	"mod-midi-broadcaster:out"

#define MAX_PAIRS	128
#define MAX_PER_DEVICE	16
#define NAME_LEN	128
#define ALIAS_LEN	320	/* jack_port_name_size() on jack2 */

#define RETRY_MS	25
#define RETRY_COUNT	40	/* then a port with no alias is taken as shared */

enum { CAPTURE, PLAYBACK };

/* One permanent port, and the port the hardware is linked to. */
typedef struct {
    atomic_bool active;		/* the process callback may use it */
    bool wanted;
    int dir;
    int num;
    char device[NAME_LEN];
    jack_port_t *in;
    jack_port_t *out;
} pair_t;

typedef struct {
    jack_client_t *client;
    pair_t pairs[MAX_PAIRS];
    atomic_uint cycles;
    atomic_uint dropped;
    unsigned dropped_reported;
    atomic_bool quit;
    int wake_fd;
    int inotify_fd;
    int watch;
    char dir[256];
    const char *base;
    pthread_t thread;
} router_t;

static const char *separate_file(void)
{
    const char *const p = getenv("LOOPPAD_MIDI_SEPARATE_FILE");
    return p != NULL ? p : SEPARATE_FILE;
}

static const char *owned_file(void)
{
    const char *const p = getenv("LOOPPAD_MIDI_OWNED_FILE");
    return p != NULL ? p : OWNED_FILE;
}

/* ------------------------------------------------------------------------- */
/* Audio thread */

static int process(jack_nframes_t nframes, void *arg)
{
    router_t *const r = arg;

    for (int i = 0; i < MAX_PAIRS; ++i)
    {
	pair_t *const p = &r->pairs[i];

	if (!atomic_load_explicit(&p->active, memory_order_acquire))
	    continue;

	void *const in = jack_port_get_buffer(p->in, nframes);
	void *const out = jack_port_get_buffer(p->out, nframes);

	if (in == NULL || out == NULL)
	    continue;

	jack_midi_clear_buffer(out);

	const uint32_t count = jack_midi_get_event_count(in);
	jack_midi_event_t ev;

	for (uint32_t j = 0; j < count; ++j)
	    if (jack_midi_event_get(&ev, in, j) == 0
		&& jack_midi_event_write(out, ev.time, ev.buffer, ev.size) != 0)
		atomic_fetch_add_explicit(&r->dropped, 1, memory_order_relaxed);
    }

    atomic_fetch_add_explicit(&r->cycles, 1, memory_order_release);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Names */

/* mod-ui makes the same names, in midi_separate_slug(). */
static void slug(char *out, size_t size, const char *name)
{
    size_t i;

    for (i = 0; name[i] != '\0' && i + 1 < size; ++i)
	out[i] = (isalnum((unsigned char)name[i]) || name[i] == '-') ? name[i] : '_';
    out[i] = '\0';
}

/* "alsa_pcm:<device>/midi_capture_<n>" or ".../midi_playback_<n>". Which of the
   two says nothing: the bridge names them from the device's side. */
static bool parse_alias(const char *alias, char *device, size_t size, int *num)
{
    if (strncmp(alias, "alsa_pcm:", 9) != 0)
	return false;
    alias += 9;

    const char *slash = strrchr(alias, '/');
    if (slash == NULL || slash == alias || (size_t)(slash - alias) >= size)
	return false;
    if (sscanf(slash, "/midi_capture_%d", num) != 1
	&& sscanf(slash, "/midi_playback_%d", num) != 1)
	return false;

    memcpy(device, alias, slash - alias);
    device[slash - alias] = '\0';
    return true;
}

static bool is_owned(const char *device)
{
    char line[NAME_LEN];
    bool owned = false;
    FILE *const f = fopen(owned_file(), "r");

    if (f == NULL)
	return false;

    while (!owned && fgets(line, sizeof(line), f) != NULL)
    {
	char *start = line;

	line[strcspn(line, "#\r\n")] = '\0';
	while (isspace((unsigned char)*start))
	    ++start;
	for (size_t n = strlen(start); n > 0 && isspace((unsigned char)start[n - 1]); --n)
	    start[n - 1] = '\0';
	owned = *start != '\0' && strcasestr(device, start) != NULL;
    }

    fclose(f);
    return owned;
}

/* ------------------------------------------------------------------------- */
/* Permanent ports */

static pair_t *find_pair(router_t *r, int dir, const char *device, int num)
{
    for (int i = 0; i < MAX_PAIRS; ++i)
    {
	pair_t *const p = &r->pairs[i];

	if (p->in != NULL && p->dir == dir && p->num == num
	    && strcmp(p->device, device) == 0)
	    return p;
    }
    return NULL;
}

static bool is_separate(const router_t *r, const char *device)
{
    for (int i = 0; i < MAX_PAIRS; ++i)
	if (r->pairs[i].in != NULL && strcmp(r->pairs[i].device, device) == 0)
	    return true;
    return false;
}

static void remove_pair(router_t *r, pair_t *p)
{
    /* Let the audio thread finish with it: two whole cycles, unless there are
       none to wait for. */
    if (atomic_exchange(&p->active, false))
    {
	const unsigned start = atomic_load(&r->cycles);

	for (int i = 0; i < 200 && atomic_load(&r->cycles) - start < 2; ++i)
	    usleep(1000);
    }
    if (p->out != NULL)
	jack_port_unregister(r->client, p->out);
    if (p->in != NULL)
	jack_port_unregister(r->client, p->in);
    p->in = p->out = NULL;
}

static void add_pair(router_t *r, int dir, const char *device, int num)
{
    char dev[NAME_LEN], name[NAME_LEN + 32], hw[NAME_LEN + 40], alias[NAME_LEN + 32];
    pair_t *p = NULL;

    for (int i = 0; i < MAX_PAIRS && p == NULL; ++i)
	if (r->pairs[i].in == NULL)
	    p = &r->pairs[i];
    if (p == NULL)
    {
	fprintf(stderr, "looppad-midi-router: too many ports, %s not added\n", device);
	return;
    }

    slug(dev, sizeof(dev), device);
    snprintf(name, sizeof(name), "%s_%s_%d", dir == CAPTURE ? "capture" : "playback", dev, num);
    snprintf(hw, sizeof(hw), "%s_hw", name);

    p->dir = dir;
    p->num = num;
    p->wanted = true;
    snprintf(p->device, sizeof(p->device), "%s", device);
    p->in = jack_port_register(r->client, dir == CAPTURE ? hw : name,
			       JACK_DEFAULT_MIDI_TYPE, JackPortIsInput, 0);
    p->out = jack_port_register(r->client, dir == CAPTURE ? name : hw,
				JACK_DEFAULT_MIDI_TYPE, JackPortIsOutput, 0);
    if (p->in == NULL || p->out == NULL)
    {
	fprintf(stderr, "looppad-midi-router: cannot register %s\n", name);
	remove_pair(r, p);
	return;
    }

    /* mod-ui asks for the alias to see whether the port exists yet. */
    snprintf(alias, sizeof(alias), "looppad:%s/midi_%d", device, num);
    jack_port_set_alias(dir == CAPTURE ? p->out : p->in, alias);

    atomic_store_explicit(&p->active, true, memory_order_release);
}

/* Make the permanent ports match the file. Ports that stay are not touched, so
   changing one device does not interrupt another. */
static void read_separate(router_t *r)
{
    char line[NAME_LEN + 32];
    FILE *const f = fopen(separate_file(), "r");

    if (f == NULL && errno != ENOENT)
    {
	fprintf(stderr, "looppad-midi-router: %s: %s\n", separate_file(), strerror(errno));
	return;
    }

    for (int i = 0; i < MAX_PAIRS; ++i)
	r->pairs[i].wanted = false;

    /* Twice: first what stays or goes, then what is new, so that ports are
       freed before others are made. */
    for (int pass = 0; pass < 2; ++pass)
    {
	if (f != NULL)
	    rewind(f);

	while (f != NULL && fgets(line, sizeof(line), f) != NULL)
	{
	    char device[NAME_LEN];
	    int count[2];

	    if (line[0] == '#'
		|| sscanf(line, "%127[^\t]\t%d\t%d", device, &count[CAPTURE], &count[PLAYBACK]) != 3)
		continue;

	    for (int dir = CAPTURE; dir <= PLAYBACK; ++dir)
		for (int n = 1; n <= count[dir] && n <= MAX_PER_DEVICE; ++n)
		{
		    pair_t *const p = find_pair(r, dir, device, n);

		    if (p != NULL)
			p->wanted = true;
		    else if (pass == 1)
			add_pair(r, dir, device, n);
		}
	}

	if (pass == 0)
	    for (int i = 0; i < MAX_PAIRS; ++i)
		if (r->pairs[i].in != NULL && !r->pairs[i].wanted)
		    remove_pair(r, &r->pairs[i]);
    }

    if (f != NULL)
	fclose(f);
}

/* ------------------------------------------------------------------------- */
/* Links */

/* The port that this hardware port belongs on, or NULL for none. Returns false
   if the port has no name yet. */
static bool choose_target(router_t *r, jack_port_t *port, int dir, bool last, const char **target)
{
    char alias_buf[2][ALIAS_LEN] = { "", "" };
    char *aliases[2] = { alias_buf[0], alias_buf[1] };
    char device[NAME_LEN];
    int num;

    *target = NULL;

    if (jack_port_get_aliases(port, aliases) <= 0 && !last)
	return false;

    if (parse_alias(alias_buf[0], device, sizeof(device), &num))
    {
	/* mod-host reads Midi Through itself; nothing else may. */
	if (strcmp(device, "Midi-Through") == 0)
	    return true;

	/* padd writes the pad presses that nothing has claimed into virmidi,
	   and the merger reads them out. Writing to it as well would close a
	   ring: broadcaster, virmidi, merger, plugin, broadcaster. */
	if (dir == PLAYBACK && strncmp(device, "Virtual-Raw-MIDI", 16) == 0)
	    return true;

	if (is_separate(r, device))
	{
	    const pair_t *const p = find_pair(r, dir, device, num);

	    if (p != NULL)
		*target = jack_port_name(dir == CAPTURE ? p->in : p->out);
	    return true;
	}

	if (dir == PLAYBACK && is_owned(device))
	    return true;
    }

    *target = dir == CAPTURE ? MERGER_IN : BROADCASTER_OUT;
    return true;
}

/* Is this a port that only this client links to hardware? Other links, such as
   mod-host's to Midi Through or a midi_out_<tag> port's, are not ours. */
static bool is_managed(const router_t *r, const char *name)
{
    const char *const self = jack_get_client_name(r->client);
    const size_t len = strlen(self);

    return strcmp(name, MERGER_IN) == 0 || strcmp(name, BROADCASTER_OUT) == 0
	   || (strncmp(name, self, len) == 0 && name[len] == ':');
}

/* Returns false if some port has no name yet and must be looked at again. */
static bool reconcile(router_t *r, bool last)
{
    bool complete = true;

    for (int dir = CAPTURE; dir <= PLAYBACK; ++dir)
    {
	const char **const ports =
	    jack_get_ports(r->client, NULL, JACK_DEFAULT_MIDI_TYPE,
			   JackPortIsPhysical | JackPortIsTerminal
			   | (dir == CAPTURE ? JackPortIsOutput : JackPortIsInput));

	for (int i = 0; ports != NULL && ports[i] != NULL; ++i)
	{
	    jack_port_t *const port = jack_port_by_name(r->client, ports[i]);
	    const char *target;
	    bool linked = false;

	    if (port == NULL)
		continue;
	    if (!choose_target(r, port, dir, last, &target))
	    {
		complete = false;
		continue;
	    }

	    const char **const conns = jack_port_get_all_connections(r->client, port);

	    for (int j = 0; conns != NULL && conns[j] != NULL; ++j)
	    {
		if (target != NULL && strcmp(conns[j], target) == 0)
		    linked = true;
		else if (is_managed(r, conns[j]))
		    jack_disconnect(r->client,
				    dir == CAPTURE ? ports[i] : conns[j],
				    dir == CAPTURE ? conns[j] : ports[i]);
	    }
	    if (conns != NULL)
		jack_free(conns);

	    if (target != NULL && !linked)
		jack_connect(r->client,
			     dir == CAPTURE ? ports[i] : target,
			     dir == CAPTURE ? target : ports[i]);
	}

	if (ports != NULL)
	    jack_free(ports);
    }

    return complete;
}

/* ------------------------------------------------------------------------- */
/* Housekeeping thread */

static void wake(router_t *r)
{
    const uint64_t one = 1;
    if (write(r->wake_fd, &one, sizeof(one)) < 0)
	{ /* already awake */ }
}

/* Called inside jackd's port registration: only pass the word on. */
static void port_registered(jack_port_id_t id, int registered, void *arg)
{
    (void)id;
    if (registered)
	wake(arg);
}

/* True if the file was replaced or removed. */
static bool file_changed(router_t *r)
{
    _Alignas(struct inotify_event) char buf[4096];
    bool changed = false;
    ssize_t len;

    while ((len = read(r->inotify_fd, buf, sizeof(buf))) > 0)
	for (char *p = buf; p < buf + len;)
	{
	    const struct inotify_event *const ev = (const void *)p;

	    if (ev->mask & IN_Q_OVERFLOW)
		changed = true;
	    if (ev->mask & IN_IGNORED)
		r->watch = -1;
	    if (ev->len > 0 && strcmp(ev->name, r->base) == 0)
		changed = true;
	    p += sizeof(*ev) + ev->len;
	}

    return changed;
}

static void *housekeeping(void *arg)
{
    router_t *const r = arg;
    int retries = RETRY_COUNT;

    while (!atomic_load(&r->quit))
    {
	struct pollfd fds[2] = {
	    { .fd = r->wake_fd, .events = POLLIN },
	    { .fd = r->inotify_fd, .events = POLLIN },
	};
	uint64_t n;

	const int got = poll(fds, 2, retries > 0 ? RETRY_MS : 5000);

	if (atomic_load(&r->quit))
	    break;

	bool look = got == 0 && retries > 0;

	if (fds[0].revents & POLLIN)
	{
	    if (read(r->wake_fd, &n, sizeof(n)) < 0)
		{ /* nothing to clear */ }
	    look = true;
	    retries = RETRY_COUNT;
	}
	if ((fds[1].revents & POLLIN) && file_changed(r))
	{
	    read_separate(r);
	    look = true;
	    retries = RETRY_COUNT;
	}
	if (r->watch < 0)
	{
	    /* The folder was not there, or was replaced. */
	    r->watch = inotify_add_watch(r->inotify_fd, r->dir,
					 IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE);
	    if (r->watch >= 0)
	    {
		read_separate(r);
		look = true;
	    }
	}

	if (look && (reconcile(r, retries <= 1) || --retries <= 0))
	    retries = 0;

	const unsigned dropped = atomic_load(&r->dropped);
	if (dropped != r->dropped_reported)
	{
	    fprintf(stderr, "looppad-midi-router: %u MIDI event(s) dropped, buffer full\n",
		    dropped - r->dropped_reported);
	    r->dropped_reported = dropped;
	}
    }

    return NULL;
}

/* ------------------------------------------------------------------------- */

JACK_LIB_EXPORT int jack_initialize(jack_client_t *client, const char *load_init);
JACK_LIB_EXPORT void jack_finish(void *arg);

int jack_initialize(jack_client_t *client, const char *load_init)
{
    (void)load_init;

    router_t *const r = calloc(1, sizeof(*r));
    if (r == NULL)
	return 1;

    r->client = client;
    r->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    r->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);

    const char *const path = separate_file();
    const char *const slash = strrchr(path, '/');

    if (r->wake_fd < 0 || r->inotify_fd < 0 || slash == NULL)
	goto failed;
    snprintf(r->dir, sizeof(r->dir), "%.*s", (int)(slash - path), path);
    r->base = slash + 1;

    /* Watch before reading, so a change in between is not lost. */
    r->watch = inotify_add_watch(r->inotify_fd, r->dir,
				 IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE);

    jack_set_process_callback(client, process, r);
    jack_set_port_registration_callback(client, port_registered, r);

    if (jack_activate(client) != 0)
	goto failed;

    /* Before returning, so that whoever loaded this can connect to the ports. */
    read_separate(r);
    reconcile(r, false);

    if (pthread_create(&r->thread, NULL, housekeeping, r) != 0)
    {
	jack_deactivate(client);
	goto failed;
    }
    return 0;

failed:
    fprintf(stderr, "looppad-midi-router: cannot start\n");
    if (r->wake_fd >= 0)
	close(r->wake_fd);
    if (r->inotify_fd >= 0)
	close(r->inotify_fd);
    free(r);
    return 1;
}

void jack_finish(void *arg)
{
    router_t *const r = arg;

    if (r == NULL)
	return;

    atomic_store(&r->quit, true);
    wake(r);
    pthread_join(r->thread, NULL);
    jack_deactivate(r->client);
    close(r->wake_fd);
    close(r->inotify_fd);
    free(r);
}

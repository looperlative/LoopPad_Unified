// SPDX-License-Identifier: GPL-2.0
/*
 * lv2chain - run a serial chain of LV2 plugins as a single JACK client.
 *
 * This is the effects-chain host the platform was built for: one JACK client,
 * ports registered up front, and the whole chain processed inside a single
 * process callback, so the chain costs one context switch per period rather
 * than one per plugin (which is what running a jalv per plugin would cost).
 *
 *   lv2chain URI [URI ...]        chain the plugins left to right
 *   lv2chain -l                   list every plugin lilv can find, then exit
 *   lv2chain -n 1 URI             mono chain (default is 2 channels)
 *   lv2chain -m URI               register ports but do not auto-connect
 *   lv2chain -c FILE              read one URI per line from FILE
 *
 * Mono plugins in a stereo chain are instantiated once per channel, which is
 * how most of the mda and swh plugins have to be used.
 *
 * Control ports are set to their default values and left there; there is no
 * parameter control yet. Adding it is the obvious next step - see NOTES below.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <signal.h>
#include <jack/jack.h>
#include <lilv/lilv.h>
#include <lv2/urid/urid.h>
#include <lv2/core/lv2.h>
#include <lv2/atom/atom.h>
#include <lv2/options/options.h>
#include <lv2/buf-size/buf-size.h>
#include <lv2/parameters/parameters.h>

#define MAX_CHANNELS 8
#define MAX_STAGES   32

/* ---------------------------------------------------------------------------
 * URID map. Plenty of plugins refuse to instantiate without one, even when
 * they never touch an atom port, so supply a minimal implementation rather
 * than passing NULL features.
 * ------------------------------------------------------------------------- */

struct urid_table {
	char   **uris;
	uint32_t n;
};

static struct urid_table urid_table;

static LV2_URID urid_map_func(LV2_URID_Map_Handle handle, const char *uri)
{
	struct urid_table *t = (struct urid_table *)handle;

	for (uint32_t i = 0; i < t->n; i++)
		if (!strcmp(t->uris[i], uri))
			return i + 1;          /* 0 is reserved as "invalid" */

	t->uris = realloc(t->uris, sizeof(char *) * (t->n + 1));
	if (!t->uris)
		return 0;
	t->uris[t->n] = strdup(uri);
	return ++t->n;
}

static const char *urid_unmap_func(LV2_URID_Unmap_Handle handle, LV2_URID urid)
{
	struct urid_table *t = (struct urid_table *)handle;

	if (urid == 0 || urid > t->n)
		return NULL;
	return t->uris[urid - 1];
}

/* ---------------------------------------------------------------------------
 * Options. Every DPF-based plugin - which on this image means all thirteen
 * DISTRHO bundles - lists options#options as a REQUIRED feature, so without
 * this lilv_plugin_instantiate() returns NULL and the only clue is
 * "Options feature missing, cannot continue!" on stderr from the plugin.
 *
 * The values have to outlive the call: a plugin may keep the pointer and read
 * it again from its options interface, so this is file-scope storage filled in
 * once the rate and buffer size are known, not a stack array in main().
 * ------------------------------------------------------------------------- */

static LV2_Options_Option options[5];
static int32_t opt_block;
static float   opt_rate;
static const int32_t opt_min_block = 1;

static void init_options(LV2_URID_Map *map, double rate, unsigned bufsize)
{
	opt_block = (int32_t)bufsize;
	opt_rate  = (float)rate;

	const LV2_URID atom_Int   = map->map(map->handle, LV2_ATOM__Int);
	const LV2_URID atom_Float = map->map(map->handle, LV2_ATOM__Float);

	/* minBlockLength is 1 rather than bufsize: JACK hands us exactly one
	 * period every time, but a plugin that pre-allocates on the minimum
	 * should not be told it can assume a full period. */
	options[0] = (LV2_Options_Option){ LV2_OPTIONS_INSTANCE, 0,
		map->map(map->handle, LV2_BUF_SIZE__minBlockLength),
		sizeof(int32_t), atom_Int, &opt_min_block };
	options[1] = (LV2_Options_Option){ LV2_OPTIONS_INSTANCE, 0,
		map->map(map->handle, LV2_BUF_SIZE__maxBlockLength),
		sizeof(int32_t), atom_Int, &opt_block };
	options[2] = (LV2_Options_Option){ LV2_OPTIONS_INSTANCE, 0,
		map->map(map->handle, LV2_BUF_SIZE__nominalBlockLength),
		sizeof(int32_t), atom_Int, &opt_block };
	options[3] = (LV2_Options_Option){ LV2_OPTIONS_INSTANCE, 0,
		map->map(map->handle, LV2_PARAMETERS__sampleRate),
		sizeof(float), atom_Float, &opt_rate };
	options[4] = (LV2_Options_Option){ LV2_OPTIONS_INSTANCE, 0, 0, 0, 0, NULL };
}

/* ---------------------------------------------------------------------------
 * Chain
 * ------------------------------------------------------------------------- */

/*
 * One stage = one plugin in the chain. `ninst` is 1 when the plugin's audio
 * port count matches the chain width, or `nchannels` when the plugin is mono
 * and we run one instance per channel.
 */
struct stage {
	const LilvPlugin *plugin;
	LilvInstance     *inst[MAX_CHANNELS];
	unsigned          ninst;
	unsigned          n_audio_in;
	unsigned          n_audio_out;
	float            *ctl_values;      /* one slot per port; control ports only */
	char             *name;
};

static jack_client_t *client;
static jack_port_t   *in_port[MAX_CHANNELS];
static jack_port_t   *out_port[MAX_CHANNELS];
static int            nchannels = 2;

static struct stage   stages[MAX_STAGES];
static unsigned       nstages;

/* Ping-pong scratch buffers: [0] is the current stage's input, [1] its output. */
static float         *scratch[2][MAX_CHANNELS];
static jack_nframes_t scratch_frames;

static LilvWorld     *world;
static volatile sig_atomic_t running = 1;

static LilvNode *lv2_AudioPort, *lv2_ControlPort, *lv2_InputPort, *lv2_OutputPort;

/* -s overrides: "stage:symbol=value", applied after the defaults are seeded. */
struct ctl_override {
	unsigned stage;          /* 1-based, as printed by the chain listing */
	char    *symbol;
	float    value;
};
static struct ctl_override overrides[64];
static unsigned n_overrides;

static void die(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "lv2chain: ");
	vfprintf(stderr, fmt, ap);
	fprintf(stderr, "\n");
	va_end(ap);
	exit(1);
}

/* ---------------------------------------------------------------------------
 * Realtime path
 * ------------------------------------------------------------------------- */

/* Level meter, for -v. Written by the RT thread, read by main; a torn read
 * would only misprint one line, so no locking. */
static volatile float meter_in_peak, meter_out_peak;
static volatile float meter_in_rms, meter_out_rms;
static int meter_on;

static void measure(volatile float *peak, volatile float *rms,
		    const float *buf, jack_nframes_t n)
{
	double pk = 0, sq = 0;
	for (jack_nframes_t f = 0; f < n; f++) {
		double v = buf[f];
		if (fabs(v) > pk) pk = fabs(v);
		sq += v * v;
	}
	*peak = (float)pk;
	*rms = (float)sqrt(sq / n);
}

static int process(jack_nframes_t nframes, void *arg)
{
	(void)arg;

	/* Stage input starts as the JACK capture buffers, copied into scratch. */
	for (int c = 0; c < nchannels; c++) {
		const float *src = jack_port_get_buffer(in_port[c], nframes);
		memcpy(scratch[0][c], src, nframes * sizeof(float));
	}

	if (meter_on)
		measure(&meter_in_peak, &meter_in_rms, scratch[0][0], nframes);

	for (unsigned s = 0; s < nstages; s++) {
		struct stage *st = &stages[s];

		if (st->ninst == 1) {
			/* Plugin width matches the chain: one instance, all channels. */
			lilv_instance_run(st->inst[0], nframes);
		} else {
			/* Mono plugin duplicated across channels. */
			for (unsigned i = 0; i < st->ninst; i++)
				lilv_instance_run(st->inst[i], nframes);
		}

		/* This stage's output becomes the next stage's input. */
		for (int c = 0; c < nchannels; c++)
			memcpy(scratch[0][c], scratch[1][c], nframes * sizeof(float));
	}

	if (meter_on)
		measure(&meter_out_peak, &meter_out_rms, scratch[0][0], nframes);

	for (int c = 0; c < nchannels; c++) {
		float *dst = jack_port_get_buffer(out_port[c], nframes);
		memcpy(dst, scratch[0][c], nframes * sizeof(float));
	}

	return 0;
}

/* ---------------------------------------------------------------------------
 * Setup
 * ------------------------------------------------------------------------- */

static void alloc_scratch(jack_nframes_t nframes)
{
	for (int b = 0; b < 2; b++)
		for (int c = 0; c < nchannels; c++) {
			free(scratch[b][c]);
			scratch[b][c] = calloc(nframes, sizeof(float));
			if (!scratch[b][c])
				die("out of memory allocating scratch buffers");
		}
	scratch_frames = nframes;
}

/*
 * Wire one instance's ports. Audio inputs read scratch[0], audio outputs write
 * scratch[1]; `chan` selects which channel this instance handles when the
 * plugin is mono and duplicated.
 */
static void connect_instance(struct stage *st, unsigned idx, int chan_base)
{
	const uint32_t nports = lilv_plugin_get_num_ports(st->plugin);
	unsigned ai = 0, ao = 0;

	for (uint32_t p = 0; p < nports; p++) {
		const LilvPort *port = lilv_plugin_get_port_by_index(st->plugin, p);

		if (lilv_port_is_a(st->plugin, port, lv2_AudioPort)) {
			if (lilv_port_is_a(st->plugin, port, lv2_InputPort)) {
				int c = (st->ninst == 1) ? (int)ai : chan_base;
				lilv_instance_connect_port(st->inst[idx], p, scratch[0][c]);
				ai++;
			} else {
				int c = (st->ninst == 1) ? (int)ao : chan_base;
				lilv_instance_connect_port(st->inst[idx], p, scratch[1][c]);
				ao++;
			}
		} else if (lilv_port_is_a(st->plugin, port, lv2_ControlPort)) {
			/* Control ports must point at stable storage for the plugin's
			 * lifetime, so they share the per-stage ctl_values array. */
			lilv_instance_connect_port(st->inst[idx], p, &st->ctl_values[p]);
		} else {
			/* Atom/event/CV ports: not handled yet, connect to NULL so the
			 * plugin sees "not connected" rather than garbage. */
			lilv_instance_connect_port(st->inst[idx], p, NULL);
		}
	}
}

static void load_stage(const char *uri_str, double rate,
		       const LV2_Feature *const *features)
{
	if (nstages >= MAX_STAGES)
		die("too many plugins in chain (max %d)", MAX_STAGES);

	LilvNode *uri = lilv_new_uri(world, uri_str);
	if (!uri)
		die("'%s' is not a valid URI", uri_str);

	const LilvPlugins *plugins = lilv_world_get_all_plugins(world);
	const LilvPlugin *plugin = lilv_plugins_get_by_uri(plugins, uri);
	if (!plugin)
		die("plugin not found: %s\n"
		    "       run 'lv2chain -l' to list what is installed", uri_str);

	struct stage *st = &stages[nstages];
	st->plugin = plugin;

	LilvNode *nm = lilv_plugin_get_name(plugin);
	st->name = strdup(nm ? lilv_node_as_string(nm) : uri_str);
	lilv_node_free(nm);

	const uint32_t nports = lilv_plugin_get_num_ports(plugin);

	/* Count audio ports and seed every control port with its default. */
	st->ctl_values = calloc(nports, sizeof(float));
	if (!st->ctl_values)
		die("out of memory");

	float *mins = calloc(nports, sizeof(float));
	float *maxes = calloc(nports, sizeof(float));
	float *defs = calloc(nports, sizeof(float));
	lilv_plugin_get_port_ranges_float(plugin, mins, maxes, defs);

	for (uint32_t p = 0; p < nports; p++) {
		const LilvPort *port = lilv_plugin_get_port_by_index(plugin, p);

		if (lilv_port_is_a(plugin, port, lv2_AudioPort)) {
			if (lilv_port_is_a(plugin, port, lv2_InputPort))
				st->n_audio_in++;
			else
				st->n_audio_out++;
		} else if (lilv_port_is_a(plugin, port, lv2_ControlPort)) {
			st->ctl_values[p] = isnan(defs[p]) ? 0.0f : defs[p];
		}
	}
	free(mins); free(maxes); free(defs);

	/* Decide how many instances this stage needs. */
	if (st->n_audio_in == (unsigned)nchannels &&
	    st->n_audio_out == (unsigned)nchannels) {
		st->ninst = 1;
	} else if (st->n_audio_in == 1 && st->n_audio_out == 1) {
		st->ninst = nchannels;   /* mono plugin, one instance per channel */
	} else {
		die("%s has %u audio in / %u audio out, which does not fit a "
		    "%d-channel chain\n"
		    "       (need either %d-in/%d-out or mono 1-in/1-out)",
		    st->name, st->n_audio_in, st->n_audio_out,
		    nchannels, nchannels, nchannels);
	}

	for (unsigned i = 0; i < st->ninst; i++) {
		st->inst[i] = lilv_plugin_instantiate(plugin, rate, features);
		if (!st->inst[i])
			die("failed to instantiate %s", st->name);
	}

	lilv_node_free(uri);
	nstages++;
}

/*
 * Apply -s overrides to a stage. Ports are addressed by their LV2 symbol
 * (the machine-readable name in the .ttl), which is stable across versions;
 * the human-readable lv2:name is not.
 */
static void apply_overrides(struct stage *st, unsigned stage_no)
{
	const uint32_t nports = lilv_plugin_get_num_ports(st->plugin);

	for (unsigned o = 0; o < n_overrides; o++) {
		if (overrides[o].stage != stage_no)
			continue;

		int found = 0;
		for (uint32_t p = 0; p < nports; p++) {
			const LilvPort *port =
				lilv_plugin_get_port_by_index(st->plugin, p);
			if (!lilv_port_is_a(st->plugin, port, lv2_ControlPort))
				continue;
			const LilvNode *sym = lilv_port_get_symbol(st->plugin, port);
			if (!sym || strcmp(lilv_node_as_string(sym),
					   overrides[o].symbol))
				continue;
			st->ctl_values[p] = overrides[o].value;
			printf("      set %s = %g\n", overrides[o].symbol,
			       overrides[o].value);
			found = 1;
			break;
		}
		if (!found)
			die("stage %u (%s) has no control port '%s'\n"
			    "       run with -d to list this plugin's control ports",
			    stage_no, st->name, overrides[o].symbol);
	}
}

/* Print a stage's control ports and their current values. */
static void dump_controls(struct stage *st)
{
	const uint32_t nports = lilv_plugin_get_num_ports(st->plugin);

	for (uint32_t p = 0; p < nports; p++) {
		const LilvPort *port = lilv_plugin_get_port_by_index(st->plugin, p);
		if (!lilv_port_is_a(st->plugin, port, lv2_ControlPort))
			continue;
		if (!lilv_port_is_a(st->plugin, port, lv2_InputPort))
			continue;
		const LilvNode *sym = lilv_port_get_symbol(st->plugin, port);
		LilvNode *nm = lilv_port_get_name(st->plugin, port);
		printf("      %-16s = %-10g  %s\n",
		       sym ? lilv_node_as_string(sym) : "?",
		       st->ctl_values[p], nm ? lilv_node_as_string(nm) : "");
		lilv_node_free(nm);
	}
}

static void list_plugins(void)
{
	const LilvPlugins *plugins = lilv_world_get_all_plugins(world);

	LILV_FOREACH(plugins, i, plugins) {
		const LilvPlugin *p = lilv_plugins_get(plugins, i);
		LilvNode *nm = lilv_plugin_get_name(p);
		unsigned ain = 0, aout = 0;
		const uint32_t n = lilv_plugin_get_num_ports(p);

		for (uint32_t j = 0; j < n; j++) {
			const LilvPort *port = lilv_plugin_get_port_by_index(p, j);
			if (lilv_port_is_a(p, port, lv2_AudioPort)) {
				if (lilv_port_is_a(p, port, lv2_InputPort))
					ain++;
				else
					aout++;
			}
		}

		printf("%-52s %u in/%u out  %s\n",
		       lilv_node_as_uri(lilv_plugin_get_uri(p)),
		       ain, aout, nm ? lilv_node_as_string(nm) : "");
		lilv_node_free(nm);
	}
}

/*
 * Offline self-test: no JACK. Feed a known 440 Hz sine through the chain and
 * report peak/RMS at the input and after every stage. A stage that turns a
 * clean sine into something with a wildly different level, or into NaN, is the
 * one corrupting the signal - which is far quicker than bisecting by ear.
 */
static int selftest_silence;   /* -z: feed silence and print every period */

static void selftest(unsigned periods)
{
	const double rate = 48000.0;
	const jack_nframes_t n = scratch_frames;
	double phase = 0.0;

	printf("selftest: %u stage(s), %d ch, %.0f Hz, %u frames x %u periods\n",
	       nstages, nchannels, rate, n, periods);

	for (unsigned it = 0; it < periods; it++) {
		double ph = phase;
		for (jack_nframes_t f = 0; f < n; f++) {
			float v = selftest_silence ? 0.0f :
				(float)(0.5 * sin(2.0 * M_PI * 440.0 * (ph + f) / rate));
			for (int c = 0; c < nchannels; c++)
				scratch[0][c][f] = v;
		}
		phase += n;

		if (it == periods - 1) {
			double pk = 0, sq = 0;
			for (jack_nframes_t f = 0; f < n; f++) {
				double v = scratch[0][0][f];
				if (fabs(v) > pk) pk = fabs(v);
				sq += v * v;
			}
			printf("  input          peak %7.4f  rms %7.4f\n",
			       pk, sqrt(sq / n));
		}

		for (unsigned s = 0; s < nstages; s++) {
			for (unsigned i = 0; i < stages[s].ninst; i++)
				lilv_instance_run(stages[s].inst[i], n);

			if (selftest_silence || it == periods - 1) {
				double pk = 0, sq = 0;
				unsigned bad = 0;
				for (jack_nframes_t f = 0; f < n; f++) {
					double v = scratch[1][0][f];
					if (isnan(v) || isinf(v)) bad++;
					if (fabs(v) > pk) pk = fabs(v);
					sq += v * v;
				}
				printf("  p%-3u [%u] %-18.18s peak %9.5f  rms %9.5f%s\n",
				       it, s + 1, stages[s].name, pk, sqrt(sq / n),
				       bad ? "   *** NaN/Inf ***" : "");
			}

			for (int c = 0; c < nchannels; c++)
				memcpy(scratch[0][c], scratch[1][c], n * sizeof(float));
		}
	}
}

static void on_signal(int sig) { (void)sig; running = 0; }

static void on_shutdown(void *arg)
{
	(void)arg;
	fprintf(stderr, "lv2chain: jack server shut down\n");
	running = 0;
}

static int buffer_size_cb(jack_nframes_t nframes, void *arg)
{
	(void)arg;
	/*
	 * JACK can change the period size at runtime. Reallocating here is not
	 * realtime-safe, but this callback is not called from the process
	 * thread, and the graph is stopped while it runs.
	 */
	if (nframes != scratch_frames) {
		alloc_scratch(nframes);
		for (unsigned s = 0; s < nstages; s++)
			for (unsigned i = 0; i < stages[s].ninst; i++)
				connect_instance(&stages[s], i, (int)i);
	}
	return 0;
}

int main(int argc, char **argv)
{
	int monitor_only = 0, do_list = 0, do_test = 0, do_dump = 0;
	const char *cfg_file = NULL;
	unsigned periods = 8;
	int opt;

	while ((opt = getopt(argc, argv, "n:mlc:s:p:tvdzh")) != -1) {
		switch (opt) {
		case 't': do_test = 1; break;
		case 'v': meter_on = 1; break;
		case 'd': do_dump = 1; break;
		case 'z': selftest_silence = 1; do_test = 1; break;
		case 's': {
			/* stage:symbol=value */
			if (n_overrides >= 64)
				die("too many -s overrides");
			char *colon = strchr(optarg, ':');
			char *eq = strchr(optarg, '=');
			if (!colon || !eq || eq < colon)
				die("bad -s '%s', expected stage:symbol=value "
				    "(e.g. -s 1:mix=0.3)", optarg);
			*colon = '\0'; *eq = '\0';
			overrides[n_overrides].stage = (unsigned)atoi(optarg);
			overrides[n_overrides].symbol = strdup(colon + 1);
			overrides[n_overrides].value = (float)atof(eq + 1);
			if (overrides[n_overrides].stage < 1)
				die("-s stage numbers are 1-based");
			n_overrides++;
			break;
		}
		case 'n':
			nchannels = atoi(optarg);
			if (nchannels < 1 || nchannels > MAX_CHANNELS)
				die("channels must be 1..%d", MAX_CHANNELS);
			break;
		case 'm': monitor_only = 1; break;
		case 'l': do_list = 1; break;
		case 'c': cfg_file = optarg; break;
		/* The default 8 periods is 512 frames - 10 ms - which is shorter
		 * than a single freeverb comb delay, so a 100%-wet reverb reads
		 * as silent and looks like a dead plugin. Give reverbs 200+. */
		case 'p':
			periods = (unsigned)atoi(optarg);
			if (periods < 1)
				die("-p needs at least 1 period");
			break;
		default:
			fprintf(stderr,
				"usage: %s [-n channels] [-m] [-c file] URI [URI ...]\n"
				"       %s -l                 list installed plugins\n"
				"  -n N  chain width (default 2)\n"
				"  -m    register ports but do not auto-connect\n"
				"  -c F  read one plugin URI per line from F\n"
				"  -t    offline self-test: sine through the chain, no JACK\n"
			"  -p N  self-test length in periods (default 8; reverbs need 200+)\n"
				"  -v    print input/output levels once per second\n"
				"  -d    list each stage's control ports and values\n"
				"  -s S  set a control, as stage:symbol=value "
				"(e.g. -s 1:mix=0.3); repeatable\n",
				argv[0], argv[0]);
			return 1;
		}
	}

	world = lilv_world_new();
	lilv_world_load_all(world);

	lv2_AudioPort   = lilv_new_uri(world, LV2_CORE__AudioPort);
	lv2_ControlPort = lilv_new_uri(world, LV2_CORE__ControlPort);
	lv2_InputPort   = lilv_new_uri(world, LV2_CORE__InputPort);
	lv2_OutputPort  = lilv_new_uri(world, LV2_CORE__OutputPort);

	if (do_list) {
		list_plugins();
		return 0;
	}

	/* Collect plugin URIs from -c file and/or the command line. */
	char *uris[MAX_STAGES];
	int nuris = 0;

	if (cfg_file) {
		FILE *f = fopen(cfg_file, "r");
		if (!f)
			die("cannot open %s", cfg_file);
		char line[512];
		while (fgets(line, sizeof(line), f)) {
			char *s = line;
			while (*s == ' ' || *s == '\t') s++;
			char *e = s + strlen(s);
			while (e > s && (e[-1] == '\n' || e[-1] == '\r' ||
					 e[-1] == ' ' || e[-1] == '\t')) *--e = '\0';
			if (!*s || *s == '#')
				continue;
			if (nuris >= MAX_STAGES)
				die("too many plugins (max %d)", MAX_STAGES);
			uris[nuris++] = strdup(s);
		}
		fclose(f);
	}

	for (int i = optind; i < argc; i++) {
		if (nuris >= MAX_STAGES)
			die("too many plugins (max %d)", MAX_STAGES);
		uris[nuris++] = strdup(argv[i]);
	}

	if (nuris == 0)
		die("no plugins given. Try -l to list what is installed.");

	double rate;
	jack_nframes_t bufsize;

	if (do_test) {
		/* No JACK server needed for the offline self-test. */
		rate = 48000.0;
		bufsize = 64;
	} else {
		jack_status_t status;
		client = jack_client_open("lv2chain", JackNoStartServer, &status);
		if (!client)
			die("cannot connect to jack server (status 0x%x)\n"
			    "       is jackd running?  /etc/init.d/S60jackd status",
			    status);
		rate = jack_get_sample_rate(client);
		bufsize = jack_get_buffer_size(client);
	}

	alloc_scratch(bufsize);

	/* Features offered to every plugin. */
	LV2_URID_Map map = { &urid_table, urid_map_func };
	LV2_URID_Unmap unmap = { &urid_table, urid_unmap_func };
	LV2_Feature map_feature = { LV2_URID__map, &map };
	LV2_Feature unmap_feature = { LV2_URID__unmap, &unmap };
	init_options(&map, rate, bufsize);
	LV2_Feature opt_feature = { LV2_OPTIONS__options, options };
	const LV2_Feature *features[] = { &map_feature, &unmap_feature,
	                                  &opt_feature, NULL };

	for (int i = 0; i < nuris; i++)
		load_stage(uris[i], rate, features);

	for (unsigned s2 = 0; s2 < nstages; s2++)
		apply_overrides(&stages[s2], s2 + 1);

	/* Ports must be connected after every instance exists, because the
	 * scratch buffers are shared across stages. */
	for (unsigned s = 0; s < nstages; s++)
		for (unsigned i = 0; i < stages[s].ninst; i++)
			connect_instance(&stages[s], i, (int)i);

	for (unsigned s = 0; s < nstages; s++)
		for (unsigned i = 0; i < stages[s].ninst; i++)
			lilv_instance_activate(stages[s].inst[i]);

	if (do_test) {
		selftest(periods);
		for (unsigned s = 0; s < nstages; s++)
			for (unsigned i = 0; i < stages[s].ninst; i++) {
				lilv_instance_deactivate(stages[s].inst[i]);
				lilv_instance_free(stages[s].inst[i]);
			}
		lilv_world_free(world);
		return 0;
	}

	for (int c = 0; c < nchannels; c++) {
		char nm[32];
		snprintf(nm, sizeof(nm), "in_%d", c + 1);
		in_port[c] = jack_port_register(client, nm, JACK_DEFAULT_AUDIO_TYPE,
						JackPortIsInput, 0);
		snprintf(nm, sizeof(nm), "out_%d", c + 1);
		out_port[c] = jack_port_register(client, nm, JACK_DEFAULT_AUDIO_TYPE,
						 JackPortIsOutput, 0);
		if (!in_port[c] || !out_port[c])
			die("cannot register ports");
	}

	jack_set_process_callback(client, process, NULL);
	jack_set_buffer_size_callback(client, buffer_size_cb, NULL);
	jack_on_shutdown(client, on_shutdown, NULL);

	if (jack_activate(client))
		die("cannot activate client");

	printf("lv2chain: %u stage(s), %d channel(s), %.0f Hz, %u frames/period\n",
	       nstages, nchannels, rate, bufsize);
	for (unsigned s = 0; s < nstages; s++)
	{
		printf("  [%u] %s  (%u in/%u out, %u instance%s)\n",
		       s + 1, stages[s].name, stages[s].n_audio_in,
		       stages[s].n_audio_out, stages[s].ninst,
		       stages[s].ninst == 1 ? "" : "s");
		if (do_dump)
			dump_controls(&stages[s]);
	}

	if (!monitor_only) {
		const char **caps = jack_get_ports(client, NULL, JACK_DEFAULT_AUDIO_TYPE,
						   JackPortIsPhysical | JackPortIsOutput);
		const char **plays = jack_get_ports(client, NULL, JACK_DEFAULT_AUDIO_TYPE,
						    JackPortIsPhysical | JackPortIsInput);
		for (int c = 0; c < nchannels; c++) {
			if (caps && caps[c])
				jack_connect(client, caps[c], jack_port_name(in_port[c]));
			if (plays && plays[c])
				jack_connect(client, jack_port_name(out_port[c]), plays[c]);
		}
		if (caps) jack_free(caps);
		if (plays) jack_free(plays);
		printf("lv2chain: connected to the physical ports\n");
	}

	fflush(stdout);
	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);

	while (running) {
		sleep(1);
		if (meter_on)
			printf("  in peak %6.4f rms %6.4f   ->   out peak %6.4f rms %6.4f\n",
			       meter_in_peak, meter_in_rms,
			       meter_out_peak, meter_out_rms), fflush(stdout);
	}

	jack_deactivate(client);
	for (unsigned s = 0; s < nstages; s++)
		for (unsigned i = 0; i < stages[s].ninst; i++) {
			lilv_instance_deactivate(stages[s].inst[i]);
			lilv_instance_free(stages[s].inst[i]);
		}
	jack_client_close(client);
	lilv_world_free(world);

	printf("lv2chain: stopped\n");
	return 0;
}

/*
 * NOTES / next steps
 *
 * - Control ports are pinned to defaults. Exposing them (a config file of
 *   "uri:port=value", or MIDI CC, or a control socket) is the natural next
 *   feature; ctl_values is already per-stage stable storage for it.
 * - Atom/event ports are connected to NULL, so MIDI-driven plugins will not
 *   do anything useful yet.
 * - Plugins reporting latency (lv2:reportsLatency) are not compensated for.
 * - The process callback does two memcpys per stage per channel. For long
 *   chains, swapping the scratch pointers instead would avoid the copy.
 */

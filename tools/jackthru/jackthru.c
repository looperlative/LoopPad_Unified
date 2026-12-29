// SPDX-License-Identifier: GPL-2.0
/*
 * jackthru - minimal JACK pass-through client for LoopPad_Jack.
 *
 * Ties the capture ports straight to the playback ports so the analog input
 * can be tested through the JACK graph. Deliberately trivial: the process
 * callback just copies each input buffer to the matching output buffer.
 *
 * This dates from before jack-example-tools was enabled, when the JACK package
 * installed only the daemon and there was no jack_lsp/jack_connect on the
 * device at all. It stays because a self-contained pass-through is still the
 * quickest way to prove the analog path with no host in the way, and because it
 * is the smallest example of the client skeleton (register ports, one callback,
 * connect to system:capture_* / system:playback_*).
 *
 * It builds against whatever libjack is in staging, so jack1 and jack2 look the
 * same to it.
 *
 *   jackthru            connect to system:capture_1..2 -> system:playback_1..2
 *   jackthru -n 2       number of channels (default 2)
 *   jackthru -m         monitor only: register ports but do not auto-connect
 *
 * Build (from the repo root):
 *   tools/jackthru/build.sh
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <jack/jack.h>

#define MAX_CHANNELS 8

static jack_client_t *client;
static jack_port_t *in_port[MAX_CHANNELS];
static jack_port_t *out_port[MAX_CHANNELS];
static int nchannels = 2;
static volatile sig_atomic_t running = 1;

static int process(jack_nframes_t nframes, void *arg)
{
	(void)arg;

	for (int c = 0; c < nchannels; c++) {
		jack_default_audio_sample_t *in =
			jack_port_get_buffer(in_port[c], nframes);
		jack_default_audio_sample_t *out =
			jack_port_get_buffer(out_port[c], nframes);

		/* Straight pass-through. The LV2 chain goes here later. */
		memcpy(out, in, nframes * sizeof(jack_default_audio_sample_t));
	}

	return 0;
}

static void on_shutdown(void *arg)
{
	(void)arg;
	fprintf(stderr, "jackthru: jack server shut down\n");
	running = 0;
}

static void on_signal(int sig)
{
	(void)sig;
	running = 0;
}

int main(int argc, char **argv)
{
	int monitor_only = 0;
	int opt;

	while ((opt = getopt(argc, argv, "n:mh")) != -1) {
		switch (opt) {
		case 'n':
			nchannels = atoi(optarg);
			if (nchannels < 1 || nchannels > MAX_CHANNELS) {
				fprintf(stderr, "jackthru: channels must be 1..%d\n",
					MAX_CHANNELS);
				return 1;
			}
			break;
		case 'm':
			monitor_only = 1;
			break;
		default:
			fprintf(stderr,
				"usage: %s [-n channels] [-m]\n"
				"  -n N  number of channels (default 2)\n"
				"  -m    register ports but do not auto-connect\n",
				argv[0]);
			return 1;
		}
	}

	jack_status_t status;
	client = jack_client_open("jackthru", JackNoStartServer, &status);
	if (!client) {
		fprintf(stderr, "jackthru: cannot connect to jack server (status 0x%x)\n",
			status);
		fprintf(stderr, "          is jackd running?  /etc/init.d/S60jackd status\n");
		return 1;
	}

	jack_set_process_callback(client, process, NULL);
	jack_on_shutdown(client, on_shutdown, NULL);

	for (int c = 0; c < nchannels; c++) {
		char name[32];

		snprintf(name, sizeof(name), "in_%d", c + 1);
		in_port[c] = jack_port_register(client, name,
						JACK_DEFAULT_AUDIO_TYPE,
						JackPortIsInput, 0);
		snprintf(name, sizeof(name), "out_%d", c + 1);
		out_port[c] = jack_port_register(client, name,
						 JACK_DEFAULT_AUDIO_TYPE,
						 JackPortIsOutput, 0);

		if (!in_port[c] || !out_port[c]) {
			fprintf(stderr, "jackthru: cannot register ports\n");
			jack_client_close(client);
			return 1;
		}
	}

	if (jack_activate(client)) {
		fprintf(stderr, "jackthru: cannot activate client\n");
		jack_client_close(client);
		return 1;
	}

	printf("jackthru: active, %d channel(s), %u Hz, %u frames/period\n",
	       nchannels, jack_get_sample_rate(client),
	       jack_get_buffer_size(client));

	if (!monitor_only) {
		/*
		 * The server's own ports are "capture"/"playback" from the
		 * server's point of view, so a physical INPUT is a source we
		 * read from, and a physical OUTPUT is a sink we write to.
		 */
		const char **captures = jack_get_ports(client, NULL, JACK_DEFAULT_AUDIO_TYPE,
						       JackPortIsPhysical | JackPortIsOutput);
		const char **playbacks = jack_get_ports(client, NULL, JACK_DEFAULT_AUDIO_TYPE,
							JackPortIsPhysical | JackPortIsInput);

		for (int c = 0; c < nchannels; c++) {
			if (captures && captures[c]) {
				if (jack_connect(client, captures[c],
						 jack_port_name(in_port[c])))
					fprintf(stderr, "jackthru: connect %s failed\n",
						captures[c]);
				else
					printf("jackthru: %s -> %s\n", captures[c],
					       jack_port_name(in_port[c]));
			} else {
				fprintf(stderr, "jackthru: no physical capture port %d\n", c + 1);
			}

			if (playbacks && playbacks[c]) {
				if (jack_connect(client, jack_port_name(out_port[c]),
						 playbacks[c]))
					fprintf(stderr, "jackthru: connect %s failed\n",
						playbacks[c]);
				else
					printf("jackthru: %s -> %s\n",
					       jack_port_name(out_port[c]), playbacks[c]);
			} else {
				fprintf(stderr, "jackthru: no physical playback port %d\n", c + 1);
			}
		}

		if (captures)
			jack_free(captures);
		if (playbacks)
			jack_free(playbacks);
	}

	printf("jackthru: passing input to output. Ctrl-C to stop.\n");
	fflush(stdout);

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);

	while (running)
		sleep(1);

	jack_client_close(client);
	printf("jackthru: stopped\n");
	return 0;
}

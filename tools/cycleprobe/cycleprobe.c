// SPDX-License-Identifier: GPL-2.0
/*
 * cycleprobe - how long the JACK graph really takes, cycle by cycle.
 *
 * mod-ui's DSP figure is jack_cpu_load(), and that is not an average: jackd
 * keeps the slowest cycle of each 32 (about 43 ms at 64 frames) and smooths
 * that. It swings with occasional slow cycles while the typical one sits well
 * below it, so it cannot say whether a board is close to the edge or just had
 * one bad cycle. This measures every cycle instead.
 *
 * Two clients. cycleprobe_head has no ports, so JACK runs it at the start of
 * each cycle, and it stamps the time. cycleprobe has one audio and one MIDI
 * input with every other client's outputs connected to them, so JACK must run
 * it after all of them, and it records (now - head stamp): the time from the
 * first client starting to the last one finishing. jackd's own work around the
 * graph (the ALSA read and write) is not in that span, which is why the meter
 * reads higher than the worst-of-32 column below.
 *
 * Not jack_get_cycle_times(): its current_usecs is the DLL's prediction of the
 * wakeup, not the wakeup, and measuring from it reports negative cycles and
 * cycles longer than the period.
 *
 * Nothing is written to the audio - no outputs - and the connections go when it
 * exits. Run it on the cores the pedals use, or its tail client measures core
 * 0's interrupt load as well as the graph:
 *
 *   taskset -c 1-3 /data/perf/cycleprobe 30
 *   cycleprobe [-H] [-o FILE] [SECONDS]   default 30 s; Ctrl-C stops early
 *
 *   -H       also print a histogram, 5 us bins
 *   -o FILE  write the per-cycle times, us, as little-endian uint16, for
 *            looking at offline (periodicity, bursts)
 *
 * Output: the meter (mean and max of jack_cpu_load() sampled 4x a second),
 * then percentiles of the per-cycle time and of the max over each 32-cycle
 * window, which is the quantity the meter is driven by.
 *
 * Build (from the repo root):
 *   tools/cycleprobe/build.sh [root@HOST]
 */

#include <jack/jack.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SLOTS    1024           // head stamps kept, indexed by cycle number
#define BINS     400            // histogram: 5 us bins, 0..2 ms
#define BIN_US   5
#define WINDOW   32             // jackd's rolling window for jack_cpu_load()

static jack_client_t* head;
static jack_client_t* tail;
static jack_port_t* audio_in;
static jack_port_t* midi_in;

// Written by the head's process thread, read by the tail's in the same cycle.
// The frame number is kept with the stamp so a slot left over from 1024
// cycles ago - a cycle in which the head did not run - is never mistaken for
// this cycle's.
static struct {
    _Atomic jack_nframes_t frames;
    _Atomic jack_time_t    usecs;
} stamps[SLOTS];

static unsigned short* samples;     // per-cycle us, capped at 65535
static unsigned max_samples;
static atomic_uint n_samples;
static atomic_uint missed;          // cycles with no head stamp to measure from
static volatile sig_atomic_t stop;

static int head_process(jack_nframes_t nframes, void* arg)
{
    jack_nframes_t frames;
    jack_time_t cur, next;
    float period;

    (void)arg;
    if (jack_get_cycle_times(head, &frames, &cur, &next, &period) == 0) {
        unsigned slot = (frames / nframes) % SLOTS;
        atomic_store_explicit(&stamps[slot].usecs, jack_get_time(), memory_order_relaxed);
        atomic_store_explicit(&stamps[slot].frames, frames, memory_order_release);
    }
    return 0;
}

static int tail_process(jack_nframes_t nframes, void* arg)
{
    jack_nframes_t frames;
    jack_time_t cur, next, now;
    float period;

    (void)arg;
    // Touch the inputs so the connections are real dependencies.
    jack_port_get_buffer(audio_in, nframes);
    jack_port_get_buffer(midi_in, nframes);

    if (jack_get_cycle_times(tail, &frames, &cur, &next, &period) != 0) {
        return 0;
    }
    now = jack_get_time();

    unsigned slot = (frames / nframes) % SLOTS;
    if (atomic_load_explicit(&stamps[slot].frames, memory_order_acquire) != frames) {
        atomic_fetch_add_explicit(&missed, 1, memory_order_relaxed);
        return 0;
    }
    jack_time_t start = atomic_load_explicit(&stamps[slot].usecs, memory_order_relaxed);

    unsigned i = atomic_load_explicit(&n_samples, memory_order_relaxed);
    if (i < max_samples && now >= start) {
        jack_time_t d = now - start;
        samples[i] = d > 65535 ? 65535 : (unsigned short)d;
        atomic_store_explicit(&n_samples, i + 1, memory_order_release);
    }
    return 0;
}

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

static int cmp_u16(const void* a, const void* b)
{
    return (int)*(const unsigned short*)a - (int)*(const unsigned short*)b;
}

// Sorts v in place.
static void percentiles(const char* label, unsigned short* v, unsigned n, double period_us)
{
    static const double q[] = { 0.50, 0.90, 0.99, 0.999, 1.0 };

    printf("%-14s n=%-7u", label, n);
    if (n == 0) {
        printf("\n");
        return;
    }
    qsort(v, n, sizeof *v, cmp_u16);
    for (unsigned k = 0; k < sizeof q / sizeof q[0]; k++) {
        unsigned idx = (unsigned)(q[k] * (n - 1));
        printf("  p%-5g %4u us (%3.0f%%)", q[k] * 100, v[idx], 100.0 * v[idx] / period_us);
    }
    printf("\n");
}

// Every audio and MIDI output in the graph, except our own, into our inputs.
static void connect_all(void)
{
    const char** ports = jack_get_ports(tail, NULL, NULL, JackPortIsOutput);
    const char* me = jack_port_name(audio_in);
    const char* me_midi = jack_port_name(midi_in);
    int audio = 0, midi = 0;

    for (int i = 0; ports != NULL && ports[i] != NULL; i++) {
        if (strncmp(ports[i], "cycleprobe", 10) == 0) {
            continue;
        }
        jack_port_t* p = jack_port_by_name(tail, ports[i]);
        const char* type = p ? jack_port_type(p) : "";

        if (strcmp(type, JACK_DEFAULT_AUDIO_TYPE) == 0) {
            audio += jack_connect(tail, ports[i], me) == 0;
        } else if (strcmp(type, JACK_DEFAULT_MIDI_TYPE) == 0) {
            midi += jack_connect(tail, ports[i], me_midi) == 0;
        }
    }
    jack_free(ports);
    fprintf(stderr, "connected %d audio and %d midi outputs\n", audio, midi);
}

static void usage(void)
{
    fprintf(stderr, "usage: cycleprobe [-H] [-o FILE] [SECONDS]\n");
    exit(2);
}

int main(int argc, char** argv)
{
    int secs = 30;
    int histogram = 0;
    const char* dump_path = NULL;
    int opt;

    while ((opt = getopt(argc, argv, "Ho:h")) != -1) {
        switch (opt) {
        case 'H': histogram = 1; break;
        case 'o': dump_path = optarg; break;
        default:  usage();
        }
    }
    if (optind < argc) {
        secs = atoi(argv[optind]);
        if (secs <= 0) {
            usage();
        }
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    head = jack_client_open("cycleprobe_head", JackNoStartServer, NULL);
    tail = jack_client_open("cycleprobe", JackNoStartServer, NULL);
    if (head == NULL || tail == NULL) {
        fprintf(stderr, "cannot connect to jackd\n");
        return 1;
    }

    double rate = jack_get_sample_rate(tail);
    double period_us = 1e6 * jack_get_buffer_size(tail) / rate;

    max_samples = (unsigned)(rate / jack_get_buffer_size(tail) * (secs + 2));
    samples = calloc(max_samples, sizeof *samples);
    if (samples == NULL) {
        fprintf(stderr, "out of memory\n");
        return 1;
    }

    audio_in = jack_port_register(tail, "audio_in", JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput, 0);
    midi_in = jack_port_register(tail, "midi_in", JACK_DEFAULT_MIDI_TYPE, JackPortIsInput, 0);
    if (audio_in == NULL || midi_in == NULL) {
        fprintf(stderr, "cannot register ports\n");
        return 1;
    }

    jack_set_process_callback(head, head_process, NULL);
    jack_set_process_callback(tail, tail_process, NULL);
    if (jack_activate(head) != 0 || jack_activate(tail) != 0) {
        fprintf(stderr, "cannot activate\n");
        return 1;
    }
    connect_all();

    // Let the new connections settle before counting.
    usleep(500000);
    unsigned first = atomic_load_explicit(&n_samples, memory_order_acquire);
    unsigned missed0 = atomic_load_explicit(&missed, memory_order_relaxed);

    float load_sum = 0, load_max = 0;
    int loads = 0;
    for (int s = 0; s < secs * 4 && !stop; s++) {
        usleep(250000);
        float l = jack_cpu_load(tail);
        load_sum += l;
        loads++;
        if (l > load_max) {
            load_max = l;
        }
    }

    unsigned last = atomic_load_explicit(&n_samples, memory_order_acquire);
    unsigned n_missed = atomic_load_explicit(&missed, memory_order_relaxed) - missed0;
    jack_deactivate(tail);
    jack_deactivate(head);

    unsigned short* v = samples + first;
    unsigned n = last - first;

    if (dump_path != NULL) {
        FILE* f = fopen(dump_path, "wb");
        if (f == NULL || fwrite(v, sizeof *v, n, f) != n || fclose(f) != 0) {
            fprintf(stderr, "cannot write %s\n", dump_path);
        }
    }

    unsigned nw = n / WINDOW;
    unsigned short* w = calloc(nw ? nw : 1, sizeof *w);
    for (unsigned i = 0; w != NULL && i < nw; i++) {
        for (unsigned k = 0; k < WINDOW; k++) {
            if (v[i * WINDOW + k] > w[i]) {
                w[i] = v[i * WINDOW + k];
            }
        }
    }

    unsigned hist[BINS + 1] = { 0 };
    for (unsigned i = 0; i < n; i++) {
        unsigned b = v[i] / BIN_US;
        hist[b > BINS ? BINS : b]++;
    }

    printf("period %.0f us, %u cycles measured", period_us, n);
    if (n_missed) {
        printf(", %u with no start stamp (not counted)", n_missed);
    }
    printf("\n");
    printf("jack meter     mean %.1f%%  max %.1f%%\n", loads ? load_sum / loads : 0.0, load_max);
    percentiles("per cycle", v, n, period_us);
    if (w != NULL) {
        percentiles("max of 32", w, nw, period_us);
    }
    if (histogram) {
        printf("histogram (us: cycles)\n");
        for (int b = 0; b <= BINS; b++) {
            if (hist[b]) {
                printf("  %4d%s %u\n", b * BIN_US, b == BINS ? "+" : " ", hist[b]);
            }
        }
    }

    free(w);
    free(samples);
    jack_client_close(tail);
    jack_client_close(head);
    return 0;
}

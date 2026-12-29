# lv2chain

Runs a serial chain of LV2 plugins as a **single JACK client**, processing the
whole chain inside one process callback. That is the point of it: a chain of N
plugins costs one context switch per period, not N. Running one `jalv` per
plugin and wiring them with `jack_connect` gives the same audio but N times the
scheduling overhead.

Bench tool for now — cross-compile and run it from `/tmp` on the device. The
permanent home is a Buildroot package once the chain configuration settles.

```sh
tools/lv2chain/build.sh root@<device>     # cross-compile, copy to /tmp
ssh root@<device> 'LV2_PATH=/usr/lib/lv2 /tmp/lv2chain -l'
```

## Usage

```
lv2chain URI [URI ...]     chain the plugins left to right
lv2chain -l                list every plugin lilv can find
lv2chain -n N              chain width (default 2)
lv2chain -c FILE           read one plugin URI per line from FILE
lv2chain -m                register ports but do not auto-connect
lv2chain -d                list each stage's control ports and values
lv2chain -s S:sym=val      set a control port, repeatable
lv2chain -v                print input/output levels once per second
lv2chain -t                offline self-test: sine through the chain, no JACK
lv2chain -p N              self-test length in periods (default 8)
lv2chain -z                offline, silence in, every period (startup transients)
```

**`-t` alone is 8 periods — 512 frames, about 10 ms — which is shorter than a
single freeverb comb delay.** A 100%-wet reverb reads `peak 0.00000` at that
length and looks like a dead plugin. `-p 400` (~0.5 s) is enough for anything in
the image; MaFreeverb goes from `0.00000` to `0.00805` between the two.

Controls are addressed by LV2 **symbol**, not display name, because the symbol
is stable across versions. `-d` prints the symbols. Stage numbers are 1-based,
matching the startup listing.

```sh
# three transparent stages, metered
lv2chain -v http://lv2plug.in/plugins/eg-amp http://lv2plug.in/plugins/eg-amp

# set a control
lv2chain -d -s 1:mix=0.3 http://moddevices.com/plugins/mda/Ambience
```

## Verified

- Loads, instantiates and runs LV2 plugins via lilv; supplies a URID map, which
  many plugins refuse to instantiate without, and an `options#options` block
  (min/max/nominal block length, sample rate). **Every DPF-based plugin lists
  options as a *required* feature** — all thirteen DISTRHO bundles do — so
  without it `lilv_plugin_instantiate` returns NULL and the only clue is
  `Options feature missing, cannot continue!` on stderr from the plugin itself.
- **Bit-exact** through a transparent plugin: `out == in` on every period.
- Multi-stage chaining verified with 3 stages x 2 channels = 6 instances.
- Mono plugins are duplicated one instance per channel.
- Silence in gives silence out from period 0 — no uninitialised-buffer burst.
- ~3% JACK DSP load for a 3-plugin chain at 64 frames / 48 kHz on a Pi 4.

## Limitations

- **Audio ports are mapped positionally**: first audio input is left, second is
  right. Correct for true stereo plugins, wrong for any plugin whose second
  audio input is a sidechain (swh `sc1`/`sc2`/`sc3`). Those are silently
  mismapped.
- **Only N->N and mono 1->1 stages.** A 1-in/2-out plugin (swh `plate`, `gverb`,
  DPF `MaBitcrush`/`MaPitchshift`) is rejected at startup, as are 2-in/6-out
  (`3BandSplitter`), 4-in/2-out (`AmplitudeImposer`) and the 0-in synths
  (`Kars`, `Nekobi`). Six of the thirteen DPF bundles cannot be self-tested here
  for this reason alone. Mono->stereo support is a straightforward addition.
- **Atom/event ports are connected to NULL**, so MIDI-driven plugins do nothing.
- **No latency compensation** for plugins declaring `lv2:reportsLatency`.
- Controls are set once at startup; there is no runtime parameter control yet.
  `ctl_values` is already per-stage stable storage, so a control socket or MIDI
  CC mapping can be added without restructuring.
- Two memcpys per stage per channel. Swapping the scratch pointers instead
  would remove them; irrelevant at current chain lengths.

## Relationship to mod-host

`mod-host` is the production host, driven by the MOD web UI. `lv2chain` is the
bench instrument — it is the only thing here that can measure a chain offline
(`-t`/`-z`) or meter live levels (`-v`), which is how the I2S frame-length and
gain problems were found. **They cannot run at the same time**; both want
`hw:0`. Stop mod-host before using lv2chain.

Note none of the 126 LV2 bundles in the image carry `modgui`, so they render as
generic controls in the MOD UI. Plugins with real MOD interfaces are built by
`tools/modplugins/` into `/data/mod/lv2`.

## A warning about plugin levels

The device's hardware mute is **not wired** (see the main README), so a plugin
that overdrives cannot be silenced from software - you have to stop jackd.
`-v` reports input and output levels and is the quickest way to see a stage
adding gain.

An earlier version of this file blamed `MDA Ambience` for distorting at
instrument input levels. **That was wrong.** The noise came from JACK's MMAP
capture path on `hw:0`, which carried a -42 dBFS noise floor with its peak
pinned at exactly 2^-7 - inaudible on a straight pass, but smeared into an
audible wash by any reverb downstream. Fixed by running jackd on `plughw:0`;
see the header comment in `S60jackd`. Ambience was innocent, and so were the
other plugins that looked broken.

The regression check for that bug lives here:

```sh
lv2chain -v http://lv2plug.in/plugins/eg-amp
# 'in peak' must read ~0.0001. If it reads 0.0078, the capture bug is back.
```

This is also why `eg-amp` is kept while the other LV2 SDK examples are
stripped in post-build.

# MIDI clock: where it comes from, where it can go

How MIDI beat clock actually moves through this image — the routes that exist,
the ones that only look like they exist, and what each one requires of a plugin.
Line numbers are into the staged sources under
`Buildroot/build/output/build/`; the surrounding design notes are in
[`Buildroot/README.md`](Buildroot/README.md) under **MIDI**.

## External clock in

Two paths carry an external clock to a plugin, and **neither is a cable you draw
in the pedalboard.** Both are wired by `mod-host` at startup or at plugin
instantiation.

### 1. The tempo path — the supported one

```
USB/DIN MIDI in
  -> snd-usb-audio                  rawmidi, /dev/snd/midiC*D*
  -> snd-seq-midi                   a sequencer client per rawmidi device
  -> jack2 alsa_seqmidi bridge      system:midi_capture_N
  -> mod-midi-merger                -> mod-midi-merger:out  ("All MIDI In")
  -> mod-host:midi_in               auto-connected, never shown in the web UI
  -> JACK transport                 mod-host is timebase master
  -> every plugin                   as tempo, not as bytes
```

`mod-host` registers the global client port `midi_in` (`effects.c:4070`) and
connects the merger straight into it at startup (`effects.c:4606`). The merger
and broadcaster are force-loaded before the mode probe by
`patches/mod-host/0010-effects-load-the-aggregated-midi-clients-at-startup.patch`.

**Only a Shared device can set the tempo.** One that is set to Separate in the
MIDI Ports window is kept out of the merger, so its clock reaches only the pedals
it is cabled to.

The global process callback parses the clock **only when
`g_transport_sync_mode == TRANSPORT_SYNC_MIDI`** (`effects.c:2630`) — the web
UI's transport box, **Sync Mode → MIDI**, stored as `transportSource` in the
user profile and preserved across reboots. `0xF8` ticks are jitter-filtered and
clamped to 20–280 BPM; `0xFA`/`0xFB` (start/continue) and `0xFC` (stop) are
honoured, and `0xFC` puts JACK transport back to `Stopped` at frame 0.

Because `mod-host` is JACK timebase master, the tempo then reaches plugins three
ways with no routing at all:

- a `time:Position` atom on any event-in port declaring
  `lv2:supportsEvent time:Position`
- the designated control ports `time:beatsPerBar` / `time:beatsPerMinute` /
  `time:speed`, written every cycle
- the raw bytes, for plugins that ask — see below

**A plugin with none of those cannot see the tempo, and that is a property of
the plugin, not of the routing.** No amount of re-cabling fixes it.

### 2. The raw-bytes path

A plugin whose port carries `mod:rawMIDIClockAccess` gets an extra JACK MIDI
port created for it at instantiation, which `mod-host` connects to
`mod-midi-merger:out` (`effects.c:5641`–`5647`) and to any capture port that
hotplugs later (`POSTPONED_JACK_MIDI_CONNECT`, `effects.c:1392`). Nothing to
wire by hand, and the port does not appear in the pedalboard graph.

### 3. Incidentally: clock is in the ordinary stream too

The merger copies events verbatim — it does not strip realtime bytes — so a
plugin cabled to `All MIDI In` in the pedalboard also sees `0xF8`, **if it
parses realtime MIDI itself**. Most MOD plugins do not; they ask the host.

### Known limits of clock in

- Ticks spaced more than 200 ms apart (below ~12.5 BPM) reset the filter, by
  design.
- Song Position Pointer (`0xF2`) is not handled; upstream has it as a TODO.
- A MIDI Stop changes the transport but does not reliably produce a `transport`
  message on mod-host's feedback socket, so a UI indicator watching that socket
  can show "rolling" after an external stop. Nothing audible depends on it —
  plugins read the transport from JACK, which is correct.

## Clock from one plugin to another

Plugin-to-plugin is the easy half: **draw a cable in the pedalboard from plugin
A's MIDI out port to plugin B's MIDI in port.** It is an ordinary JACK MIDI
connection — `mod/host.py:3404` passes `connect` straight through and JACK
enforces the type match — it is saved in the bundle, and aggregated mode does
not interfere: `package/mod-ui/0005-host-aggregated-midi-is-the-only-mode.patch`
drops per-*device* arcs on load, not plugin-to-plugin ones.

To send that clock off the box, cable the plugin's MIDI out to `All MIDI Out`
(`mod-midi-broadcaster`), which writes to every hardware playback port except
Separate devices and those listed in `/etc/looppad-midi-owned` — devices a plugin drives directly
through a `midi_out_<tag>` port, currently just the APC. See **Addressing one
device anyway** in [`Buildroot/README.md`](Buildroot/README.md). A clock cabled
to `All MIDI Out` therefore does not reach the APC, which is correct: it is a
grid controller, not a clock destination.

Three things decide whether any of this is useful:

- **Nothing in this image generates clock.** `mod-host` has no clock-out
  feature. MOD's clock source is the `urn:mod:mclk` LV2 plugin loaded as
  instance 9993, which is not built here, and mod-ui only exposes it from the
  HMI menu path that `padd` does not present. So plugin A must be a plugin that
  emits `0xF8` on its own MIDI out.
- **Plugin B must parse raw MIDI realtime.** A plugin that follows tempo via
  `time:Position` ignores clock arriving on its MIDI in port entirely — that
  tempo comes from JACK transport, and a cable between two plugins does not
  touch JACK transport.
- **There is no supported way to make a plugin's clock drive the host
  transport.** See below.

## Why a plugin cannot drive the host transport

`mod-host:midi_in` is auto-connected only to ports flagged
`JackPortIsPhysical|JackPortIsTerminal|JackPortIsOutput`
(`ConnectToAllHardwareMIDIPorts`, `effects.c:3314`), and `mod-midi-merger` uses
the same predicate for what it attaches to (`midi-merger.c:6`). A plugin's
output port is neither physical nor terminal, so it is never aggregated and
never reaches the tick parser.

It can be forced from a shell:

```sh
jack_connect effect_<n>:midi_out mod-host:midi_in     # Sync Mode -> MIDI
```

and the parser accepts it, because it does not care where the bytes came from.
But mod-ui will not offer the connection, will not save it, and will not restore
it — it would need a boot-time script. Worth knowing that this feeds a plugin's
output back into the host's global transport, which nothing upstream expects.

## What is attached to what

For reference, the merger/broadcaster attachment rules that shape all of the
above (`package/mod-midi-merger/0002-exclude-loopbacks-on-hotplug-not-just-at-startup.patch`):

| device | merger reads it | broadcaster writes it |
|---|---|---|
| pisound DIN, USB controllers | yes | yes |
| Midi Through | no | no |
| VirMIDI (`Virtual Raw MIDI 3-0`) | **yes** | **no** — writing it would close a ring |
| Launchpad, while `padd` owns it | never registers a JACK port at all | — |
| plugin outputs (`effect_<n>:*`) | no — not physical/terminal | n/a |

# LoopPad OS: development notes

Working notes for people who change this system. To install or build it, start
with the [README](../README.md).

Parts that belong to the two modes and to upgrades:

| | |
|---|---|
| `Buildroot/package/pusalp1/` | installs the ready-built pusalp1 and its data from `prebuilt/pusalp1`; after replacing it, `make pusalp1-rebuild` |
| `/usr/bin/looppad-mode` | the mode switch. S45/S59/S60/S65/S66 stand down in pusa mode, and S90pusalp1 runs only then. S06boardvariant drops the audio overlay and adds `isolcpus=3 nohz_full=3 rcu_nocbs=3` for pusa |
| `/usr/bin/looppad-parts` | partition map: `/data` is p4 on a fresh card and p3 on a migrated one (with slot B = p4). S00mount and the host scripts use it |
| `S04migrate` | first boot after the USB upgrade: prepares `/data`, keeps the old OS's SSH key, and starts `looppad-commit` |
| `/usr/bin/looppad-commit` | decides that first boot, which runs on probation (tryboot): it keeps the new OS once pusalp1 has run cleanly for 30 s (one `config.txt` swap), and otherwise reboots back to LoopPad_OS. Arms the hardware watchdog meanwhile |
| `/usr/bin/looppad-upgrade`, `looppad-usbwatch`, `S71usbwatch` | the upgrade stick on this OS: to the stick's release from any other unified release, A/B with a tryboot probation (`looppad-commit --ab`) |
| `/usr/bin/looppad-rollback` | back to LoopPad_OS from a rollback stick, with no PC (also via `looppad-usbwatch`) |
| `tools/legacy-upgrade/` | the USB-stick upgrader (stage-1 `lpupgrade` + `upgrade.sh`), and the owner READMEs for both sticks |
| `make-release.sh` | builds `looppad-<v>.img.xz`, `looppad-<v>-usb.zip` (upgrade stick) and `looppad-<v>-rollback-usb.zip` (rollback stick) |
| `rollback-sdcard.sh --legacy` | puts a migrated card back on LoopPad_OS, with the card in a PC |
| `tools/loopback-test.py` | audio test through an out-to-in cable, in pusa mode |

## Why JACK2

The platform runs JACK2 instead of JACK1, so that a pedalboard can use more than
one CPU core.

**Why the server is the whole of it.** mod-host already opens one JACK client
per plugin instance (`effect_<n>`, each with its own process callback), so a
pedalboard is already N independent nodes as far as the server is concerned.
jack1 could not exploit that: its engine sorts every client into a single linear
chain of wakeup FIFOs and runs them strictly one at a time, so parallel branches
gained nothing and no pedalboard could exceed one core. jack2 schedules on
activation counts with a thread per client and overlaps whatever does not feed
whatever. There is no per-plugin core assignment to configure anywhere — MOD
never built such a feature, no MOD product ever showed a per-core meter, and
upstream relies on exactly this mechanism and nothing else.

**Two things not to expect.** A strictly serial chain gets slightly *slower*,
because every plugin now costs a client wakeup and the period is only 1.33 ms;
the gain is on boards with genuinely parallel branches, which makes splitting a
board across cores a question of how the board is wired. And `lv2lp1` will not
split at all — it is a single JACK client whose `run()` walks the looper engine
one sample at a time under a lock.

## Current state

Working and verified on hardware: CS4270 sound card, JACK, the MOD stack
(`mod-host` + `mod-ui` at `http://<device>:8888/`), the 4x4 button/LED pad and a
USB Novation Launchpad Mini as control surfaces, USB MIDI in and out with tempo
slaved to MIDI beat clock, A/B upgrades that preserve `/data`, Ethernet DHCP, and
176 LV2 plugins of which **60 have real MOD pedal UIs**.

| Where | Bundles | Notes |
|---|---|---|
| `/usr/lib/lv2` (image) | 188 | 25 LV2 spec bundles + `eg-amp`, plus the 162 shipped effects: mda (36), swh (93), mod-devel (13), davemollen (20). |
| `/data/mod/lv2` | 1 | `lv2lp1`, and pedals from the Pedal Collection. Writable: **your** additions go here too, no reflash needed. |

### Two boards, one card

The same SD card boots either the LP1 (CS4270 codec plus the 4x4 pad) or a plain
Pi 4 with a **Blokas Pisound** HAT and no pad, and works out which one it is on
by itself. Swap the hardware and the first boot notices, picks the right
device-tree overlay and reboots once; every boot after that is direct. `/data` is
never touched, so pedalboards move with the card — and the pad's buttons stay in
the addressing dialog on both machines (inert on the Pisound) so an LP1
pedalboard keeps its assignments after a round trip.

If a Pisound's ID EEPROM will not read, force it with
`echo pisound > /data/config/board_variant`. Details, including why the two
overlays cannot both be loaded, are in
[`Buildroot/README.md`](../Buildroot/README.md).

### The control surfaces

Two of them: the 4x4 front-panel pad, and a Novation Launchpad Mini MK3 plugged
into USB, which adds an 8x8 grid. Either can be switched off; either can simply
be absent. Their buttons switch effects on and off, and the LED behind each one
shows what it is doing:

| LED | Meaning |
|---|---|
| dark | nothing assigned to that button |
| bright green | effect on |
| bright red | effect bypassed |

Assignment is done from the web UI, not from a config file here. Open a plugin,
click the address icon on its on/off switch, and pick a button — the dialog
shows the pad as a 4x4 grid and the Launchpad as an 8x8 one, laid out the way
they sit under your hands. The assignment is stored in the pedalboard like any
other addressing, so it comes back after a reboot; the surfaces and the browser
stay in sync in both directions.

Turn a surface on or off under **Settings → Advanced → Control Surfaces**. That
restarts the web UI, which reconnects on its own after a few seconds; button
numbers do not move, so assignments made to a surface you switch off are still
there when you switch it back on.

Switching the Launchpad off does more than hide its buttons: it hands the device
to MIDI. See below — that half of the change needs a reboot.

This works because `padd` (`package/looppad-pad/`) presents both surfaces to
`mod-ui` as the device's HMI over a single pty, so the whole thing rides on
mod-ui's existing addressing machinery. The only patches to mod-ui are cosmetic:
they lay the actuator list out as grids instead of an 80-row list, and add the
two settings checkboxes. See [`Buildroot/README.md`](../Buildroot/README.md) for
the protocol and the failure modes.

### MIDI

Plug in a class-compliant USB MIDI interface and it is in the graph immediately.
There are no MIDI jacks on the LP1 itself — USB is the way in and out. (On the
Pisound variant its DIN sockets work too, with nothing extra to do.)

**Devices are Shared unless you say otherwise**: they are all merged into one
`All MIDI In`, and a pedalboard connects a plugin to that. Nothing to switch on:
controllers can come and go mid-set and the pedalboard keeps working. A device
that must not be mixed with the rest can be set to **Separate** in the **MIDI
Ports** window. It then has ports of its own on every pedalboard, plugged in or
not, reaches only the pedals cabled to them, and never moves a control or sets
the tempo.

**Clock in:** open the transport box and set **Sync Mode → MIDI**, and the tempo
follows MIDI beat clock arriving from any Shared device — start, stop and continue
included. Delays, modulation and anything else that asks the host for tempo then
run in time with whatever is driving the clock. The setting survives a reboot.
Clock *out* is not implemented. Every route a clock can and cannot take is in
[`MIDI_CLOCK.md`](../MIDI_CLOCK.md).

**A Launchpad is either a control surface or a MIDI device, never both.** While
it is switched on under Settings → Advanced → Control Surfaces it drives buttons
and stays out of the MIDI graph entirely; switched off, it becomes an ordinary
MIDI controller. Reboot after changing that — the audio server decides who owns
a MIDI device when it first sees it.

See [`Buildroot/README.md`](../Buildroot/README.md) for how the chain is put
together, how Shared and Separate devices work, and for the one feature that
cannot work in this image (Ableton Link).

**The effects ship in the image, in `/usr/lib/lv2`.** They are cross-compiled
outside Buildroot by `tools/modplugins/build-plugins.sh` and
`plugins/build-plugins.sh`, which stage into their own build directories;
`post-build.sh` copies whatever they produced into the rootfs. **Run both
scripts before building the image** or you get one plugin — `post-build.sh` says
so loudly, and `make-release.sh` refuses outright.

They live in the read-only rootfs rather than on `/data` so the plugin set moves
atomically with an A/B upgrade, cannot be half-deleted by a full data partition,
and survives `restore-data.sh` from an old backup. `/data/mod/lv2` stays
writable and stays in `LV2_PATH`, so your own plugins still go there without a
reflash — shipped set in the image, additions on `/data`.

`BR2_PACKAGE_MDA_LV2` and `BR2_PACKAGE_SWH_LV2` stay **off**: the Buildroot
versions carry the same URIs as MOD's forks but no `modgui`, so enabling them
would duplicate every entry in the plugin browser. The same trap applies to
`/data` — if you deploy these scripts to a device with `--deploy`, the bundles
appear twice, once from the image and once from `/data`. Clear
`/data/mod/lv2` when upgrading a device that predates this layout.

### Open issues

- The 1.5 GHz CPU pin is stock max; `arm_boost=1` would give 1.8 GHz on this
  Pi 4B Rev 1.5, unmeasured and probably unnecessary (load average ~0.6).

## Facts that cost real debugging time

Read this before diagnosing anything. Each of these produced a confident wrong
conclusion at least once.

- **`mod-host` blocking in `inet_csk_accept` is normal, not hung.** It will not
  service a command on port 5555 until something connects to the *feedback*
  port 5556. Connect 5556 first.

- **`jack_deactivate()` is not a thread join.** It removes a client from the
  graph; the client's process thread stays alive and a callback already in
  flight runs to completion. Only `jack_client_close()` makes the thread go
  away. `mod-host`'s `effects_remove()` relied on the deactivate and freed the
  effect's port buffers, LV2 features and lilv instance *before* closing the
  client, so deleting a pedal from the web UI SIGSEGV'd it in `ProcessPlugin`
  — intermittently, and only ever caught because core dumps are armed. Fixed by
  `0003-effects-close-the-JACK-client-before-freeing.patch`. The reproducer
  needs the effect **bypassed**: the faulting line is inside the
  `effect->bypass > 0.5f` branch, and an earlier attempt that did
  add → connect → remove without setting bypass never reproduced. With bypass
  set, the pre-fix binary dies on the first removal.

- **A package can strip itself, and then `BR2_ENABLE_DEBUG` buys you nothing.**
  `mod-host`'s own Makefile ends its non-debug branch with `LDFLAGS += -s`, so
  even the binary left in `output/build/` had no symbols — there was nothing
  anywhere to resolve a crash address against, and the first core had to be read
  by disassembling and matching instruction patterns by hand. If a build-tree
  binary is unexpectedly stripped, check the package's own link flags before
  reaching for Buildroot's. Fixed for `mod-host` by a patch; see
  `Buildroot/README.md`.

- **busybox `netstat` has no `-p`.** `netstat -ltnp` fails and prints nothing,
  which reads as "not listening" when the socket is fine. Use `netstat -ltn`.

- **The device has no `nc`, no `timeout`, and `/tmp` is tmpfs** (anything copied
  there is gone after a reboot). Use `python3` sockets to talk to mod-host. To
  bound a bench run, background it and `kill` after a `sleep` — `timeout CMD`
  fails with `sh: timeout: not found`, which looks like the *command* is missing
  rather than the wrapper, so the test appears to have run and done nothing.

- **`scp` needs `-O`.** The device's dropbear has no `sftp-server`, so plain
  `scp` fails with `sh: /usr/libexec/sftp-server: not found`. `scp -O` uses the
  legacy protocol and works.

- **mod-ui hangs forever on an HMI port that exists but does not answer.** It
  retries the ping in `call_ping()` indefinitely and never binds 8888. A
  *missing* port is fine (it falls back to `FakeHMI`) — a silent one is not.
  This is why `padd` acks every command it does not understand.

- **Never use `pkill -f <pattern>` over SSH** if the pattern appears in your own
  command line — it matches the SSH session and kills it. Put commands in a
  script file and run that instead.

- **Disabling a Buildroot package does not remove files it already installed**
  into `output/target/`. Purge them by hand before regenerating the rootfs, or
  the "removed" plugins are still in the image.

- **mod-ui's DSP figure is JACK's worst cycle, not its average.** jackd keeps
  the slowest of each 32 cycles (about 43 ms at 64 frames) and smooths that,
  so the meter swings with occasional slow cycles while the typical cycle sits
  well below it: on a 23-pedal board at 1.5 GHz, 64% typical against a meter of
  75-86% peaking in the 90s. The slow cycles come from activity off the audio
  graph - USB traffic (a USB audio interface, padd's LED MIDI), mod-ui's
  once-a-second websocket push, memory-heavy jobs through the shared L2 - not
  from the pedals or from CPU contention between them. `/data/perf/cycleprobe`
  (`tools/cycleprobe/`) measures the real per-cycle times. The CPU layout in
  `/etc/looppad-cpus` (JACK's real-time threads on cores 1-3, every other
  thread and every interrupt on 0) is the fix that measured: it cut the slowest
  cycle by about an eighth of the period. It has to be per thread - pinning
  jackd and mod-host whole leaves ~40 non-RT threads on the audio cores and
  gets less than half of that - which is what jack2 patch 0002 is for.

- **Rebuild before upgrading.** `upgrade-over-ssh.sh` writes whatever image is
  on disk. If the overlay was edited without re-running `make`, the upgrade
  silently ships the old files and looks like it succeeded.

## SD card tooling (repo root)

| Script | Purpose |
|---|---|
| `flash-sdcard.sh` | Full flash of `sdcard.img`. **Destroys `/data`.** Use for a new card or to migrate an old 3-partition card. With `bmap-tools` installed it writes only the ~400 MB that holds data (the release ships a `.img.bmap` for this), several times faster than RPi Imager, which writes all 1.7 GB. A card written with RPi Imager works too: the device expands `/data` to fill the card at first boot. |
| `upgrade-sdcard.sh` | Upgrade with the card in a reader — writes the inactive A/B slot, **keeps `/data`**. |
| `upgrade-over-ssh.sh` | Upgrade a **running** device over the network — same A/B mechanism, no card reader. |
| `rollback-sdcard.sh` | Switch back to the other slot. Writes no rootfs; the old slot is still on the card. |
| `backup-data.sh` / `restore-data.sh` | Save and restore `/data` (dropbear host keys, config). |
| `lib-sdcard.sh` | Shared safety checks and slot helpers (sourced, not run). |

All of them mount on a `mktemp -d` directory, never `/mnt`.

The card layout is A/B: `p1=boot p2=rootfsA p3=rootfsB p4=data`. See
[`Buildroot/README.md`](../Buildroot/README.md) for how slot switching works and
why the kernel is slotted alongside the rootfs.

## Bench tools

| Tool | Purpose |
|---|---|
| `tools/jackthru/` | Minimal JACK client tying capture straight to playback — the simplest analog-path test. |
| `tools/lv2chain/` | Serial LV2 chain in one JACK callback, with offline self-test (`-t`/`-z`) and a level meter (`-v`). Also the capture-noise regression check. Bench instrument; stop mod-host first. |
| `tools/cycleprobe/` | Measures how long the JACK graph really takes, every cycle, as percentiles and as the worst-of-32 that mod-ui's DSP meter is driven by. Read-only: it adds two clients and some connections, never an output. Lives in `/data/perf`, not `/tmp`, so runs can be compared across reboots; run it as `taskset -c 1-3 /data/perf/cycleprobe 30` so it measures from the audio cores. |
| `tools/modplugins/` | Cross-compiles MOD Audio's plugin forks — the ones that ship `modgui` — into a staging dir that `post-build.sh` copies into the image. Covers mod-distortion, mod-utilities, mda-lv2 and swh-lv2. `--deploy` to a device still works for iterating, but writes `/data/mod/lv2`, which now duplicates the shipped set. |
| `plugins/` | Same idea for [Dave Mollen's](https://github.com/davemollen) 20 Rust LV2 plugins, all of which have a MOD pedal UI. Pins each repo to a commit and bootstraps its own Rust toolchain into `plugins/build/`. See [`plugins/README.md`](../plugins/README.md). |
| `padd --selftest` | Not a bench tool but shipped in the image: exercises every LED on both control surfaces and reports button presses, with no MOD stack involved. Stop `S59padd` first. |

`tools/lv2chain` and `mod-host` cannot be useful at the same time; whichever
connects first owns the chain. Note `lv2chain` lives in `/tmp` on the device,
which is tmpfs — redeploy it after every reboot with
`tools/lv2chain/build.sh root@<device>`, or its absence will look like an empty
plugin list rather than a missing binary.

Each has a `build.sh` taking an optional `user@host` to deploy. They build to
`/tmp` on the device (`/data` for plugins and cycleprobe) and are not part of
the image.

The MOD pedalboard UI is at `http://<device>:8888/` — see
[`Buildroot/README.md`](../Buildroot/README.md) for the stack and the `/data/mod`
layout.

## Getting into a device you just flashed

**No SSH key ships in the image.** After writing a card, mount its FAT `boot`
partition on any PC and drop your public key on it:

```sh
cp ~/.ssh/id_ed25519.pub  /media/<you>/boot/authorized_keys
```

On boot, `/etc/init.d/S00mount` installs it and copies it to
`/data/config/authorized_keys`, where it survives future rootfs upgrades — so
you only do this once, and you can remove it from the card afterwards. If you
build your own images, put your key in
`Buildroot/board/looppad_jack/rootfs-overlay/etc/ssh/authorized_keys.root`
instead (gitignored; see the `.example` beside it) and every build authorises
you.

Or let the unit make one: in the web page, Settings, Advanced, SSH Access downloads
a new private key. Its public half goes into `/data/config/authorized_keys` with
the label `looppad-web-page`; the next download replaces the line with that label.

With no key in any of those places SSH refuses every login. Root has no
password, so an HDMI console and a USB keyboard are the way back in.

**The WiFi AP passphrase defaults to `looperlative`**, the same as pusalp1 has
always used. Change it with the Looperlative SysEx (pusa mode) or by editing
`/data/config/hostapd.conf` on the device over ssh.

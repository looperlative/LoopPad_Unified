# LoopPad_Jack — ALSA sound card + JACK/LV2 base platform (Raspberry Pi 4)

Minimal Buildroot Linux image for the Looperlative LP1 hardware, built as a
clean base for a **serial LV2 effects chain**. It brings up the on-board
**CS4270** codec as a real **ALSA sound card** (a proper kernel driver, not the
old `/dev/mem` user-space path), runs **JACK2** on it, and ships the **LV2 +
lilv** stack that mod-host uses to chain plugins.

- Target: **Raspberry Pi 4 (BCM2711), 64-bit (aarch64)**
- Kernel: **rpi-6.12.y**, **PREEMPT_RT** (in-tree; no external patch)
- Buildroot: **2025.02 LTS**
- Audio: **CS4270** (I2C `0x48`, I2S clock master off a 12.288 MHz crystal) ↔
  **bcm2835-i2s** (clock consumer), 48 kHz / S24, via a small custom ASoC
  machine driver + a device-tree overlay.

## Directory layout

```
LoopPad_Unified/Buildroot/
├── build/                              ← created by setup.sh (.gitignore'd)
│   ├── linux/                          (raspberrypi/linux, rpi-6.12.y)
│   ├── buildroot/                      (Buildroot 2025.02 LTS)
│   └── output/                         (build artifacts, sdcard.img)
├── board/looppad_jack/
│   ├── kernel.fragment                 (arm64, RT, ASoC card enabled)
│   ├── config.txt / cmdline.txt / genimage.cfg
│   ├── overlays/looppad-cs4270-overlay.dts
│   ├── rootfs-overlay/…/init.d/{S10network,S11ethernet,S45sound,S60jackd,…}
│   └── rootfs-overlay/etc/mod-hardware-descriptor.json  (pad-only fallback; padd generates the live one)
├── configs/looppad_jack_defconfig
├── board/looppad_jack/patches/           (BR2_GLOBAL_PATCH_DIR)
│   └── dhcpcd/                           (seccomp fix — see "Ethernet" below)
├── package/looppad-soundcard/          (custom ASoC machine driver, snd-soc-looppad.ko)
├── package/looppad-pad/                (padd — the 4x4 pad + USB Launchpad as mod-ui's HMI)
├── package/mod-ui/*.patch              (grid layout + control-surface settings)
└── setup.sh                            ← run this first
```

## How the audio stack fits together

```
CS4270 (I2C 0x48, I2S master, 12.288 MHz xtal, GPIO17 reset)
   │  I2S (48 kHz, 24-bit in 32-bit slots)
bcm2835-i2s  (CPU DAI, clock consumer)      ── built-in
   │
snd-soc-cs4270 codec driver                 ── built-in
snd-soc-looppad machine driver (this repo)  ── module, modprobed by S45sound
   │  pins the I2S frame to 64 BCLK (see below)
   │  ALSA card "LooperlativeLP1" → hw:0
jackd1  (S60jackd, SCHED_FIFO)              ── the JACK server
   │
[future] single lilv-based multi-plugin host client → the LV2 chain
```

The device-tree overlay `looppad-cs4270` (loaded by the firmware via
`dtoverlay=looppad-cs4270` in `config.txt`) enables `&i2s`, instantiates the
`cs4270@48` codec node with `reset-gpios = <&gpio 17 GPIO_ACTIVE_HIGH>`, and adds
the `looperlative,looppad-card` sound node the machine driver binds to.

> **Reset polarity is deliberately `GPIO_ACTIVE_HIGH`**, even though RST is an
> active-low pin in the hardware sense. The `cirrus,cs4270` binding says the
> reset pin "will be deasserted before communication to the codec starts", and
> the driver implements that by setting the gpiod *logical* value to 1 right
> before its first I2C read. So logical 1 has to map to physical HIGH (codec
> running) — which is `ACTIVE_HIGH`. The only in-tree user of this binding
> (`pxa300-raumfeld-tuneable-clock.dtsi`) declares it the same way, and pusalp1
> drives the same pin low-then-high by hand in `codecs.c`. With `ACTIVE_LOW` the
> driver holds the codec in reset and then talks to it, giving:
> ```
> cs4270 1-0048: failed to read i2c at addr 48
> cs4270 1-0048: probe with driver cs4270 failed with error -121
> ```
> with an empty `i2cdetect -y 1` and `platform sound: deferred probe pending`.

> **The machine driver must pin the frame to 64 BCLK.** `looppad_init()` calls
> `snd_soc_dai_set_bclk_ratio(cpu_dai, 64)`. The CS4270 is the clock master and
> always emits 64 BCLK per LRCLK frame whatever the sample width, but
> `bcm2835-i2s` as clock consumer otherwise derives the frame from the sample
> width — `snd_soc_params_to_frame_size()` returns `2 × 24 = 48` BCLK for
> `S24_LE` — and latches the wire at the wrong bit offsets.
>
> This failure is nasty because **every diagnostic looks healthy**: the card
> registers, `hw_params` reports `S24_LE / 48000 / 2ch`, the stream stays
> `RUNNING` with no xruns, and the codec registers are correct and unmuted
> (`0x04 FORMAT = 0x09`, `0x06 MUTE = 0x00` during playback, volumes at 0 dB).
> Only the analog output betrays it: every sample is misaligned, so a pure sine
> comes out of the DACs as **noise**. Same fix as
> `audioinjector-isolated-soundcard.c` and `audioinjector-octo-soundcard.c`.
>
> Quick check: `speaker-test -D hw:0 -c 2 -r 48000 -F S24_LE -t sine -f 440 -l 1`
> should be a clean tone. Stop `jackd` first — it holds `hw:0` exclusively.

---

## Prerequisites

```sh
sudo apt install \
    build-essential git libncurses-dev rsync wget cpio unzip bc \
    python3 file bison flex libssl-dev \
    genimage dosfstools mtools
```

## Step 1 — Set up the build tree

```sh
cd LoopPad_Unified/Buildroot
./setup.sh
```
Clones `raspberrypi/linux` (`rpi-6.12.y`) into `build/linux` and downloads
Buildroot into `build/buildroot`. PREEMPT_RT is enabled via the kernel fragment
— there is no patch step.

## Step 2 — Configure

```sh
cd LoopPad_Unified/Buildroot/build/buildroot
make O=../output BR2_EXTERNAL=../.. looppad_jack_defconfig
```

## Step 3 — Build

```sh
make O=../output          # ~30–60 min first time
```
Output: `build/output/images/sdcard.img`.

## Step 4 — Flash

From the repo root (one level up from `Buildroot/`):

```sh
./flash-sdcard.sh /dev/sdX        # defaults to /dev/sdf
```

This is the **destructive** full flash: it writes all four partitions and wipes
`/data`. It also expands the data partition (p4) to fill the card afterwards.
Use it for a new card or to migrate an old 3-partition card.

Without Linux, write a release's `.img.xz` with Raspberry Pi Imager ("Use
custom", no customisation settings). The device expands `/data` itself at first
boot: `S00mount` runs `looppad-growdata` (`package/looppad-growdata`), which does
nothing on a card already full size or migrated from LoopPad_OS.

To update an already-provisioned card while **keeping `/data`**, use
`./upgrade-sdcard.sh` instead — see "Upgrading without wiping /data" below.

---

## Two boards, one image

The same card boots either of two machines, and works out which one it is on:

| Variant | Hardware | ALSA card id | Pad |
|---|---|---|---|
| `lp1` | Looperlative LP1: CS4270 on I2S + the 4x4 I2C pad | `LooperlativeLP1` | yes |
| `pisound` | plain Pi 4 + Blokas Pisound HAT | `pisound` | no |

**Their overlays cannot coexist.** Both machine drivers claim the single
`bcm2708-i2s.0` CPU DAI with opposite clock roles — the CS4270 is master off a
12.288 MHz crystal, the Pisound's ADC is master — and which one wins is not
deterministic. So exactly one `dtoverlay=` line lives in `/boot/looppad-board.txt`,
which `config.txt` pulls in with `include`, and `S06boardvariant` rewrites it
when it sees the other board and reboots once.

**A swap costs one reboot, and only the first time.** Move the card, and the
first boot detects the mismatch, rewrites the file and reboots; every boot after
that is direct. `/data` is untouched, so pedalboards move with the card.

**LP1 is the safe default and the stable attractor.** A Pisound always announces
itself — it is a HAT with an ID EEPROM that the firmware reads before the kernel
starts and exposes at `/proc/device-tree/hat/`. An LP1 has nothing to announce.
So "no evidence of anything" resolves to `lp1`, which is exactly the LP1's
signature when the wrong overlay is loaded, and makes detection converge after
at most one switch instead of ping-ponging. Detection order:

```
0. /data/config/board_variant says lp1 or pisound   -> that, unconditionally
1. a CS4270 answers, or the pad's expanders answer  -> lp1
2. the HAT EEPROM says Pisound                      -> pisound
3. nothing at all                                   -> lp1
```

Rule 1 before rule 2 means no HAT EEPROM can take audio away from a board whose
codec is answering.

If a Pisound's EEPROM will not read, force it:

```sh
echo pisound > /data/config/board_variant     # or lp1, or delete for auto
```

| Piece | Where |
|---|---|
| detection + switch | `rootfs-overlay/etc/init.d/S06boardvariant` |
| the one overlay line | `/boot/looppad-board.txt` (device state, seeded by `post-image.sh`) |
| detected board | `/run/looppad-variant` (read by `padd`) |
| overlay actually loaded | `/run/looppad-dt` (read by `S45sound`) |
| card that registered | `/run/looppad-card` (read by `S60jackd`) |
| loop guard | `/data/.board-switch`, max 2, cleared on convergence |
| manual override | `/data/config/board_variant` |

Things that trip people up here:

**`i2cdetect` cannot tell you whether the CS4270 is there.** It prints `UU`
whenever an i2c *client* is registered at the address, which the LP1 overlay
does from the device tree whether or not the driver's probe succeeded. On a
Pisound booted with the LP1 overlay you get a `UU` at 0x48 and no codec.
`S06boardvariant` checks for the *driver link* at
`/sys/bus/i2c/devices/1-0048/driver` when a client exists, and only falls back
to a bus probe when the address is genuinely free.

**The pad's 0x20/0x24 expanders are corroborating evidence only.** They sit
behind the GPIO 27 reset that nothing has pulsed that early in boot, so a
negative result proves nothing.

**`looppad-board.txt` is device state, like `slot.txt`.** The upgrade scripts
copy `config.txt` but deliberately not this file — otherwise every upgrade would
flip a Pisound back to the CS4270 overlay. A rollback does not change it either.

**`CONFIG_SND_PISOUND`, not `CONFIG_SND_SOC_PISOUND`.** The fragment used to
carry the latter, sitting in the middle of the HAT-disable list looking
effective. There is no such symbol in this kernel, so the driver had been built
all along. It is `=y` now, with `CONFIG_SPI_BCM2835=y`, because there is no
udev or mdev in this image and nothing autoloads modules — and `pisnd_spi_init()`
returns `-EPROBE_DEFER` if the SPI controller has not registered its slave yet.

**The Pisound has no writable mixer.** Its two controls are declared read-only
with a getter that hardcodes 100 and 1, so `amixer sset` returns `EPERM` and
there is nothing for `alsactl` to save. `S45sound` skips mixer setup entirely on
that board and never writes a state file for it; output level is the physical
knob. ALSA state is per card id (`/data/alsa/asound.state.LooperlativeLP1`), so a
file written on one board is never restored on the other.

**`padd` never touches GPIO 27 or i2c-1 on the Pisound.** `pad_led_init()` does a
raw `/dev/mem` read-modify-write of `GPFSEL2`, which also holds GPIO 24/25/26 —
all claimed by the pisound driver — and that write bypasses pinctrl entirely, so
nothing would stop it. One gate at the top of `pad_start()` covers it.

**Pad 1–16 stay in the descriptor on both boards**, inert on the Pisound. That is
deliberate: mod-ui silently drops addressings for actuators missing from the
descriptor and the next save makes the loss permanent, so a pedalboard authored
on the LP1 has to survive a round trip through the Pisound box. Same reason the
hw_ids never shift.

## Verifying the sound card on the device

```sh
cat /run/looppad-variant        # lp1 or pisound
cat /boot/looppad-board.txt     # the overlay line in force
aplay -l ; arecord -l           # card 0: LooperlativeLP1, or pisound
```

On the LP1:

```sh
dmesg | grep -i cs4270          # "found device at i2c address 48", card registered
ls /sys/bus/i2c/devices/1-0048/driver     # -> .../drivers/cs4270
speaker-test -D plughw:CARD=LooperlativeLP1 -c 2 -r 48000 -F S24_LE
alsamixer -c LooperlativeLP1    # CS4270 Master Playback Volume etc.
```

On the Pisound:

```sh
dmesg | grep -i pisnd           # "Detected pisound", serial / fw / hw versions
ls /sys/bus/spi/devices/        # spi0.0
speaker-test -D plughw:CARD=pisound -c 2 -r 48000
```

## MOD Audio (mod-host + mod-ui)

The pedalboard stack. **`mod-host`** hosts LV2 plugins in a JACK client and takes
commands on TCP **5555** (feedback on 5556); **`mod-ui`** is a tornado web app
that drives it and renders each plugin's MOD interface.

```
http://<device>:8888/
```

Both start automatically after `S60jackd`:

```sh
/etc/init.d/S65modhost {start|stop|restart|status}
/etc/init.d/S66modui   {start|stop|restart|status}
```

### The control surfaces (padd)

Two surfaces, one daemon:

| Surface | Buttons | Transport | Actuators |
|---|---|---|---|
| built-in pad | 4x4 | I2C + a `/dev/mem` GPIO reset | `Pad 1`…`Pad 16`, hw_id 0–15 |
| Novation Launchpad Mini MK3 | 8x8 | USB MIDI (ALSA rawmidi) | `LP A1`…`LP H8`, hw_id 16–79 |

Buttons switch effects on and off; the LED behind each is dark when nothing is
assigned, **green** when the effect is on and **red** when it is bypassed.

Assignment happens in the web UI, through mod-ui's ordinary addressing dialog:
open a plugin, click the address icon on its on/off switch, and pick a button
out of the 4x4 or 8x8 grid. It is stored in the pedalboard bundle like any other
addressing, so it survives a reboot, and the surfaces and the browser track each
other in both directions.

**The surfaces are presented to mod-ui as this device's HMI.** That is the whole
design, and it is why there is no button-to-effect config file: mod-ui already
has an addressing system, and it is entirely data-driven off a JSON descriptor
plus a serial protocol. Supplying both was far less work than inventing a
mapping layer, and it means assignments persist, appear in the UI, and survive
snapshot and pedalboard loads without `padd` knowing what a pedalboard is.

**It has to be one daemon.** mod-ui takes a single `MOD_HMI_SERIAL_PORT`, opens
it once at startup and never retries, so a second surface cannot be a second
process with its own pty. Both multiplex behind `/dev/ttyHMI0`.

```
 pad hardware                    padd                        mod-ui
 ────────────                    ────                        ──────
 2x I2C LED drivers  ◄──────►  LED thread
   0x20 / 0x24                 (SCHED_FIFO,
   on /dev/i2c-1                1 ms/column)
 GPIO 27 = their reset               │ self-pipe
                                     ▼
 Launchpad Mini MK3  ◄──────►    poll loop  ◄──────►  pty  ◄──────►  /dev/ttyHMI0
 /dev/snd/midiC*D0               (also: inotify              │
 (snd-usb-audio)                  on /data/config            ▼
                                  and /dev/snd)          mod-host
```

| Piece | Where |
|---|---|
| daemon | `package/looppad-pad/src/` → `/usr/bin/padd` |
| actuator list, live | `/data/config/mod-hardware-descriptor.json` (generated by `padd`) |
| actuator list, fallback | `rootfs-overlay/etc/mod-hardware-descriptor.json` (pad only) |
| which surfaces are on | `/data/config/pad_enabled`, `/data/config/launchpad_enabled` |
| restart helper | `src/looppad-hmi-restart` → `/usr/bin/looppad-hmi-restart` |
| startup | `rootfs-overlay/etc/init.d/S59padd` |
| mod-ui wiring | `S66modui` (`MOD_DEV_HMI=0`, `MOD_HMI_SERIAL_PORT`, `MOD_HARDWARE_DESC_FILE`) |
| web UI patches | `package/mod-ui/000{1,2,3}-*.patch` |
| log | `/var/log/padd.log` |

`pad_led.c` is a **verbatim copy** of the driver from
`pusalp1`. Keep it that way — it is the field-proven part, and diverging it stops
fixes flowing between the two products. Only `bcmhw.h`/`pad_gpio.c` are local: a
two-function stand-in for that project's Broadcom register layer, deliberately
named to match so the copy needs no edits.

The Launchpad protocol constants in `launchpad.c` — programmer-mode SysEx, the
row table, the colour-spec message layout, the palette indices — came from the
same tree's `launchpad.c`. Only the constants: everything that file does with
them is looper state, so the LED policy here was written fresh.

`python-pyserial` is no longer speculative — mod-ui uses it to open this port.

#### Enabling and disabling surfaces

One value per file under `/data/config`, the same idiom as `pad_rotation`.
**Absent means enabled**, so a device that has never been configured comes up
with both on:

```sh
echo 0 > /data/config/launchpad_enabled     # off
echo 1 > /data/config/launchpad_enabled     # on
```

Or from the browser: **Settings → Advanced → Control Surfaces**.

Either way `padd` notices through inotify, regenerates the descriptor and runs
`looppad-hmi-restart`, which stops mod-ui, restarts `padd` and starts mod-ui
again — **in that order**, because mod-ui must not be holding the pty while it
is replaced.

Enabled but absent is a normal state, not an error. The pad may be enabled on a
board with no I2C, and the Launchpad is hotplug — plug it in at any time and it
lights up with whatever is currently addressed to it.

#### When a press does nothing

A button that silently fails to act can die in three places, and from the
outside they look identical. `/data/config/trace_buttons` makes `padd` log both
ends of its own path so they can be told apart by counting:

```sh
echo 1 > /data/config/trace_buttons     # then looppad-hmi-restart
```

`trace note` is one line per decoded MIDI note, upstream of every filter;
`trace sent` is one line per frame that reached mod-ui. A press missing from the
first never left the Launchpad; present in the first and missing from the second
was dropped by `padd`; present in both and still inert died downstream. Absent
means off, and it costs nothing when off.

`padd` also reports, at most once every ten seconds, when `hmi_link_send()`
drops a frame because the pty backed up. That is silent data loss the code used
to ignore entirely — the send returns -1 and the press is simply gone.

#### Bench testing, no MOD stack involved

```sh
/etc/init.d/S59padd stop
padd --selftest        # all red, all green, all off, then each button in turn,
                       # then reports presses. Ctrl-C to stop.
```

That exercises the I2C driver, the `/dev/mem` GPIO reset, the Launchpad's MIDI
path and both coordinate mappings in one go, and it says up front which surfaces
it actually found. To test the protocol without pressing anything, run `padd
--port /tmp/ttyHMI0` and drive it from `python3` — messages are **NUL-terminated,
not newline-terminated**, and every one is answered:

```python
fd = os.open("/tmp/ttyHMI0", os.O_RDWR | os.O_NOCTTY)
os.write(fd, b'a 2 "TUBE SCREAMER" 1 "" 0.000000 1.000000 0.000000 0 0\0')
os.read(fd, 64)          # b'r 0'   -> pad 3 lights green
os.write(fd, b's 2 1.000000\0')     # -> pad 3 goes red
```

#### Traps in this path

**Answer the ping or lose the web UI.** If `/dev/ttyHMI0` exists but nothing
replies to `pi`, mod-ui retries forever in `call_ping()` and never finishes
starting — port 8888 never binds. An *absent* port is handled cleanly (mod-ui
falls back to `FakeHMI`); a silent one is not. `padd` therefore answers `r 0` to
every command it does not understand, and `S66modui` sets `MOD_DEV_HMI=1` unless
the port actually exists.

**`MOD_DEV_HMI=1` is not mandatory.** Earlier revisions of this README said
mod-ui "waits on a real HMI and never finishes starting" without it. That is
only true for the silent-port case above; with no port at all it falls back
cleanly. `MOD_DEV_HMI=0` is now the normal setting.

**mod-ui quotes text fields, and labels contain spaces.** `normalize_for_hw()`
wraps labels, units and scale-point names in double quotes. Splitting the line
on whitespace alone turns `"TUBE SCREAMER"` into two tokens and shifts
`var_type`, `value`, `max` and `min` each one place left. The numbers still
parse — they are just the wrong numbers, and the pad lights the wrong colour for
no visible reason. `hmi_link.c`'s parser is quote-aware for this reason.

**`control_add` sends value, then MAX, then MIN.** In that order. It reads
backwards and is easy to swap; `mod/hmi.py`'s `control_add()` is the reference.

**Bypass is inverted relative to the LED.** The addressed value *is* the bypass
state: mod-ui's `hmi_parameter_set()` does `bypassed = bool(value)`, so `1.0`
means the effect is switched out. Green is `value == 0`. Get this backwards and
the pad is green exactly when the effect is silent, which looks plausible until
you listen.

**Restarting `padd` does not reconnect a running mod-ui.** The old pty is gone
and mod-ui holds a dead stream; restart `S66modui` too.

**Four phantom releases at startup are expected.** `pad_led.c` initialises
`lastcdata = 0` (all columns reading as pressed), so the first scan emits one
release per column of physical row 0 — logged as pads 13, 14, 15, 16 at
rotation 0. They are harmless: nothing is addressed that early, and releases are
ignored for latching controls. Do not go looking for a wiring fault.

**pad_led's `col` runs vertically on this chassis, `row` horizontally.** The
pads are numbered in reading order (Pad 1 top-left, 1-2-3-4 across the top), so
`padd`'s `hw_id_to_colrow()` is `col = N/4, row = N%4` — the transpose of what
the names suggest. This is a reflection, not a rotation, so `pad_set_rotation()`
cannot express it; `colrow_to_hw_id()` is its exact inverse and the two must
change together, or presses land on a different effect than the LED they lit.

**Pad orientation** is `/data/config/pad_rotation` — `0`, `90`, `180` or `270`,
read at startup. It rotates the LED map and the button coordinates together, so
`hw_id` N is always the same physical button as far as mod-ui is concerned.

**`padd` pins itself off the isolated CPUs.** Its LED thread runs `SCHED_FIFO` at
maximum priority and wakes every millisecond, which outranks jackd's `-P70`. It
reads `/sys/devices/system/cpu/isolated` at startup and avoids those cores, so
`isolcpus=3` in `cmdline.txt` is the single source of truth — there is no
affinity setting to keep in sync.

**Actuator ids must never shift when a surface is disabled.** `Addressings.load()`
skips any addressing whose actuator uri is not in the descriptor, and the next
pedalboard save writes only what is in memory, making the loss permanent. So the
pad is always hw_id 0–15 and the Launchpad always 16–79, whether or not either is
enabled. Turning the Launchpad off and back on leaves its assignments intact
precisely because of this. Renumber them and you will quietly eat the player's
pedalboards.

It used to do that with no log, no warning and nothing in the UI, which is how a
Pisound box with `pad_enabled=0` ate the pad half of a pedalboard authored on an
LP1 and presented it as "the MIDI links are missing". `load()` now prints a NOTE
naming the dropped actuator and the bundle — see
`package/mod-ui/0009-addressings-say-when-an-addressing-is-dropped.patch`. It is
still a loss; it is just no longer a silent one. Disabling a surface omits its
actuators from the descriptor entirely, so anything addressed to them is dropped
on the next load whether or not the ids of the *other* surface moved.

**A Launchpad button cannot reach the middle of an enumeration.** `padd` knows
only bypass, toggled, trigger, momentary and reverse — there is no
`FLAG_CONTROL_ENUMERATION`. An enumeration or `:presets` addressing therefore
falls into `handle_button()`'s latching branch, which flips to whichever end of
the range it is not currently nearer to, so only the first and last values are
reachable and everything between them is unaddressable. Not dropped — genuinely
unreachable. Stepping through an enumeration needs a real mode in `padd` and a
matching entry in the descriptor's `"modes"` string.

**mod-ui reads the actuator list exactly once.** `Addressings.__init__` snapshots
it and nothing calls `init()` again; no signal handler reloads it. A browser
refresh is not enough — `HARDWARE_PROFILE` comes from that snapshot. This is the
entire reason `looppad-hmi-restart` exists.

**A restart helper, not an in-process restart.** `padd` is one of the two things
being restarted and the script that restarts it is the one it spawned, so the
helper `setsid()`s out of `padd`'s process group first. It also resets `SIGCHLD`
to `SIG_DFL` before `exec`: `SIG_IGN` survives `exec`, and a shell that cannot
reap its own children never gets an exit status out of `start-stop-daemon`.

**The Launchpad is spoken to over rawmidi, not ALSA seq or JACK MIDI.** It is a
class-compliant USB MIDI device, so `snd-usb-audio` (`CONFIG_SND_USB_AUDIO=y`,
`CONFIG_SND_RAWMIDI=y`) gives it a plain character device at
`/dev/snd/midiC<card>D0` that `read`/`write`/`poll` all work on. No `alsa-lib`
dependency. Discovery is a scan of `/proc/asound/cards` for a card mentioning
"Launchpad". The sequencer *is* now built in and `jackd` *does* now start with a
MIDI backend — see [MIDI](#midi) — but none of that is in this path; `padd` still
talks to the device directly, and the two arrangements are kept apart on purpose.

**Programmer mode, or the grid does nothing useful.** The MK3 boots into its
session layout. `F0 00 20 29 02 0D 00 7F F7` switches it to programmer mode,
where the 8x8 grid is notes 11–88 (`<row><col>`, **11 at the bottom left**) and
LEDs are set by SysEx. `padd` numbers `LP A1`…`H8` with **A at the top**, which
is the opposite direction — `launchpad_index_to_note()` is the only place that
inversion is allowed to live.

**The top CC row (91–98) and the right scene column (x9) are deliberately unused.**
`launchpad_note_to_index()` rejects them, they are not in the descriptor, and
they stay dark. If you ever want them, they are 16 more actuators and an L-shaped
grid in the addressing dialog.

**LED writes are diffed and batched.** `launchpad_flush()` compares against a
shadow of what the device is showing and sends only the changes, up to 24 pads
per SysEx — a pedalboard load touching all 64 costs three messages, not sixty-four.
`launchpad_configure()` records the grid as blank rather than unknown, because it
just cleared it. Blinking uses the device's own flashing mode, so there is no
timer in the poll loop and no periodic MIDI traffic.

**Restarting `padd` does not reconnect a running mod-ui** — see above; it is the
same trap that shapes the restart ordering.

### MIDI

MIDI on this box is USB only. There are no DIN or TRS jacks on the LP1 and no
UART is enabled — plug in a class-compliant USB MIDI interface. On the Pisound
variant its DIN pair comes along for free, because the `snd-pisound` driver
presents it as an ordinary rawmidi device like any other.

The chain from a socket to a plugin is:

```
USB MIDI device
  -> snd-usb-audio            rawmidi device, /dev/snd/midiC*D*
  -> snd-seq-midi             a sequencer client per rawmidi device
  -> jackd ... -X seq         mirrors sequencer ports into the JACK graph
     (the ALSA seq bridge)        as system:midi_capture_N / system:midi_playback_N
  -> mod-host:midi_in         auto-connected, by port flags, not by name
  -> the plugin               MIDI events, and tempo
```

**Three pieces had to be added to make that chain exist**, and all three are the
kind of thing that looks optional until nothing works:

1. `CONFIG_SND_SEQUENCER=y` in `kernel.fragment.in`. This used to read
   `CONFIG_SND_SEQ=m`, which is not a symbol in this kernel and did nothing —
   the same phantom-symbol mistake documented for `CONFIG_SND_SOC_PISOUND`. It
   is `=y` for the usual reason: devtmpfs only, nothing autoloads.
   `SND_SEQ_MIDI`, the bridge that actually gives a rawmidi device a sequencer
   client, is `def_tristate SND_RAWMIDI` and follows on its own.

2. `-X seq` on the `jackd` command line in `S60jackd`, **at the end of the line,
   after `-d alsa` and its arguments.** Under jack2 `-X` means two different
   things depending on where it sits: before the backend it loads an *internal
   client* by name, and as a backend parameter
   (`linux/alsa/JackAlsaDriver.cpp`, `case 'X'`) it selects the MIDI bridge.
   Put it in the wrong place and jackd starts cleanly, audio works, and there
   are no MIDI ports and not one word in the log about why. Check with
   `jack_lsp | grep midi` after any change, never by ear.

   This was `-X alsa_midi` *before* `-d` under jack1, where `-X` registered a
   slave driver by name — see the history of this branch if you are comparing
   against the jack1 tree.

3. Three patches to jack2, in `board/looppad_jack/patches/jack2/`:
   - `0001`: the MIDI-device ignore list described under "Who owns the
     Launchpad" below.
   - `0002`: real-time threads go on the cores in `JACK_RT_CPUS`.
   - `0003`: copy only the used part of the connection graph. JACK copied all
     18 MB of it for every port or cable made or removed, about 11 ms that
     starved the audio cores of memory, so every such change clicked.

**jack2 needs far less patching here than jack1 did, and it is worth recording
why, because two of the three jack1 patches are gone rather than forgotten.**

- *Port naming.* mod-ui filters its MIDI device list with
  `name.startswith("system:midi_")` and takes the display name from the alias.
  jack1's bridge did not produce those names — the code was present in
  `jackd/engine.c` but wrapped in `#if 0 // do not do this for MIDI`, and even
  enabled it only matched the *master* backend (`alsa_pcm`) while hardware MIDI
  came from the `alsa_midi` **slave** driver, so the branch was unreachable. It
  needed a patch to turn on and a second fix to make reachable. jack2 does the
  whole thing itself: `linux/alsa/alsa_seqmidi.c` `port_create()` builds
  `"system:midi_capture_%d"` / `"system:midi_playback_%d"` directly and hangs
  the ALSA client name on as an alias. **Patch retired, nothing to carry.**

- *RT priority for the sequencer threads.* jack1's bridge ran its input and
  output threads from a plain `pthread_create(..., NULL, ...)` — SCHED_OTHER
  feeding a SCHED_FIFO graph — and the input thread timestamps each event
  against `jack_frame_time()` as it reads it, so scheduling delay was written
  into the timestamp and could not be recovered downstream. That needed a patch.
  jack2 has no such threads: `alsa_seqmidi_read()`/`write()` are called straight
  out of `alsa_driver_read()`/`write()` (`linux/alsa/alsa_driver.c:1658`), i.e.
  **on the driver's own RT thread**. The only extra thread is `port_thread`,
  which does port add/remove housekeeping and correctly does not want RT.
  **Patch retired — the problem does not exist in this architecture.**

- *The ignore list* is the one that had to be re-ported rather than dropped, and
  it is a re-port and not a copy: jack1's version patched `a2j_port_create()` in
  the a2j-derived `drivers/alsa_midi/port.c`, and jack2 has no such driver. See
  the patch header for the details.

**The aliases are jack2's native format, and mod-ui was written for exactly
that.** `alsa_seqmidi.c` sets two aliases per port, the first being
`alsa_pcm:<ALSA client name>/midi_capture_N`. That is precisely the shape mod-ui
parses — `midi_port_alias_to_name()` in `mod/host.py` splits on `:` and then
replaces `/midi_capture_` / `/midi_playback_`, and the Midi-Through filter in
`utils/utils_jack.cpp` matches the literal prefix `alsa_pcm:Midi-Through/`. Under
jack1 the local patch had to *synthesise* that format for mod-ui's benefit;
here it is what the server produces anyway. The jack1 note about stripping an
`(in)`/`(out)` suffix from the alias is gone with it: that suffix existed only
because jack1's bridge put both directions of a device on one client and needed
unique port names. jack2 names them `system:midi_capture_N` and
`system:midi_playback_N`, which cannot collide, so there is no suffix to strip.

#### Upgrading a jack1 device: MIDI needs rewiring once

This is the one part of a jack1 → jack2 upgrade that is not transparent, and it
is worth knowing before you flip the slot. `/data` is preserved, plugins and
audio wiring come across untouched, but **saved pedalboards lose some of their
MIDI device bindings**, for two independent reasons.

*Names change.* mod-ui re-attaches a pedalboard's MIDI devices by matching the
name it derives from the port alias against the name stored in the bundle
(`mod/host.py`, `if name not in mappedOldMidiIns.values(): continue`). jack1
derived that name from the ALSA **port** name; jack2 derives it from the ALSA
**client** name plus a port index. They agree only when the ALSA port is already
called `<client> MIDI <n>`. Measured on `modpad`:

| stored by jack1 | derived under jack2 | |
|---|---|---|
| `Morningstar MC6MK2 MIDI 1`–`4` | `Morningstar MC6MK2 MIDI 1`–`4` | matches |
| `SINCO SMC Mixer Private` | `SINCO MIDI 1` | differs |
| `SINCO SMC Mixer Master` | `SINCO MIDI 2` | differs |
| `Virtual Raw MIDI 3 0 VirMIDI 3 0` | `Virtual Raw MIDI 3 0 MIDI 1` | differs |

*Numbering changes too.* The `system:midi_capture_N` indices are assigned in
discovery order, and that order is not the same:

| | jack1 | jack2 |
|---|---|---|
| `midi_capture_2,3` | SINCO ×2 | Morningstar MC6MK2 1–2 |
| `midi_capture_4`–`7` | Morningstar ×4 | MC6MK2 3–4, then SINCO ×2 |
| `midi_capture_8` | VirMIDI | VirMIDI |

So a device whose name still matches is remapped correctly by mod-ui — that
matching exists precisely because "MIDI devices might change port names at any
time" — and a device whose name changed has to be reselected and the pedalboard
re-saved. Check `midi_capture_8` in particular if you use the VirMIDI loopback:
that is padd's route for pad presses no plugin has claimed.

**A jack2 quirk that looks like a bug and is not.** The alias on a *capture*
port reads `midi_playback_`:

```
system:midi_capture_2
   alsa_pcm:Morningstar-MC6MK2/midi_playback_1
```

`midi_port_alias_to_name()` rewrites `/midi_capture_` and `/midi_playback_` to
the same ` MIDI `, so the derived name is identical either way and nothing
downstream can tell. Do not "fix" it.

**One list gets shorter, correctly.** `Midi Through` was visible as a capture
device under jack1, because its alias `alsa_midi:Midi Through Port-0` never
matched the `alsa_pcm:Midi-Through/` prefix that `utils_jack.cpp` filters on.
jack2 replaces the space with `-` when sanitising, producing
`alsa_pcm:Midi-Through/midi_playback_1`, which matches — so it is now hidden.

#### Who owns the Launchpad

A Launchpad is either a control surface or a MIDI device, **never both**, and
which one is `/data/config/launchpad_enabled` (the checkbox in Settings →
Advanced → Control Surfaces).

Exclusive rawmidi access does not decide this on its own. Whoever opens the
device first wins and the loser fails, so the answer would depend on ordering:
`S59padd` beats `S60jackd` at boot, but a Launchpad plugged in later is a genuine
race between `padd`'s inotify watch on `/dev/snd` and the sequencer announcement
that drives jack's bridge. If jack wins that race, `padd`'s open returns `EBUSY`
and **the grid silently stops working** — with no error anyone would look for.

So the exclusion is stated rather than raced for. `padd` writes
`/run/looppad-midi-ignore` at startup and whenever the setting changes; the
patched `alsa_seqmidi` bridge reads it before registering a port and skips any
device whose ALSA sequencer client name matches. One substring per line,
case-insensitive, `#` comments allowed; a missing file excludes nothing. The
match string lives in **one** place, `LP_DEVICE_MATCH` in `lp_midi.h`, shared
with the `/proc/asound/cards` scan, so the two cannot drift apart and leave the
device claimed by both or by neither.

Set `JACK_MIDI_IGNORE_FILE` to test this without the hardware.

This is also what keeps the Launchpad out of `All MIDI In`. A port that is never
registered cannot be linked, so `looppad-midi-router` needs no rule about the
Launchpad — and must not have one, or it would also exclude the device when
`launchpad_enabled=0`, which is exactly when it *should* be treated like any
other controller. See "Shared and Separate MIDI devices" below.

**Toggling the setting needs a reboot to change the MIDI role.** `padd` restarts
itself and mod-ui, which is enough for the button list, but jackd decides who
owns a MIDI device when it registers the port — which for an already-attached
device happened at startup. Restarting jackd instead would tear down every plugin
and connection in the pedalboard, which is more than a settings toggle should do
to someone who is playing. The settings page says so.

#### Clock in

Tempo comes from MIDI beat clock on that same input. Turn it on in the web UI's
transport box: **Sync Mode → MIDI**. It is stored in the user profile
(`transportSource`) and survives a reboot.

None of that machinery is ours. mod-host reads `0xF8` ticks in its global process
callback, filters the jitter, clamps to 20–280 BPM, and honours `0xFA`/`0xFB`
(start/continue) and `0xFC` (stop) — all verified on hardware; `0xFC` puts JACK's
transport back to `Stopped` at frame 0. One upstream wrinkle: a MIDI Stop changes
the transport but does **not** reliably produce a `transport` message on
mod-host's feedback socket, so a UI indicator watching that socket can show
"rolling" after an external stop. Nothing audible depends on it — plugins read
the transport from JACK, which is correct. It is also JACK timebase master, so tempo
reaches plugins three ways: a `time:Position` atom on any event-in port that
declares `lv2:supportsEvent time:Position`, the designated control ports
`time:beatsPerBar`/`beatsPerMinute`/`speed` written every cycle, and — for
plugins that ask for it with `mod:rawMIDIClockAccess` — the raw bytes. A plugin
with none of those cannot see the tempo, and that is a property of the plugin.

Ticks spaced more than 200 ms apart (below ~12.5 BPM) reset the filter by design.
Song Position Pointer (`0xF2`) is not handled; upstream has it as a TODO.

MIDI clock **out** is not wired up. It is not a mod-host feature at all — it is
the `urn:mod:mclk` LV2 plugin loaded as instance 9993, which is not built here,
and mod-ui only exposes it from the HMI menu path rather than the web UI.

#### Program Change

Upstream gives Program Change two uses, both global, both selected by MIDI
channel in the user profile: load pedalboard *n* of the current bank
(`midiChannelForPedalboardsNavigation`) and load snapshot *n*
(`midiChannelForSnapshotsNavigation`). **Both default to off**, and mod-host
discards a `0xC0` on any channel that is not enabled — `g_monitored_midi_programs`,
set from `monitor_midi_program`. There is no web-UI control for either: upstream
sets them from the HMI menu, which `padd` does not expose, so the only way in is
to stop mod-ui, edit `/data/mod/data/profile5.json`, and start it again. Do not
give the two settings the same channel — `host.py` tests the pedalboard channel
first with `if`/`elif`, so snapshots would never fire.

**A Program Change can also be MIDI-learnt onto a control**, which upstream does
not do; see
`patches/mod-host/0008-effects-let-a-Program-Change-drive-an-addressing.patch`
and `package/mod-ui/0007-midi-program-change-as-an-addressing.patch`. It enters
the ordinary assignment table as the pseudo-controller
`MIDI_PROGRAM_AS_CC_BASE + program`, exactly as upstream already puts pitchbend
in there as controller 131, and shows up as `MIDI Ch.<n> PC#<program>`.

Three consequences worth knowing:

- **A bound program does not navigate.** Navigation is what an *unbound* Program
  Change means: the lookup runs first and the navigation event is queued only if
  nothing matched. That is what lets one channel carry both — the programs bound
  to controls fire those controls, every other program still selects a snapshot.
  It also means a bound program works with navigation switched off, which is the
  default.

- **A Program Change carries no value**, so it only binds to a control that does
  not need one. A trigger fires — and unlike a CC there is no release message to
  fire it a second time, which is the whole reason to prefer it for a footswitch.
  A toggle and plugin bypass *flip*, because a fixed value would otherwise mean
  "always on" and the switch could never turn anything off. A continuous control
  has nothing to take from it: mod-host refuses the assignment at learn time, so
  pressing the switch on a knob leaves MIDI learn armed rather than creating a
  binding that does nothing.

- **Such a pedalboard is not portable to stock MOD software.** `utils_lilv.cpp`
  rejects any `midi:controllerNumber` at or above `MAX_MIDI_BINDING_CONTROL` when
  it loads a pedalboard, and upstream's bound is 255 - so a program change reads
  as a controller number that cannot exist and the binding is dropped. That gate
  is also why this did not work here at first: the binding saved correctly and
  vanished on every load, needing a re-learn after each restart. Pitchbend's 131
  passes the bound at either value, which is why pitchbend never showed it.

#### One thing that cannot work in this image

Worth knowing before spending an afternoon on it:

- **Ableton Link.** `mod-host` needs `hylia` to have been available at build
  time; there is no such package here, so `transport_sync link` returns
  `ERR_ABLETON_LINK_UNAVAILABLE` (-402). mod-ui does not check that reply — it
  stores the choice and lights the widget regardless — so the failure is
  completely silent. The menu entry is removed by
  `package/mod-ui/0004-transport-drop-the-unavailable-ableton-link-mode.patch`.

### Shared and Separate MIDI devices

Every MIDI device is one or the other, **for the whole unit**, set in the web
page's **MIDI Ports** window:

| | Shared (the default) | Separate |
|---|---|---|
| on the pedalboard | `All MIDI In` / `All MIDI Out` | ports of its own, in and out |
| assigned controls, program changes, tempo | yes | never |
| reaches | what is cabled to `All MIDI In` | what is cabled to its port |
| while unplugged | nothing to see | ports and cables stay |

Separate is for two controllers that send the same message on the same channel,
meant for different pedals. After the merger nothing can tell them apart.

**Two of the same model are always together**, both Shared or both on one set of
Separate ports. They report the same name, and the name is all there is to go by
that does not depend on which USB socket was used.

**How it works.** `looppad-midi-router` (`package/looppad-midi-router`) is a JACK
internal client that mod-host loads with the merger and the broadcaster, and it
makes *every* link between hardware and the graph:

```
Shared:    system:midi_capture_N -> mod-midi-merger:in
           mod-midi-broadcaster:out -> system:midi_playback_N
Separate:  system:midi_capture_N -> looppad-midi-router:capture_<device>_<n>_hw
                                    looppad-midi-router:capture_<device>_<n> -> pedalboard
           and the same the other way for playback
```

The Separate ports are **permanent**: they are made from the list in
`/data/config/midi_separate` (written by mod-ui, watched with inotify), not from
what is plugged in. A pedalboard is cabled to those, so loading and saving it
never depend on the hardware, and the router links a device whenever it appears.
In a bundle they are `midi_separate_capture_<device>_<n>` and
`midi_separate_playback_<device>_<n>`.

mod-host's own input is connected to the merger and Midi Through only, which is
why a Separate device cannot move a control, change a pedalboard or set the
tempo. Nothing filters it; it is simply not there.

**A pedalboard with cables to a device that is Shared on this unit** keeps them,
on a port marked inactive. They work once the device is set to Separate.

**This replaces upstream's two modes.** Aggregated mode is what Shared is.
Separated mode, upstream's default, gave a pedalboard the hardware's own ports
and lost the cables whenever a device was missing: `load()` registered a device
only if its name was already in the bundle, so a new controller could not be
added by connecting and saving it, and a save while one was unplugged dropped
its cables for good. mod-host now refuses to leave aggregated mode
(`patches/mod-host/0013-*`). Per-device cables in bundles from before that
(`midi_capture_N`) are dropped on load, as those names mean nothing by now.

**Getting into the mode at boot.** The merger, the broadcaster and the router are
JACK internal clients, and upstream loads the first two only when mod-ui asks for
a mode change, so a fresh boot would find no merger and come up separated.
`patches/mod-host/0010-*` and `0013-*` load them before the probe.

**What the router links, and what it must not:**

| device | All MIDI In reads it | All MIDI Out writes it |
|---|---|---|
| pisound DIN, USB controllers | yes | yes |
| Midi Through | no | no |
| VirMIDI (`Virtual Raw MIDI 3-0`, or another number if card 3 was taken) | **yes** | **no** |
| Launchpad, while padd owns it | never registers as a JACK port at all | |
| a device listed in `/etc/looppad-midi-owned` (the APC) | yes | **no** |
| a Separate device | no | no |

VirMIDI is asymmetric on purpose. padd writes unclaimed pad presses into it and
the merger reads them out: that is how a button no plugin has addressed reaches
the graph. Writing to its other side would close a ring, since virmidi is a
loopback: `broadcaster -> virmidi -> merger -> ... -> broadcaster`, with nothing
in either client that dedupes or counts hops.

**The Launchpad needs no special case.** While `padd` owns it, the patched
`alsa_seqmidi` bridge never registers a JACK port for it (see "Who owns the
Launchpad"), so there is nothing to link. The MIDI Ports window shows it as a
control surface, without a choice. With `launchpad_enabled=0` it is an ordinary
device and can be either.

**A port has no name when it appears.** jack2's bridge calls
`jack_port_register()` and only then `jack_port_set_alias()`, and the
notification comes out of the first. The merger and broadcaster used to attach
themselves from that notification, so on a hotplug the checks above had no name
to look at, and a replugged APC could end up back on `All MIDI Out`. The router
leaves a port alone until it has a name.

### Addressing one device anyway: `midi_out_<tag>`

A plugin that drives one control surface should not depend on how the user set
that device or drew the cables. `All MIDI Out` is `mod-midi-broadcaster`, which
sends its input to every Shared device on the box, and for such a plugin that is
wrong twice over.

**A plugin MIDI output port whose symbol is `midi_out_<tag>` is connected
straight to the one hardware playback port whose JACK alias carries `<tag>`, and
to nothing else.** `midi_out_apc` finds `alsa_pcm:APC-mini-mk2/midi_capture_1`.
`patches/mod-host/0011-effects-let-a-plugin-address-one-midi-device-by-name.patch`
does the connecting, at instantiation and again whenever the device hotplugs.

Three details are load-bearing:

- **The alias, never the name.** A seq-bridge port is `system:midi_playback_N`
  with `N` assigned in registration order. Replug the APC and it comes back as a
  different `N` — observed going 12/13 → 14/15 across one unbind/bind. The alias
  is the only stable handle.
- **The first match only.** A USB MIDI device usually exposes several cables on
  one endpoint; the APC mini mk2 has `Control` and `Notes`. `pusalp1` opens the
  first subdevice whose name contains `APC` and writes only there, and this is
  that behaviour expressed as a JACK connection.
- **The hotplug scan has to retry.** jack2's bridge calls
  `jack_port_register()` and only *then* `jack_port_set_alias()`
  (`alsa_seqmidi.c:639`, `:644`), and the registration notification comes out of
  the register — so at the moment mod-host is told about the port, the alias it
  matches on does not exist yet. A single scan reliably finds nothing. Caught by
  USB-resetting the APC: its ports came straight back with correct aliases and
  the grid stayed dark. The retry is bounded at 500 ms and stops as soon as every
  targeted port has found its hardware, which is normally the first pass.
- **All MIDI Out has to be told to stay off.** `looppad-midi-router` cannot see
  plugin port symbols, so it reads `/etc/looppad-midi-owned` instead — same format as
  `/run/looppad-midi-ignore`, one case-insensitive substring per line, matched
  against the device name in the port's first alias. Only for output: a device
  driven by a plugin still has buttons the graph wants to hear about, so
  `All MIDI In` keeps reading it.

**What went wrong before this existed.** `lv2lp1` drives an APC mini mk2 from
`midi_out_apc`, cabled to `All MIDI Out` for want of anything better. Its LED
stream therefore went to nine hardware ports: four Morningstar MC6MK2 DIN outs
at 31.25 kbaud, three SINCO ports, and **both** APC cables. The two APC output
substreams showed `Tx` counters 121 bytes apart, so the device was parsing the
whole stream — and a repeated SysEx identity request — twice.

After some hours the APC stopped draining its USB bulk OUT endpoint altogether:

```
/proc/asound/card1/midi0
  Output 0   Tx bytes 809001   Buffer size 4096   Avail 0
  Output 1   Tx bytes 808880   Buffer size 4096   Avail 0
```

`Avail 0` is a completely full 4 KB rawmidi buffer, and `Tx` did not move across
repeated samples. **No USB error was logged at all** — no stall, no reset, no
disconnect — which is the device NAKing forever, i.e. its firmware hung. Only a
replug cleared it. Not autosuspend (`power/control: on`), not power (the hub is
self-powered, `get_throttled 0x0`), and not the bus (the Morningstar on the same
hub kept draining).

The DIN outs were the other half of it. jack2's `-X seq` bridge uses **one** ALSA
sequencer client for every destination (`alsa_seqmidi.c:277-310`), never calls
`snd_seq_set_client_pool_output`, and discards the return value of both
`snd_seq_event_output` (`:1039`) and `snd_seq_drain_output` (`:1059`). A ~72-note
grid refresh × 9 destinations needs 648 cells in one period against the default
500-cell pool, so it was exhausted on every burst — `peak cells in use 500`,
`alloc failures 5588` — and the drops land on every device, not just the slow
ones. A wedged destination also head-of-line-blocks the shared client.

After the change, with the APC idle: `card1` cable 0 climbing, cable 1 frozen,
and the Morningstar's `Tx` frozen with it.

### When a USB MIDI device wedges anyway

The trigger above is inference, not proof, so `S70midiwatch` runs
`/usr/bin/midi-usb-watchdog` as a safety net under it. Every 5 s it reads
`/proc/asound/card*/midi*`; an **Output** substream that is open, reports
`Avail 0`, and whose `Tx bytes` has not advanced for 30 s is wedged. Both halves
are needed — `Avail 0` alone is a normal instant inside a burst, a frozen `Tx`
alone is just an idle device — and Input substreams are ignored because their
`Avail` is 0 whenever there is nothing to read, which is nearly always.

It then does in software exactly what the user was doing by hand:

```sh
echo 1-1.1 > /sys/bus/usb/drivers/usb/unbind
echo 1-1.1 > /sys/bus/usb/drivers/usb/bind
```

The bus id comes from `/sys/class/sound/cardN/device`, walked up to the parent
carrying `idVendor`. Verified on the wedged device before the script was
written: `Avail` returned to 4096 and `Tx` started climbing, and the seq bridge
handled the port delete/create pair on its own.

**A line in `/data/midiwatch.log` means the inference above was wrong.** The log
is on `/data` because `/var/log` is tmpfs, and each reset is preceded by a
snapshot of the substream stats, the sequencer output pools, `jack_lsp -c` and
the dmesg tail — because by then the kernel ring buffer has usually been
destroyed by the overrun flood. That is also why `cmdline.txt` now carries
`log_buf_len=1M`: 1977 lines of `ALSA: seq_midi: MIDI output buffer overrun` had
pushed out every other message, including the history of how the wedge started.

### Everything writable lives on /data

The rootfs is mounted read-only and mod-ui writes constantly, so **every**
writable path is redirected by `S66modui` using upstream's own env vars — no
patching. Getting one wrong shows up as *read-only file system* in
`/var/log/mod-ui.log`, not as a clean failure.

```
/data/mod/
├── data/                MOD_DATA_DIR           keys, prefs, banks, favorites
├── lv2/                 MOD_USER_PLUGINS_DIR   plugins built outside Buildroot
├── pedalboards/         MOD_USER_PEDALBOARDS_DIR
├── user-files/          MOD_USER_FILES_DIR     loops, IRs, samples
└── pedalboard-tmp-data/ MOD_PEDALBOARD_TMP_DIR
```

`MOD_DEV_HMI=1` is **mandatory**: without it mod-ui waits for MOD HMI hardware on
a serial port and never finishes starting. The web port is moved to 8888 from
upstream's privileged default of 80.

### Plugins with MOD UIs

A plugin only gets a real MOD pedal interface if its bundle carries `modgui`.
Upstream plugin collections do not have it, so **every plugin collection is
built from MOD's fork instead**, outside Buildroot. The scripts stage into their
own build directories, and `post-build.sh` copies the result into the image's
`/usr/lib/lv2`:

```sh
./tools/modplugins/build-plugins.sh                        # MOD's C/C++ forks
./plugins/build-plugins.sh                                 # davemollen's Rust plugins
cd Buildroot/build/buildroot && env -u LD_LIBRARY_PATH make O=../output
```

**Run both before building an image you intend to ship.** Skip them and the
image contains `eg-amp` and nothing else; `post-build.sh` warns, and
`make-release.sh` refuses to package it.

Both scripts still take a device argument (`root@<device>` /
`--deploy root@<device>`) to push straight to `/data/mod/lv2` while iterating —
useful, but on an image that already ships the same bundles it puts every one of
them in the browser twice.

| Source | Plugins | With a MOD UI |
|---|---|---|
| mod-distortion + mod-utilities | 13 | 13 |
| mda-lv2 (MOD fork) | 36 | 36 |
| swh-lv2 (MOD fork) | 106 | 11 |
| DPF-Plugins (DISTRHO) | 13 | 5 |
| davemollen (`plugins/`) | 20 | 20 |
| eg-amp (Buildroot's lv2 package) | 1 | 0 |
| **total in the image** | **189** | **85** |

The other 104 get a basic UI from `tools/modplugins/basic-modgui/`, so no plugin
in the image shows mod-ui's NO INTERFACE AVAILABLE pedal. `apply.py` there draws
each plugin's controls as knobs, switches and menus from what `spec.json` says;
edit that file to change a title, a colour or the layout, then run `render.py`
to retake the browser pictures. `post-build.sh` runs `apply.py` over the image,
and it leaves alone any bundle that has a UI of its own.

DPF-Plugins is the exception to the modgui rule above. Only Kars, MVerb, Nekobi
and PingPongPan have pedal art upstream; eight of the other nine use a basic UI.
They are shipped anyway because they cost 2.9 MiB and nothing else —
one vendored source tree with no dependencies, and MOD's TTL and presets for all
thirteen are already in the `mod-lv2-data` tarball `build-plugins.sh` downloads
for mda.

MaPitchshift is the fifth, with a full pedal UI written here in MOD's style:
`tools/modplugins/modgui/MaPitchshift.lv2/` holds the `modgui.ttl`, icon template
and stylesheet, and `build-dpf.sh` overlays them onto the staged bundle. Only
text is tracked — the pedal body and knob film strip are copied at build time out
of the `MVerb.lv2` bundle in the same tarball (`art.list` says which), and
`make-modgui-art.py` composites the browser screenshot and thumbnail from them,
so no MOD artwork lands in git. Point a directory named after any other bundle at
`tools/modplugins/modgui/` and it gets the same treatment.

The last row is the odd one out: it is Rust, not C/C++, so it lives in its own
top-level `plugins/` tree that pins each repo to a commit and bootstraps its own
toolchain rather than sharing `tools/modplugins/`. See
[`../plugins/README.md`](../plugins/README.md).

**They ship in the rootfs, not on `/data`.** 175 bundles cost 66 MiB, which fits
the 512 MiB slot with ~200 MiB to spare, and buys three things `/data` could not:
the plugin set moves atomically with an A/B upgrade, it cannot be half-deleted by
a full data partition, and `restore-data.sh` from an old backup cannot silently
roll it back. `/data/mod/lv2` stays writable and stays in `LV2_PATH` for
additions.

This changed after the first public image shipped with exactly one plugin —
everything else in `/usr/lib/lv2` is an LV2 *specification* bundle, which is not
an effect, and the collections were only ever pushed to devices over SSH.

**`BR2_PACKAGE_MDA_LV2` and `BR2_PACKAGE_SWH_LV2` must stay off.** The
Buildroot packages carry the *same URIs* as the MOD forks, so enabling either
one puts every affected plugin in the browser twice — once with a real pedal UI
and once generic. The image ships 201 LV2 bundles: 25 spec bundles, `eg-amp`,
and the 175 cross-built effects. DPF-Plugins needs no such switch — Buildroot has
no package for it, and its `http://distrho.sf.net/plugins/*` URIs collide with
nothing already in the image.

The same duplication bites when upgrading a device that predates this layout and
still has the collections on `/data`. Clear `/data/mod/lv2` after upgrading, or
every plugin appears twice.

### `lv2lp1`: shipped in the image, installed on `/data`

`lv2lp1` goes the other way: it belongs in `/data/mod/lv2`, where it can be
updated between images. `post-build.sh` copies it from `prebuilt/lv2lp1.lv2` to
`/usr/share/looppad/data-lv2/`, which is **not** in `LV2_PATH`, so it is not
listed twice. It skips a bundle with an `.so` that is not aarch64. Other pedals
are not bundled: users install them from the Pedal Collection.

`S64datalv2` copies it into `/data/mod/lv2` on the first boot of each new
image, before `S65modhost` starts. So every upgrade path delivers it — USB
stick, `upgrade-over-ssh.sh`, `upgrade-sdcard.sh`, a fresh flash — with nothing
in the upgraders themselves. The details:

- `data-lv2/.stamp` is a hash of the set, then the bundle names. A copy in
  `/data/mod/lv2/.looppad-data-lv2` says what was installed last; the same hash
  means nothing is done, so a bundle you deploy by hand survives reboots until
  the next image.
- A shipped bundle replaces its namesake whole. Nothing else in
  `/data/mod/lv2` is touched: mod-ui keeps user presets there as bundles, and
  pedals that an earlier image shipped stay, because pedalboards use them.
- Bundles are copied to `/data/mod/.data-lv2-work` and renamed into place, so a
  power cut never leaves lilv a half-copied bundle; the stamp is written only
  after a complete install, so a failed one is retried on the next boot.
- `restore-data.sh` from an old backup brings back the old stamp, so the next
  boot reinstalls the image's set.

**It is loaded at startup in jack mode, on the pedalboard or not.** `S65modhost`
names it in `MOD_HOST_PRELOAD`, and mod-host loads and releases it once before
the first command. Its network services (UDP 4070 and 5667, TCP 5669) start then
and run until mod-host exits, so LooperlativeConfigure can reach the unit with
any pedalboard. Three things to know:

- No instance stays behind. `lv2lp1` allows only one, and a pedalboard must be
  able to add it.
- With `lv2lp1` on no pedalboard, configuration and files work, and looper
  commands are ignored: no audio reaches the looper. This needs `lv2lp1` 3.92;
  3.91 is found on the network, but answers no configuration request.
- It costs about 10 MB and less than 0.1 s at startup (measured on a Pi 4). The
  256 MB of loop memory is taken when a pedalboard first uses `lv2lp1`, and
  stays taken until mod-host exits, as before.

Three non-obvious points, all documented at length in `tools/modplugins/`:

- The mda URI is a **compile-time define**. Grafting MOD's metadata onto
  drobilla's binaries fails twice over (wrong URI, then NaN output). Build
  MOD's fork so metadata and code agree by construction.
- swh's `xslt/turtle.xsl` emits a `modgui` declaration for **every** plugin
  with mechanically derived filenames, but only 9 bundles actually ship assets.
  `build-swh.sh` strips the 84 phantom declarations. Do not trust a count of
  "bundles declaring modgui" as a count of working UIs.
- DPF **generates no TTL when cross-compiling** — its generator has to execute
  the target binary, and we give it no `EXE_WRAPPER`, so the build emits a
  bundle holding nothing but the `.so`. Every scrap of DPF metadata therefore
  comes from `mod-lv2-data`, which is why `build-dpf.sh` pins DPF-Plugins to the
  exact commit `mod-plugin-builder` pins rather than tracking master. Bump the
  two together or not at all.

### mod-host and lv2chain cannot both run

`mod-host` is the production host; `tools/lv2chain` is the bench instrument.
Whichever connects to JACK first owns the chain. Stop one before using the
other.

### Two traps worth knowing

**`start-stop-daemon -b` discards the daemon's output.** Redirecting the
`start-stop-daemon` invocation gives a 0-byte log and a service that fails
silently. All three init scripts run the daemon under `sh -c 'exec … >> log
2>&1'` so the redirect happens inside the child. Check
`/var/log/{jackd,mod-host,mod-ui}.log` — if any is 0 bytes, that regressed.

**`mod-host` daemonizes itself** unless given `-n/--nofork`, so
`start-stop-daemon -b` would otherwise record a pidfile for a parent that exits
immediately. And waiting for `/run/jackd.pid` is *not* waiting for jackd —
`start-stop-daemon` creates it the instant it forks, so `S65modhost` uses
`jack_wait`, which connects as a real client.

**`mod-host` blocking in `inet_csk_accept` is normal, not hung.** It accepts a
client on the *feedback* port (5556) before it will service any command on 5555,
so "connect to 5555 and send a command" appears to hang forever. Connect 5556
first. This was twice misread as a dead host. Talk to it with `python3` sockets —
the device has no `nc` and no `timeout`:

```python
fb = socket.create_connection(("127.0.0.1", 5556), 5)   # must come first
c  = socket.create_connection(("127.0.0.1", 5555), 5)
c.sendall(b"add http://moddevices.com/plugins/mda/Ambience 0\0")
```

**`S66modui` refuses to start unless `/run/mod-host.pid` exists and is live.**
If you start `mod-host` by hand, publish that pidfile or mod-ui will never bind
8888 — it prints the reason on stdout, which is easy to redirect into nothing.

**Core dumps are armed for `mod-host`** (`ulimit -c unlimited` plus
`core_pattern` = `/data/cores/core.%e.%p`, both set by `S65modhost`). Check both
after any upgrade — if a new rootfs ever loses them, the next crash produces
nothing at all and the loss is silent.

**`mod-host` is now built with DWARF and installed stripped.** `-g` and
`STRIP_LDFLAG=""` in `package/mod-host/mod-host.mk`, the latter needing
`0002-Makefile-make-the-link-time-strip-overridable.patch` because upstream's
Makefile does `LDFLAGS += -s` in the non-debug branch — which stripped the
*build-tree* binary too, so there was previously nothing anywhere to resolve
against. Buildroot still strips the copy in `target/`, so the image does not
grow, and stripping does not move code: the device binary and
`output/build/mod-host-*/mod-host` have identical `PT_LOAD` vaddrs, so an
address from a core on the device resolves directly against the build-tree copy.

**Do not "fix" this with `DEBUG=1`.** That switches the build to `-O0 -g -DDEBUG`,
which changes code generation wholesale and adds logging to the realtime path —
a good way to make a timing-sensitive race disappear rather than catch it, and
the addresses would no longer match the `-O3` binary that shipped. `-g` alone
does not change codegen at `-O3`.

Reading a core, given there is still **no debugger in this build** (no `gdb` on
the device, no cross gdb in the toolchain — `BR2_PACKAGE_HOST_GDB` is not set,
and `gdb-multiarch` is not installed on the build machine either):

```sh
BR=Buildroot/build/output/host/bin/aarch64-buildroot-linux-gnu
scp -O root@<device>:/data/cores/core.mod-host.NNN debug/

python3 debug/corepick.py debug/core.mod-host.NNN     # signal, pc, lr, module+offset
$BR-addr2line -e debug/mod-host-<sha>-unstripped -f -C -i <offset>   # -i: usually inlined
```

`debug/corepick.py` pulls the signal, registers and mapping table straight out
of the core's notes, which is enough to locate the fault without a debugger. For
a real `bt full`, `sudo apt install gdb-multiarch` and point it at the
**unstripped** binary, not the one in `target/`:

```sh
gdb-multiarch debug/mod-host-<sha>-unstripped debug/core.mod-host.NNN
```

`BR2_PACKAGE_HOST_GDB=y` would give `aarch64-buildroot-linux-gnu-gdb` in
`output/host/bin/` instead.

**Keep the unstripped binary.** `Buildroot/build/` is gitignored and `setup.sh`
recreates it from scratch, which throws the symbols away and makes every core
you are still holding unreadable. `debug/` (also gitignored) is where this
checkout keeps them; see `debug/README.md`.

### The 2026-08-08 `mod-host` crash — found and fixed

**Fixed** by `0003-effects-close-the-JACK-client-before-freeing.patch`, which
moves `jack_client_close()` to the top of the per-effect cleanup in
`effects_remove()`, before anything the process callback touches is freed.

`jack_deactivate()` — the guard the code relied on, at `effects.c:5636` — is not
a thread join. It removes the client from the graph, but the client's process
thread stays alive and a callback already in flight runs to completion. The
client thread only dies at `jack_client_close()`, which was at `effects.c:5897`,
*after* the port buffers (5870), the port structs (5872), `FreeFeatures()`
(5832, which calls `worker_finish()`) and the lilv instance (5894). Everything
in that window was reachable by a live RT callback. Nothing between the old and
new call sites uses the client, so the fix is a pure reordering.

**Reproducing it needs the effect bypassed.** The faulting line is inside
`if (effect->bypass > 0.5f && effect->enabled_index < 0)`, and an earlier
attempt that did add → connect → remove without setting bypass never
reproduced — which is why this sat as "not reproduced since" for so long. mda
plugins have no `lv2:enabled` designation, so `enabled_index` is -1 and the
bypass branch is the live one. `debug/stress-remove.py` drives mod-host directly
(stop mod-ui first — mod-host takes exactly one control connection):

```sh
ssh root@<device> '/etc/init.d/S66modui stop'
scp -O debug/stress-remove.py root@<device>:/tmp/
ssh root@<device> 'python3 /tmp/stress-remove.py 300 90'   # 90 = a free instance slot
```

Result: the pre-fix binary dies on the **first** iteration; the fixed binary
survives 1000. Both were run against the same jackd on the same hardware, the
pre-fix one from `/tmp` so no slot had to be rewritten.

### What the cores showed

Deleting a pedal from the web UI killed `mod-host` with `SIGSEGV`, `si_code=1`
(SEGV_MAPERR). `mod-ui` and `jackd` survived, so the UI stayed up but did
nothing — that combination is the signature. `lr` resolved to `ProcessPlugin` at
`src/effects.c:2014`:

```c
memset(effect->input_audio_ports[i]->buffer, 0, (sizeof(float) * nframes));
```

`->buffer` had been freed. All four audio buffers of that effect are
`mod_calloc(g_sample_rate, sizeof(float))` = 192 KB each, over glibc's mmap
threshold, so `free()` munmaps them immediately — they accounted exactly for the
752 KiB unmapped hole the fault address fell in. The `port_t` for the first port
was itself already recycled (its `index`/`type` read as allocator poison) while
the one beside it was still coherent.

The second core, taken with the debug build in place, showed both sides at once:

```
tid 264  main -> socket_run -> protocol_parse -> effects_remove_cb
              -> effects_remove          effects.c:5871   (line after the free)
tid 295  ProcessPlugin                   effects.c:2014   -> memset -> SIGSEGV
```

and the freeing thread still held the freed pointer in a register — the exact
address the RT thread faulted on. Both threads were on `g_effects[12]`, whose
control ports (`delay`, `feedback`, `fb_tone`, `lfo_depth`, `lfo_rate`,
`fx_mix`) identify it as mda DubDelay. That is the whole race in one core, and
it is what the debug build was put in place to catch.

Not a plugin bug: the port symbols were `left_in`/`right_in`/`left_out`/
`right_out`, the mda naming, and no plugin code was on the stack. The full
analysis and the evidence are in `debug/README.md`.

## JACK

`S60jackd` starts
`jackd -R -P70 -S -d alsa -d plughw:CARD=<id> -r 48000 -p 64 -n 3 -X seq`,
where the id is whichever card registered (`LooperlativeLP1` or `pisound`).
Tune `PERIOD`/`NPERIODS` in the script toward the xrun floor for your chain.
No `-s` (soft mode): it hid xruns and left playback slipped behind the DMA,
heard as distortion; and the audio DMA interrupt threads are raised to
SCHED_FIFO 80, above the rest of core 0. Both are explained in `S60jackd`.

`-X seq` loads the ALSA sequencer bridge, and it must come **after** the backend
arguments — before `-d` it means "load an internal client" instead and MIDI
silently does not appear. See [MIDI](#midi).

`-S` is synchronous mode, and it is not optional. jack2 defaults to asynchronous,
which hands the driver the *previous* cycle's output and so adds one whole extra
period (1.33 ms here) of output latency. jack1 had no such mode and was always
synchronous, so without `-S` this image would quietly have worse latency than the
jack1 one it replaces.

```sh
/etc/init.d/S60jackd status
ps ax | grep jackd
```

### Verified on hardware, and what the cores actually do

Measured on `modpad` (Pi 4, CS4270, 48 kHz / 64 frames / 3 periods) after
upgrading a running jack1 device to slot B:

- `jackdmp 1.9.22` up, `mod-host` up, a 12-plugin pedalboard loaded, **0 xruns**.
- `system:capture_1/2` and `system:playback_1/2` are named exactly as under
  jack1, so a pedalboard's audio wiring carries across untouched.

The plugins run on all four cores. This is per-thread data out of
`/proc/<mod-host>/task/*/{comm,stat}`, readable only because of
`patches/mod-host/0007-effects-name-the-per-plugin-JACK-threads.patch` —
utime+stime in ticks, and the CPU the thread last ran on:

| thread | ticks | cpu |   | thread | ticks | cpu |
|---|---|---|---|---|---|---|
| `eff_2`  | 2584 | 0 | | `eff_4`  | 152 | 2 |
| `eff_1`  |  300 | 2 | | `eff_12` | 109 | 3 |
| `eff_10` |  234 | 2 | | `eff_20` | 109 | 1 |
| `eff_3`  |  198 | 0 | | `eff_17` |  98 | 2 |
| `eff_21` |  146 | 0 | | `eff_14` |  91 | 3 |

Under jack1 every one of these ran in sequence on whichever single core the
chain happened to land on.

**The same table is in the web UI**, without the `eff_<n>` decoder ring: click
the CPU or RAM bar at the bottom of `http://<device>:8888/` for a top-like list
of the pedals with their CPU cost and last-run core, refreshed once a second.
`eff_<n>` alone cannot say *which* pedal it is — the instance number is handed
out by mod-ui's `InstanceIdMapper`, so only mod-ui can join it to a plugin name.
See `package/mod-ui/0008-procstats-per-pedal-cpu-window.patch`; note it folds
each pedal's two threads (the RT process thread and libjack's idle notification
thread, both named `eff_<n>`) into one row, which the raw table above does not.
There is no per-pedal memory figure and there cannot be one — every plugin lives
inside the single `mod-host` process, so there is one RSS.

**The looper is not the expensive plugin, which is the opposite of what was
assumed going in.** `effect_1` is `lv2lp1` — 13 ports, and it costs 300 ticks.
`effect_2`, the stereo effect feeding it, costs 2584. The load is in the plugin
chain, which is exactly the part jack2 can spread; the one plugin that provably
cannot be split (see the note in the top-level README) turns out not to be the
one that needs it.

### The device is `plughw`, and that is a fix — do not "correct" it

On `hw:0`, JACK's capture stream carries far more noise than the hardware
produces. Measured on the same ADC, same `S24_LE` format, same rate and period:

| reader | peak | rms | highest bit ever set |
|---|---|---|---|
| `arecord` (RW access) | −70.8 dBFS | −85.1 dBFS | 12 |
| `jackd` on `hw:0` (MMAP) | −42.0 dBFS | ≈−46 dBFS | 17 |

The jackd peak sits at **exactly 2⁻⁷ on every period** — a hard ceiling at bit
17 with the bits below it random. That is not a signal, it is five bits of
garbage under the audio: the signature of an MMAP capture buffer read without
cache invalidation on this non-coherent DMA path. `plughw` drops it to the
hardware's own −70 dBFS.

It is inaudible on a straight input→output pass, which is why the analog path
always "sounded correct", and it was diagnosed for a long time as an LV2 plugin
bug (MDA Ambience) before being traced here. Every plugin that appeared to
misbehave sat downstream of it.

`plughw` is an **empirical fix, not a root cause** — the defect is in the MMAP
capture path, not in this configuration. Latency and CPU cost of the plug layer
have not been measured. Regression check:

```sh
/tmp/lv2chain -v http://lv2plug.in/plugins/eg-amp
# 'in peak' must read ~0.0001. If it reads 0.0078, the bug is back.
```

Buildroot's `jack2` package installs the `jackd` daemon (only with
`BR2_PACKAGE_JACK2_LEGACY=y` — without it you get `jackdbus` and nothing to
start), but
`jack-example-tools` is enabled, so `jack_lsp`, `jack_connect`, `jack_disconnect`
and `jack_wait` **are** available on the device. `jack_wait` is what `S65modhost`
uses to tell when jackd is genuinely accepting clients.

### Testing the audio path end to end — `tools/jackthru`

Because there is no `jack_connect`, `tools/jackthru/` holds a minimal JACK
client that ties capture straight to playback, which is the quickest way to
check the analog input and output together:

```sh
./tools/jackthru/build.sh root@<device>        # cross-compile, copy to /tmp
ssh root@<device> 'setsid /tmp/jackthru </dev/null >/tmp/thru.out 2>&1 &'
ssh root@<device> 'killall jackthru'           # stop
```

`-n N` sets the channel count, `-m` registers ports without auto-connecting. It
finds the physical ports by querying `JackPortIsPhysical` rather than hardcoding
names. It is a bench tool built into `/tmp`, deliberately not part of the image,
so a reboot clears it.

Handy side effect: while it runs, a playback stream is always open, so the codec
stays unmuted instead of auto-muting between tests (see the CS4270 note above —
`0x06 MUTE` reads `0x03` whenever no stream is running, which makes idle mixer
readings misleading).

`jackthru` is deliberately the same shape as the planned effects-chain host —
one client, ports registered up front, all work in a single process callback.
Replacing its `memcpy` with a lilv plugin chain is the next step.

**`/dev/shm` is required.** JACK puts its server sockets there, and without it
`jackd` exits immediately with `cannot stat() /dev/shm` / `cannot create server
sockets` — while `S60jackd` still reports "jackd started", because
`start-stop-daemon` has already forked and the log redirect catches nothing.
`devtmpfs` does not create the directory, so `S00mount` mkdirs it and `fstab`
mounts a tmpfs on it.

The LV2 effects-chain host client (a future app) connects to this server and
runs the whole chain in one callback; persist its config under `/data`.

---

## Adding an application

Package it as a Buildroot external package under `package/` here and add an
`S…` init script. There are two worked examples to model on:
`package/looppad-soundcard/` for a kernel module, and **`package/looppad-pad/`
for a userspace daemon** — a `generic-package` with `SITE_METHOD = local`, a
plain `Makefile`, and `S59padd` to start it.

For an audio application specifically: link `libjack` + `liblilv`, start after
`S60jackd`, and note that `mod-host` already owns the chain unless stopped.

## Networking, SSH, serial console

**Ethernet** is a DHCP client on every boot, owned by `S11ethernet`. It is
deliberately standalone — independent of WiFi mode, of `/data`, and of any
application. This differs from LoopPad_OS, where `pusalp1` re-established eth0
itself at startup (`network_control.c`, `buildroot_cleanup_eth_connection()`);
there is no such application here, so the init script has to be self-sufficient.

```sh
/etc/init.d/S11ethernet {start|stop|restart|status}
```

Software that wants to take the interface over should drive that script rather
than invoking `dhcpcd` directly, so there stays exactly one owner of eth0.
Override the interface name with `/data/config/eth_iface` if needed.

> **dhcpcd seccomp patch (required on aarch64).** Stock dhcpcd 10.1.0 omits
> `rt_sigprocmask` (syscall 135 on aarch64) from its privsep seccomp allowlist,
> so the sandboxed helper is killed with `SIGSYS` the moment it runs and the DHCP
> client dies. Because `dhcpcd -b` forks *before* entering the sandbox, the
> parent still exits 0 and init scripts see success. And because this kernel sets
> `CONFIG_AUDIT=n`, the kill leaves **no dmesg line and no log entry at all**.
> Fixed by `board/looppad_jack/patches/dhcpcd/0001-privsep-allow-rt_sigprocmask-in-seccomp-filter.patch`,
> applied via `BR2_GLOBAL_PATCH_DIR`. Symptom if it ever regresses:
> `dhcpcd -d -T eth0` exits **159** (128 + SIGSYS).

**WiFi** is separate: `S10network` reads `/data/config/network_mode` and
dispatches to `switch-network-mode {client|ap}`. Switching modes affects `wlan0`
only and never disturbs the Ethernet lease.

Buildroot's stock `S40network` and `S41dhcpcd` are removed in `post-build.sh` —
`S41dhcpcd` would otherwise run a second, manager-mode `dhcpcd` across all
interfaces and race the per-interface client on eth0.

Also: Dropbear SSH, with host keys generated on first boot into
`/data/dropbear`. Add your SSH public key before building (copied to
`/root/.ssh/authorized_keys` at boot by `S00mount`):
```sh
nano board/looppad_jack/rootfs-overlay/etc/ssh/authorized_keys.root
```

## Partition layout (A/B)

Two rootfs slots, so the OS can be replaced without destroying `/data`.
MBR allows exactly four primary partitions, which is what this uses:

| # | Label   | Size | Type  | Mount | Access | Touched by an upgrade?         |
|---|---------|------|-------|-------|--------|--------------------------------|
| 1 | boot    | 512M | FAT32 | /boot | ro     | yes (small files only)         |
| 2 | rootfsA | 512M | ext4  | /     | ro     | only when it is the target slot |
| 3 | rootfsB | 512M | ext4  | —     | ro     | only when it is the target slot |
| 4 | data    | rest | ext4  | /data | rw     | **never**                      |

Both slots are populated identically at flash time, so a freshly flashed card
already has a valid fallback. Which slot boots is decided by `root=` in
`cmdline.txt` on the boot partition; `slot.txt` records which one is active.

The boot partition also carries a per-slot copy of the kernel:

```
/boot
├── start4.elf, fixup4.dat          firmware, slot-independent
├── config.txt                      slot-independent
├── cmdline.txt, kernel8.img, bcm2711-rpi-4-b.dtb, overlays/   the ACTIVE slot's copies
├── slot.txt                        "A" or "B"
└── slots/{A,B}/{kernel8.img, bcm2711-rpi-4-b.dtb, overlays/, cmdline.txt}
```

The kernel is slotted alongside the rootfs because `snd-soc-looppad.ko` is
installed into the rootfs at `/lib/modules/<kver>/` and is modprobed by
`S45sound`. Kernel and rootfs must move as a unit — rolling the rootfs back
under a newer kernel would leave `modprobe` unable to find a matching module and
kill audio. Switching slots swaps kernel, DTB, overlays and cmdline together.

`/etc/fstab` deliberately has **no `/` entry**: the active rootfs is p2 or p3
depending on the slot, so any fixed device path would be wrong half the time,
and busybox `mount` is built without `CONFIG_FEATURE_MOUNT_LABEL` so `LABEL=` is
not available either. The kernel already mounts root read-only via `root=`.

## Upgrading without wiping /data

### Over the network, on a running device (no card reader)

Because only one slot is mounted at a time, the *other* slot can be rewritten
while the system is live:

```sh
./upgrade-over-ssh.sh root@<device>
```

It streams the new `rootfs.ext2` straight into `dd` on the inactive slot (so no
staging space is needed), reads the partition back and compares md5, installs
that slot's kernel/DTB/overlays into `/boot/slots/<slot>/`, flips `slot.txt`,
and offers to reboot. The running slot and `/data` are never written.

Safety interlocks: it refuses unless `/boot/slot.txt` agrees with the `root=`
the kernel actually booted, refuses if the target partition is mounted, and
refuses if the target is the running rootfs.

**No automatic rollback.** If the new slot fails to boot you cannot ssh in to
flip back, so recovery needs a card reader (`./rollback-sdcard.sh`). The previous
slot is left completely intact, so that recovery is fast — but it is not
hands-off. Genuine hands-off rollback would need the Pi's `tryboot` mechanism.

### With the card in a reader

```sh
./upgrade-sdcard.sh /dev/sdX      # defaults to /dev/sdf
```

It writes the new rootfs to whichever slot is **not** active, installs that
slot's kernel/DTB/overlays, and flips `slot.txt`. The data partition is never
opened. The previously running slot is left intact as a rollback target.

If the new build misbehaves:

```sh
./rollback-sdcard.sh /dev/sdX
```

That writes no rootfs at all — the old slot is still on the card, so it only
restores that slot's boot files and flips `slot.txt` back.

### One-time migration from the old 3-partition layout

`upgrade-sdcard.sh` refuses a card that predates the A/B layout. Convert it with
a single full flash, which **wipes `/data`** — back it up first (it is normally
only a few KB):

```sh
# Back up /data — either off the running device...
ssh root@<device> 'cd /data && tar cf - .' | gzip > ~/looppad-data-backup.tar.gz
# ...or off the card (old layout: data is p3, so pass the partition explicitly)
sudo mount /dev/sdX3 "$(mktemp -d)"      # then tar it, then umount

./flash-sdcard.sh /dev/sdX
./restore-data.sh /dev/sdX
```

Once the card is on the A/B layout, `./backup-data.sh /dev/sdX` and
`./restore-data.sh /dev/sdX` handle `/data` directly. All of these scripts mount
onto a `mktemp -d` directory — never `/mnt`, which is usually in use.

Keeping `/data/dropbear` means the SSH host key does not change, and restoring
`/data/.initialized` stops `S05firstboot` from re-seeding defaults. After this,
`upgrade-sdcard.sh` never touches `/data` again.

### Console access

The only console is HDMI + USB keyboard (`console=tty1`, `getty` on `tty1`).
There is **no serial console**: `config.txt` has no `enable_uart=1` and
`inittab` has no `ttyAMA0` getty. If you want one for debugging boot-time
network problems, add `enable_uart=1` to `board/looppad_jack/config.txt`,
`console=ttyAMA0,115200` to `cmdline.txt`, and a
`ttyAMA0::respawn:/sbin/getty -L ttyAMA0 115200 vt100` line to `inittab`.

`/tmp`, `/run`, `/var/log` are tmpfs. Persist mixer state, app config, and
recordings under `/data`.

## Rebuilding after changes

```sh
cd LoopPad_Unified/Buildroot/build/buildroot
# defconfig changed (added/removed packages):
make O=../output BR2_EXTERNAL=../.. looppad_jack_defconfig && make O=../output
# kernel fragment changed:
make O=../output linux-rebuild && make O=../output
# just the machine driver source:
make O=../output looppad-soundcard-rebuild && make O=../output
```

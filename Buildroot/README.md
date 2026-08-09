# LoopPad_Jack — ALSA sound card + JACK/LV2 base platform (Raspberry Pi 4)

Minimal Buildroot Linux image for the Looperlative LP1 hardware, built as a
clean base for a **serial LV2 effects chain**. It brings up the on-board
**CS4270** codec as a real **ALSA sound card** (a proper kernel driver, not the
old `/dev/mem` user-space path), runs **JACK1** on it, and ships the **LV2 +
lilv** stack so a future host client can chain plugins.

- Target: **Raspberry Pi 4 (BCM2711), 64-bit (aarch64)**
- Kernel: **rpi-6.12.y**, **PREEMPT_RT** (in-tree; no external patch)
- Buildroot: **2025.02 LTS**
- Audio: **CS4270** (I2C `0x48`, I2S clock master off a 12.288 MHz crystal) ↔
  **bcm2835-i2s** (clock consumer), 48 kHz / S24, via a small custom ASoC
  machine driver + a device-tree overlay.

This tree is independent of `~/Sources/LoopPad_OS/` (which is left untouched).
Future apps (the LV2 effects-chain host) live in sibling directories under
`~/Sources/LoopPad_Jack/`.

## Directory layout

```
LoopPad_Jack/Buildroot/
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
cd ~/Sources/LoopPad_Jack/Buildroot
./setup.sh
```
Clones `raspberrypi/linux` (`rpi-6.12.y`) into `build/linux` and downloads
Buildroot into `build/buildroot`. PREEMPT_RT is enabled via the kernel fragment
— there is no patch step.

## Step 2 — Configure

```sh
cd ~/Sources/LoopPad_Jack/Buildroot/build/buildroot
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

`pad_led.c` is a **verbatim copy** of the driver from the `pusalp1`/`jacklp1`
tree. Keep it that way — it is the field-proven part, and diverging it stops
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
*silently* skips any addressing whose actuator uri is not in the descriptor — no
log, no warning, nothing in the UI — and the next pedalboard save writes only
what is in memory, making the loss permanent. So the pad is always hw_id 0–15 and
the Launchpad always 16–79, whether or not either is enabled. Turning the
Launchpad off and back on leaves its assignments intact precisely because of
this. Renumber them and you will quietly eat the player's pedalboards.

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
dependency, no `snd-seq` (still `=m` and never modprobed), and `jackd` still
starts with no MIDI backend. Discovery is a scan of `/proc/asound/cards` for a
card mentioning "Launchpad".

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
| mda-lv2 (MOD fork) | 36 | 18 |
| swh-lv2 (MOD fork) | 106 | 9 |
| davemollen (`plugins/`) | 20 | 20 |
| **total listed by mod-ui** | **176** | **60** |

The last row is the odd one out: it is Rust, not C/C++, so it lives in its own
top-level `plugins/` tree that pins each repo to a commit and bootstraps its own
toolchain rather than sharing `tools/modplugins/`. See
[`../plugins/README.md`](../plugins/README.md).

**They ship in the rootfs, not on `/data`.** 162 bundles cost 63 MiB, which fits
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
and once generic. The image ships 188 LV2 bundles: 25 spec bundles, `eg-amp`,
and the 162 cross-built effects.

The same duplication bites when upgrading a device that predates this layout and
still has the collections on `/data`. Clear `/data/mod/lv2` after upgrading, or
every plugin appears twice.

Two non-obvious points, both documented at length in `tools/modplugins/`:

- The mda URI is a **compile-time define**. Grafting MOD's metadata onto
  drobilla's binaries fails twice over (wrong URI, then NaN output). Build
  MOD's fork so metadata and code agree by construction.
- swh's `xslt/turtle.xsl` emits a `modgui` declaration for **every** plugin
  with mechanically derived filenames, but only 9 bundles actually ship assets.
  `build-swh.sh` strips the 84 phantom declarations. Do not trust a count of
  "bundles declaring modgui" as a count of working UIs.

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

`S60jackd` starts `jackd -R -P70 -d alsa -d plughw:CARD=<id> -r 48000 -p 64 -n 3 -s`,
where the id is whichever card registered (`LooperlativeLP1` or `pisound`).
Tune `PERIOD`/`NPERIODS` in the script toward the xrun floor for your chain.

```sh
/etc/init.d/S60jackd status
ps ax | grep jackd
```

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

Buildroot's `jack1` package installs only the `jackd` daemon, but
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
cd ~/Sources/LoopPad_Jack/Buildroot/build/buildroot
# defconfig changed (added/removed packages):
make O=../output BR2_EXTERNAL=../.. looppad_jack_defconfig && make O=../output
# kernel fragment changed:
make O=../output linux-rebuild && make O=../output
# just the machine driver source:
make O=../output looppad-soundcard-rebuild && make O=../output
```

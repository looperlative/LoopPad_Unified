# Upgrading LoopPad_OS devices to the unified OS, with a USB stick

Devices in the field run LoopPad_OS. That is the 32-bit Buildroot 2024.02 image, with pusalp1 at `/data/bin/pusalp1` and the owner's loops, configuration and `.lp1.dat` licence in `/data/LP1`. This directory turns them into unified-OS devices in pusa mode, on the same card.

**The bar: an owner with a USB stick and the power switch, and nothing else, always ends up with a working LP1.** No PC, no network, no ssh, at any point, including after a failure or a power cut. Every design choice below follows from that.

The card has to stay the same: `.lp1.dat` is bound to the SD card's CID. pusalp1 now finds the CID on the 6.12 kernel too. (Units whose pad hardware is present are licensed by that instead.)

## Pieces

| file | runs on | what |
|---|---|---|
| `lpupgrade.c` | old OS, static armhf | Stage 1. It drives the pad LEDs, verifies the payload, copies it to `/tmp` and runs `upgrade.sh` from there. It also provides the MBR, raw-write and tryboot helpers. **It carries LoopPad_OS's app inside it** (`extract-app`). |
| `upgrade.sh` | old OS, from `/tmp` | The migration steps (see the header of the file). |
| `sign-manifest.py` | build host | Signs `manifest.txt` with Looperlative's private key. |
| `build.sh` | build host | Builds `lpupgrade`; `--with-app` appends the app. The finished program, with the app, is `prebuilt/lpupgrade`. |
| `README-USB.txt`, `README-ROLLBACK.txt` | the sticks | What the owner reads. |
| `../../Buildroot/.../usr/bin/looppad-commit` | new OS | Decides the first boot: commits it, or reboots back to LoopPad_OS. |
| `../../Buildroot/.../usr/bin/looppad-rollback` | new OS | Back to LoopPad_OS from a rollback stick. Uses `/usr/libexec/lpupgrade` (this program, run through CONFIG_COMPAT) for the LEDs and the app. |
| `../../Buildroot/.../usr/bin/looppad-upgrade` | new OS | The 64 -> 64 half of the same upgrade stick: to the stick's release from any other unified release. See below. |
| `../../Buildroot/.../usr/bin/looppad-usbwatch` | new OS | `S71usbwatch`: hands an upgrade stick to `looppad-upgrade` and a rollback stick to `looppad-rollback`, in both modes. |

`../../make-release.sh` assembles `release/looppad-<v>-usb.zip` and `release/looppad-<v>-rollback-usb.zip`. They are separate on purpose: a stick left in after an upgrade must not undo it.

## How it gets in

LoopPad_OS has no OS updater. The only USB hook is pusalp1's app updater (V3.26 and later):

1. It mounts `/dev/sda1` and takes any `rpi_lp1_<ver>.bin` whose version differs from its own. Only `sda1`: with other USB storage plugged in first (a Novation Launchpad shows a small "onboarding" drive) the stick is `sdb` and LoopPad_OS never sees it, so the owner has to unplug such gear for this step. Everything after it (lpupgrade, looppad-usbwatch, looppad-upgrade, looppad-rollback) finds the stick on any USB disk.
2. It gunzips and untars the file and copies `install/pusalp1` over `/data/bin/pusalp1`. **It keeps no copy of the app it replaces.**
3. It reboots.

`rpi_lp1_9_99.bin` is a plain tgz whose `install/pusalp1` is `lpupgrade`. After the reboot, LoopPad_OS's S90pusalp1 starts lpupgrade as root in `/data/LP1`. Because of (2), the first thing lpupgrade does is write the LoopPad_OS app it carries to `/data/bin/pusalp1.restore`; every way out that does not end in the new OS puts it back at `/data/bin/pusalp1`.

The 64-bit pusalp1 on the new OS only takes `rpi64_lp1_*.bin`, so `rpi_lp1_9_99.bin` does nothing there. The new OS reads the same stick's `looppad-upgrade/` itself instead - next section.

## The same stick on the new OS: 64 -> 64

`looppad-usbwatch` (`S71usbwatch`, both modes) passes a stick with `looppad-upgrade/manifest.txt` to `/usr/bin/looppad-upgrade`, which:

- **decides** whether to upgrade: whenever the stick's release differs from the running one, newer or older. The running one is `/boot/slots/<slot>/release.txt` (`VERSION`, `ROOTFS` sha256), written by whichever stick installed the slot (`upgrade.sh` too); a card without one is compared by the git hash in `/etc/os-release`. Same release: nothing happens, no LEDs, so a stick left in is harmless.
- **verifies** the signed manifest and every file with `lpupgrade verify`, stops pusalp1 (pusa) or padd (jack) and drives the pads with `lpupgrade ledd`.
- writes the rootfs into the **other A/B slot** (`write-at`, read back with `sha-at`), its boot files into `/boot/slots/<other>/` (root=, pusa's kernel arguments, `panic=10`), `/data/.looppad-upgrade-state`, and `/boot/tryboot.txt` = the new `config.txt` + `os_prefix=slots/<other>/`, then `reboot "0 tryboot"`. The running slot and `config.txt` are not touched; nor is the firmware in the boot root.
- **on probation**, `S04migrate` starts `looppad-commit --ab`: commit (tryboot.txt becomes config.txt) once pusalp1 with its pads (pusa), or jackd, mod-host and padd (jack; no padd on a Pisound), have run 30 s without a restart. Otherwise the watchdog, `panic=10` or the 5-minute give-up reboot into the old slot, where `looppad-upgrade --failed` shows red pad 16 while the stick is in and then clears the state, so the stick is not retried in a loop.
- On a **migrated card** (slot B running, slot A still LoopPad_OS), the first such upgrade overwrites slot A and removes `/boot/legacy` first: from then on the fallback is the previous unified release, and the rollback stick does nothing. Same as `upgrade-over-ssh.sh`.

Pads as for 32 -> 64; 6 (backup) is skipped, as is 11 (MBR); 6 instead means "removing LoopPad_OS's boot files" on a migrated card. Log: `/data/log/upgrade.log`.

A unit running a release from before this existed (no `/usr/bin/looppad-upgrade`, e.g. 20261206-b5dcf5f) ignores the stick: upgrade it once with `upgrade-over-ssh.sh` or a card reader.

## Card, before and after

```
             LoopPad_OS                       after the upgrade
p1  boot     config.txt zImage ...           config.txt replaced (os_prefix=slots/B/);
                                             everything else LoopPad_OS had stays;
                                             + slots/B/  legacy/  looppad-parts.txt
p2  rootfs   LoopPad_OS (32-bit)             = slot A, untouched
p3  /data    LP1/ config/ dropbear/ ...      = /data, untouched (not moved)
--  free     512 MB left by grow_data.c      p4 = slot B, the unified OS
```

`/boot/looppad-parts.txt` (`DATA=p3 SLOT_A=p2 SLOT_B=p4`) tells the new OS, and the host scripts (`lib-sdcard.sh`, `upgrade-*.sh`, `rollback-sdcard.sh`), that this card uses the migrated layout. Without the file, the freshly flashed layout is assumed: p2 slot A, p3 slot B, p4 data.

The new OS boots from `slots/B/` through `os_prefix` - kernel, DTB, overlays and `cmdline.txt` all come from there, and the firmware (`start4.elf`) stays LoopPad_OS's, which is what booted it on probation. `looppad-parts CMDLINE` names the live `cmdline.txt`; `S06boardvariant` edits that one, never LoopPad_OS's in the boot root.

## How every failure ends

| when | what happens | what the owner does |
|---|---|---|
| stick pulled, or files in a subfolder, before the upgrader finds them | corners blink amber; after 3 minutes the app goes back and the LP1 restarts normally (with a stick in but no `looppad-upgrade/`: red pad 2 first) | nothing / pull the stick |
| step 4 check fails: no LEDs, no tryboot, no room, unreadable card end, foreign p4, missing tool... | red pad 5, **nothing written**, app back | pull the stick |
| any later step fails (incl. the stick pulled mid-write) | undone, red pad N, app back | pull the stick |
| power cut during the upgrade | LoopPad_OS boots (nothing it boots from was touched); the stick restarts the upgrade | switch on |
| new kernel panics on its first boot | `panic=10` reboots; tryboot is spent, so that is LoopPad_OS | nothing |
| new OS hangs on its first boot | the hardware watchdog (armed by `looppad-commit`) resets it into LoopPad_OS | nothing |
| new OS boots but pusalp1 does not come up and stay up for 30 s | `looppad-commit` reboots into LoopPad_OS | nothing |
| power cut during that first boot | LoopPad_OS | switch on |
| back on LoopPad_OS after any of the last four, stick still in | its app reinstalls the upgrader, which sees `/data/.lpupgrade-state` = `tryboot`: red pad 16, app back. It stays red until it has seen the stick go (it waits up to 30 s for USB to find the stick after power-on first), and only then clears the note | pull the stick (re-insert to try again) |
| power cut during the commit | the commit is one file renamed over `config.txt`: one OS or the other | switch on |
| owner wants LoopPad_OS back later | rollback stick | plug it in |

What is left: a power cut while new files are written to the FAT boot partition (steps 11-13) can in principle damage the FAT itself, as any write to it can; and a failing SD card.

## LED codes (pad = row*4+col+1, reading order)

| pads | meaning |
|---|---|
| corners blink amber | waiting for a stick with `looppad-upgrade/` (up to 3 minutes) |
| 1-4 blue | verifying the signed manifest and every file, copying to `/tmp` |
| 5 | device checks - nothing written before this passes |
| 6 | backup of `LP1/` (without the sessions, `sess<N>/` and `save/`), `config/`, `dropbear/` to the stick |
| 7-9 amber | writing the rootfs to the end of the card |
| 10 amber | reading it back, sha256 against the manifest |
| 11 amber | MBR entry 4 |
| 12 amber | boot files: `legacy/`, `slots/B/`, partition map |
| 13 amber | `/data`: `looppad_mode=pusa`, LoopPad_OS app back in place, marker |
| 14 amber | `tryboot.txt` |
| all green | rebooting into the new OS, on probation |
| red, pad N blinking | failed at that step; 2 = bad, unsigned or missing payload, 16 = the new OS's first boot did not commit |

The rollback stick uses the same colours: blue checks (pad 1-2), amber while the boot partition changes (3-5), green, or red with nothing changed.

## Rollback

- **Owner, no PC:** the rollback stick. `looppad-rollback` checks everything first (LoopPad_OS boot files in `legacy/`, slot A still LoopPad_OS, a 32-bit app in `/data/bin` - it installs the one it carries if not), then puts LoopPad_OS's files back in the boot root while `config.txt` points at `slots/B/`, and swaps `config.txt` last. Every intermediate state boots.
- **Technician:** `./rollback-sdcard.sh --legacy /dev/sdX` with the card in a reader, same order.
- The watcher (`looppad-usbwatch`) checks each stick once, as it is plugged in. pusalp1 mounts the same stick read-write at `/tmp/mnt` for its app updates, and the kernel then refuses a second, read-only mount, so the watcher looks on an existing mount first, and retries for about 20 s.
- After a successful upgrade the upgrade stick does nothing: the 64-bit app takes only `rpi64_lp1_*.bin`, and the commit removed `/data/.lpupgrade-state`. Verified on hardware with the stick left in, including a reboot.
- Both work until a regular A/B upgrade reuses slot A. Back to the unified OS afterwards: the upgrade stick again; it reuses p4 and `/boot/legacy`.

## Testing without a device

```
tools/legacy-upgrade/build.sh              # needs an armhf gcc (CROSS=) and Docker
build/lpupgrade verify <unzipped stick>/looppad-upgrade     # runs through qemu binfmt
build/lpupgrade extract-app /tmp/app && cmp /tmp/app build/legacy-pusalp1
build/lpupgrade mbr show <card image>
```

`upgrade.sh` runs under LoopPad_OS's own busybox in bwrap against a sparse card image; `looppad-commit`, `S04migrate` and `looppad-rollback` under the new OS's userspace the same way. In both, BusyBox `mountpoint` and `pidof` need stubs (bind mounts share the device number; qemu-binfmt replaces `argv[0]`).

What the simulation did not catch, and the hardware did: pusalp1 logs to `/data/LP1/lp1.log`, not to S90's `/var/log/pusalp1.log`; USB has not found the stick yet a second after power-on; pusalp1 already has the stick mounted when the rollback watcher looks. Test on a real LP1 before a release.

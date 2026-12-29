# LoopPad OS

The system software for the Looperlative LoopPad: a pedalboard of LV2 effects
that you arrange in a web browser, and the LP1 looper.

| Hardware | Works |
|---|---|
| Looperlative LoopPad / LP1 with a Raspberry Pi 4 | Yes: sound, 4x4 pad, both modes |
| Raspberry Pi 4 with a Blokas Pisound | Yes, MOD mode only |

The same card works in both, and finds out by itself which one it is in.

## Two modes

- **MOD mode** runs the pedalboard, with more than 160 effects. Open
  `http://<device>:8888/` in a browser to use it. The LP1 looper is one of the
  pedals. More free pedals are in the Pedal Collection, which you open from that
  page.
- **pusa mode** runs `pusalp1`, the LP1 looper on its own, as earlier LoopPads
  did. It needs the LP1 hardware.

To change the mode, hold a pad button while you switch on, until it lights:
lower left for pusa mode, lower right for MOD mode. A new card starts in MOD
mode. (Some files and commands call MOD mode `jack`.)

## Install

The newest release is **pi4-v2.0-rc2**, a test release:

| Download | For |
|---|---|
| [Card image](https://upgrade.looperlative.com/LoopPad/pi4-v2.0-rc2/looppad-pi4-v2.0-rc2.img.xz) | A new card |
| [USB upgrade](https://upgrade.looperlative.com/LoopPad/pi4-v2.0-rc2/looppad-pi4-v2.0-rc2-usb.zip) | Upgrading, with your loops and settings kept |
| [USB rollback](https://upgrade.looperlative.com/LoopPad/pi4-v2.0-rc2/looppad-pi4-v2.0-rc2-rollback-usb.zip) | Going back to LoopPad_OS |
| [Source of the free programs](https://upgrade.looperlative.com/LoopPad/pi4-v2.0-rc2/looppad-pi4-v2.0-rc2-sources.tar) | Not needed to use or build the system |

Add `.sha256` to a link for its checksum. What is new in each release is on the
Releases page of this repository.

**New card.** Write the card image (`.img.xz`) to a card of 4 GB or more with Raspberry
Pi Imager ("Use custom", no customisation settings). **This erases the card.**

**Upgrade, and keep your loops and settings.** Copy the contents of the
`-usb.zip` file to a USB stick (FAT32), and plug it into the running LoopPad. It
works from the original LoopPad_OS and from version 2.0 or later of this system.
The `README.txt` in the zip explains the steps and the lights. From `pi4-v1.0`,
use `upgrade-sdcard.sh` or `upgrade-over-ssh.sh` instead.

**Go back.** After an upgrade from LoopPad_OS, a stick with the contents of the
`-rollback-usb.zip` file restores it, until you upgrade a second time. To return
to an earlier release of this system, use that release's upgrade stick.

Back up first: the settings page of the web interface can save your data to a USB
stick, and restore it.

## Network and passwords

- Ethernet works when you plug it in. Set the WiFi network in the web page, under
  Settings, Advanced. For more about WiFi, see
  [`Buildroot/WIFI-CONFIG.md`](Buildroot/WIFI-CONFIG.md).
- The LoopPad's own WiFi network uses the password `looperlative` on every
  device. Change it if other people can reach your LoopPad.
- The web page has no password. Use the LoopPad only on networks you trust.
- SSH accepts only keys. Download one in the web page, under Settings, Advanced, or
  copy your own public key to the card's `boot` partition as `authorized_keys`.
  Anyone who can open the web page can download a key and log in as `root`.
- `root` has no password at a keyboard and screen connected to the device.

## Build it yourself

You need a 64-bit Linux PC and about 25 GB of space.

```sh
sudo apt install build-essential git libncurses-dev rsync wget curl cpio unzip bc \
     python3 file bison flex libssl-dev genimage dosfstools mtools xz-utils

git clone https://github.com/looperlative/LoopPad_Unified
cd LoopPad_Unified/Buildroot
./setup.sh                      # downloads the kernel and Buildroot
cd build/buildroot
make O=../output BR2_EXTERNAL=../.. looppad_jack_defconfig
make O=../output                # the system, and the compiler the effects need

cd ../../..
tools/modplugins/build-plugins.sh       # the effects
plugins/build-plugins.sh                # more effects; downloads Rust
cd Buildroot/build/buildroot
make O=../output                # the image again, now with the effects
```

The card image is `Buildroot/build/output/images/sdcard.img`.

- If your shell sets `LD_LIBRARY_PATH`, put `env -u LD_LIBRARY_PATH` before each
  `make`.
- The LP1 looper and the USB upgrader come ready built, in
  [`prebuilt/`](prebuilt/README.md). Everything else is built from source, apart
  from the firmware for the Raspberry Pi and its WiFi.
- USB upgrade packages must be signed by Looperlative, so your own build makes
  only the card image.

More detail: [`Buildroot/README.md`](Buildroot/README.md) and
[`docs/DEVELOPMENT.md`](docs/DEVELOPMENT.md).

## Problems and questions

Please open an issue, and say which release you use and what you were doing.

## License

Mostly GPL-2.0-or-later, with some parts under other free licenses. `pusalp1` and
`lv2lp1` are proprietary and are provided only as finished programs. See
[`LICENSES.md`](LICENSES.md).

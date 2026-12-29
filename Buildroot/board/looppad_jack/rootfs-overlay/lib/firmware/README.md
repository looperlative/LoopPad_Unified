# Vendored WiFi firmware

These files are **not** part of this project and are **not** covered by the
repository's GPL-2.0-or-later licence. They are redistributable binary firmware,
copied unmodified, and they are here only because the Raspberry Pi 4's on-board
Cypress/Broadcom CYW43455 will not associate without them.

| Path | Upstream | Licence |
|---|---|---|
| `brcm/brcmfmac43455-sdio*.bin`, `*.clm_blob` | [RPi-Distro/firmware-nonfree](https://github.com/RPi-Distro/firmware-nonfree/tree/bullseye/debian/config/brcm80211/cypress), branch `bullseye`: `cyfmac43455-sdio-standard.bin` (version 7.45.241) and `cyfmac43455-sdio.clm_blob` | [`LICENCE.cypress`](LICENCE.cypress) |
| `brcm/brcmfmac43455-sdio*.txt` | board settings, distributed with the firmware | as upstream |
| `regulatory.db`, `regulatory.db.p7s` | [wireless-regdb](https://git.kernel.org/pub/scm/linux/kernel/git/sforshee/wireless-regdb.git) | ISC |

The Cypress licence allows reproducing and distributing the firmware in binary
form, for use with Cypress chips such as the one on the Raspberry Pi 4.

The `brcmfmac43455-sdio.<board>.txt` files are per-board NVRAM calibration data.
Several non-Raspberry-Pi boards are present because they arrive as a set from
upstream; only the `raspberrypi,4-model-b` entries are used here.

Nothing in this directory was written, modified, or is maintained by this
project. If you are auditing licences for a derived product, treat these as
third-party binaries and go to the upstream sources above.

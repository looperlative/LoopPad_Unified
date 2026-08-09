# Vendored WiFi firmware

These files are **not** part of this project and are **not** covered by the
repository's GPL-2.0-or-later licence. They are redistributable binary firmware
copied verbatim from the upstream
[linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware) tree, and
they are here only because the Raspberry Pi 4's on-board Cypress/Broadcom
CYW43455 will not associate without them.

| Path | Upstream | Licence |
|---|---|---|
| `brcm/brcmfmac43455-sdio.*` | `linux-firmware/brcm/` | `LICENCE.cypress` — Cypress/Broadcom redistributable binary licence |
| `regulatory.db`, `regulatory.db.p7s` | [wireless-regdb](https://git.kernel.org/pub/scm/linux/kernel/git/sforshee/wireless-regdb.git) | ISC |

Both licences permit redistribution in binary form, unmodified, with the licence
text included. The full `LICENCE.cypress` text ships beside the firmware in
linux-firmware; consult that tree for the authoritative terms before
redistributing this image.

The `brcmfmac43455-sdio.<board>.txt` files are per-board NVRAM calibration data.
Several non-Raspberry-Pi boards are present because they arrive as a set from
upstream; only the `raspberrypi,4-model-b` entries are used here.

Nothing in this directory was written, modified, or is maintained by this
project. If you are auditing licences for a derived product, treat these as
third-party binaries and go to the upstream sources above.

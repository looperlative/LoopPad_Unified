#!/bin/bash
# Build a compressed, publishable SD card image from the current build tree.
#
#   ./make-release.sh              # name it from git
#   ./make-release.sh 1.0          # name it looppad-jack-1.0.img.xz
#
# Produces release/<name>.img.xz and release/<name>.img.xz.sha256, and prints
# what to tell people to do with them. Nothing is uploaded anywhere.
#
# The image itself carries no SSH key and no fixed WiFi passphrase - see
# S00mount and S05firstboot. That is what makes it publishable at all, so this
# script checks it rather than trusting it.

set -euo pipefail

die() { echo "ERROR: $*" >&2; exit 1; }

HERE="$(cd "$(dirname "$0")" && pwd)"
IMAGES="${HERE}/Buildroot/build/output/images"
IMG="${IMAGES}/sdcard.img"
OUTDIR="${HERE}/release"

command -v xz >/dev/null || die "xz not installed"

# --- Name -------------------------------------------------------------------

VERSION="${1:-}"
if [ -z "${VERSION}" ]; then
    if git -C "${HERE}" rev-parse --git-dir >/dev/null 2>&1; then
        VERSION="$(date -u +%Y%m%d)-$(git -C "${HERE}" rev-parse --short HEAD)"
        if [ -n "$(git -C "${HERE}" status --porcelain)" ]; then
            echo "WARNING: working tree is dirty; the image may not match any commit."
            echo "         Naming this build ${VERSION}-dirty."
            VERSION="${VERSION}-dirty"
        fi
    else
        VERSION="$(date -u +%Y%m%d)"
    fi
fi
NAME="looppad-jack-${VERSION}"

# --- Checks -----------------------------------------------------------------

[ -f "${IMG}" ] || die "no image at ${IMG}
Build it first: cd Buildroot/build/buildroot && env -u LD_LIBRARY_PATH make O=../output"

# The build must be at least as new as the tracked source, or you are about to
# publish yesterday's image with today's version number. Compares against the
# newest tracked file rather than the whole tree, so build output does not count.
NEWEST_SRC="$(git -C "${HERE}" ls-files -z 2>/dev/null \
    | xargs -0 -r stat -c %Y 2>/dev/null | sort -n | tail -1 || true)"
if [ -n "${NEWEST_SRC}" ] && [ "$(stat -c %Y "${IMG}")" -lt "${NEWEST_SRC}" ]; then
    die "${IMG} is older than the newest tracked source file.
Rebuild before releasing: cd Buildroot/build/buildroot && env -u LD_LIBRARY_PATH make O=../output"
fi

# Refuse to ship an image with a baked-in SSH key. Check the BUILT ROOTFS, not
# the source tree - the rootfs is what actually gets published.
#
# And grep for key material rather than for a filename: renaming
# authorized_keys.root to authorized_keys.root.mine, to build a release without
# it, copies it into the image under the new name. (post-build.sh now deletes
# those variants; this is the backstop that catches it if that ever regresses.)
TARGET_DIR="${HERE}/Buildroot/build/output/target"
LEAK="$(grep -rlE '^(ssh-(rsa|ed25519|dss)|ecdsa-sha2-)' \
            "${TARGET_DIR}/etc/ssh" "${TARGET_DIR}/root" 2>/dev/null || true)"
if [ -n "${LEAK}" ]; then
    die "the built rootfs contains SSH public key material:

$(echo "${LEAK}" | sed "s|${TARGET_DIR}|<target>|")

A release image must not carry anyone's key. Keep your own copy OUTSIDE
rootfs-overlay/ (board/looppad_jack/authorized_keys.root.private is gitignored
for this), then rebuild:

    cd Buildroot/build/buildroot && env -u LD_LIBRARY_PATH make O=../output"
fi

# Same for the AP passphrase: the placeholder is what triggers per-device
# generation on first boot, so a real one here means every device ships alike.
HOSTAPD="${HERE}/Buildroot/build/output/target/etc/hostapd/hostapd.conf"
if [ -f "${HOSTAPD}" ] && ! grep -q '^wpa_passphrase=CHANGEME' "${HOSTAPD}"; then
    die "${HOSTAPD#"${HERE}"/} has a real passphrase, not the CHANGEME placeholder.
Every device flashed from this release would share it. Restore the placeholder
in board/looppad_jack/rootfs-overlay/etc/hostapd/hostapd.conf and rebuild."
fi

# The image must actually contain effects. /usr/lib/lv2 holds 25 LV2 SPEC
# bundles plus eg-amp before the cross-built plugins are copied in, so a count
# at or below 26 means post-build.sh found nothing staged and this release would
# boot to a MOD stack with nothing to put in a pedalboard. That shipped once.
LV2_DIR="${TARGET_DIR}/usr/lib/lv2"
LV2_COUNT="$(find "${LV2_DIR}" -maxdepth 1 -name '*.lv2' -type d 2>/dev/null | wc -l)"
if [ "${LV2_COUNT}" -le 26 ]; then
    die "the built rootfs has only ${LV2_COUNT} LV2 bundles - the effects are missing.

Everything at or below 26 is the LV2 specification bundles plus eg-amp. Build
the plugins, then rebuild the image:

    ./tools/modplugins/build-plugins.sh
    ./plugins/build-plugins.sh
    cd Buildroot/build/buildroot && env -u LD_LIBRARY_PATH make O=../output"
fi
echo "Plugins: ${LV2_COUNT} LV2 bundles in the image"
echo

# --- Compress ---------------------------------------------------------------

mkdir -p "${OUTDIR}"
OUT="${OUTDIR}/${NAME}.img.xz"

RAW_SIZE=$(stat -c %s "${IMG}")
echo "Image:   ${IMG}"
echo "         $(numfmt --to=iec "${RAW_SIZE}") uncompressed"
echo "Output:  ${OUT}"
echo
echo "Compressing (-9, all cores). The image is mostly sparse zeros, so this is"
echo "faster than its size suggests..."

# -T0 = one thread per core. -9 is worth it here: the payload is a 512 MiB
# rootfs, and the rest is runs of zeros that any preset eats for free.
xz -9 -T0 -c "${IMG}" > "${OUT}.tmp"
mv -f "${OUT}.tmp" "${OUT}"

( cd "${OUTDIR}" && sha256sum "${NAME}.img.xz" > "${NAME}.img.xz.sha256" )

OUT_SIZE=$(stat -c %s "${OUT}")

# --- Verify -----------------------------------------------------------------

echo "Verifying the archive..."
xz -t "${OUT}" || die "the compressed image failed its integrity check"

echo
echo "Done."
echo "  ${OUT}"
echo "  $(numfmt --to=iec "${OUT_SIZE}")  (from $(numfmt --to=iec "${RAW_SIZE}"), $(( 100 - OUT_SIZE * 100 / RAW_SIZE ))% smaller)"
echo "  $(cat "${OUTDIR}/${NAME}.img.xz.sha256")"
echo
echo "To write it:"
echo "    ./flash-sdcard.sh /dev/sdX ${OUT#"${HERE}"/}"
echo
echo "Then, before first boot, put an SSH public key on the card's boot partition:"
echo "    cp ~/.ssh/id_ed25519.pub  /media/\$USER/boot/authorized_keys"

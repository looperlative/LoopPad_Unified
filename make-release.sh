#!/bin/bash
# Build the publishable release artifacts from the current build tree.
#
#   ./make-release.sh              # name it from git
#   ./make-release.sh 1.0          # name it looppad-1.0
#
# Produces, in release/:
#   looppad-<v>.img.xz (+ .sha256)    full SD card image, for new cards
#   looppad-<v>.img.bmap              its block map: flash-sdcard.sh (bmaptool)
#                                     writes only the ~25% of it that is data
#   looppad-<v>-rollback-usb.zip      USB stick contents that take an upgraded
#                                     device back to LoopPad_OS
#   looppad-<v>-usb.zip (+ .sha256)   USB stick contents that upgrade a device
#                                     running LoopPad_OS in place, keeping its
#                                     loops, settings and licence (see
#                                     tools/legacy-upgrade/README.md)
# and prints what to tell people to do with them. Nothing is uploaded anywhere.
#
# Environment:
#   IMAGES=<dir>     take build output from <dir> instead of Buildroot/build/...
#   SKIP_IMG=1       only build the USB package
#   SKIP_USB=1       only build the SD card image
#   LOOPPAD_SIGNING_KEY=<file>   the key for the USB packages; without one, only
#                    the card image is made
#
# The image itself carries no SSH key - see S00mount. That is what makes it
# publishable at all, so this script checks it rather than trusting it. The
# WiFi AP passphrase is the fixed default "looperlative" (see S05firstboot).

set -euo pipefail

die() { echo "ERROR: $*" >&2; exit 1; }

HERE="$(cd "$(dirname "$0")" && pwd)"
IMAGES="${IMAGES:-${HERE}/Buildroot/build/output/images}"
IMG="${IMAGES}/sdcard.img"
OUTDIR="${HERE}/release"

command -v xz >/dev/null || die "xz not installed"
[ "${SKIP_IMG:-0}" = 1 ] || command -v bmaptool >/dev/null \
    || die "bmaptool not installed (sudo apt install bmap-tools)"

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
NAME="looppad-${VERSION}"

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
TARGET_DIR="${TARGET_DIR:-$(dirname "${IMAGES}")/target}"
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

# The AP passphrase must be the documented default, "looperlative". Anything
# else here is a private passphrase that would ship on every device flashed from
# this release.
HOSTAPD="${TARGET_DIR}/etc/hostapd/hostapd.conf"
if [ -f "${HOSTAPD}" ] && ! grep -qx 'wpa_passphrase=looperlative' "${HOSTAPD}"; then
    die "${HOSTAPD#"${HERE}"/} does not have the default AP passphrase
\"looperlative\". Restore it in
board/looppad_jack/rootfs-overlay/etc/hostapd/hostapd.conf and rebuild."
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

# /data must grow itself: most people write the image with Raspberry Pi Imager,
# and without this they are left with a 128 MB /data.
[ -x "${TARGET_DIR}/usr/bin/looppad-growdata" ] \
    && grep -q '^/usr/bin/looppad-growdata' "${TARGET_DIR}/etc/init.d/S00mount" \
    || die "the built rootfs does not expand /data at first boot: rebuild the image
with BR2_PACKAGE_LOOPPAD_GROWDATA=y (configs/looppad_jack_defconfig)"

# And the lv2lp1 pedal, which S64datalv2 installs into /data/mod/lv2 on upgrade
# (post-build.sh). An LP1 owner cannot do without it.
DATA_LV2="${TARGET_DIR}/usr/share/looppad/data-lv2"
[ -f "${DATA_LV2}/.stamp" ] && [ -d "${DATA_LV2}/lv2lp1.lv2" ] \
    || die "the built rootfs carries no lv2lp1 for /data/mod/lv2.

It comes from prebuilt/lv2lp1.lv2. Rebuild the image:

    cd Buildroot/build/buildroot && env -u LD_LIBRARY_PATH make O=../output"
echo "         $(tail -n +2 "${DATA_LV2}/.stamp" | wc -l) for /data/mod/lv2: $(tail -n +2 "${DATA_LV2}/.stamp" | tr '\n' ' ')"
echo

mkdir -p "${OUTDIR}"

if [ "${SKIP_IMG:-0}" != 1 ]; then
# --- Name the release on the card --------------------------------------------
# The record a USB upgrade writes (looppad-upgrade), for slot A, which a new card
# runs. The settings page shows it, and a stick with this release then knows
# that there is nothing to do.
[ -f "${IMAGES}/rootfs.ext2" ] || die "missing build artifact: ${IMAGES}/rootfs.ext2"
command -v mcopy >/dev/null || die "mcopy not installed (sudo apt install mtools)"
IMG_MTIME="$(stat -c %Y "${IMG}")"
BOOT_START="$(sfdisk -J "${IMG}" | python3 -c 'import json,sys; print(json.load(sys.stdin)["partitiontable"]["partitions"][0]["start"] * 512)')"
RECORD="$(mktemp)"
{
    echo "VERSION ${VERSION}"
    echo "ROOTFS $(sha256sum "${IMAGES}/rootfs.ext2" | cut -d' ' -f1) $(stat -c %s "${IMAGES}/rootfs.ext2")"
} > "${RECORD}"
mcopy -o -i "${IMG}@@${BOOT_START}" "${RECORD}" ::slots/A/release.txt \
    || die "cannot write the release name to ${IMG}"
mtype -i "${IMG}@@${BOOT_START}" ::slots/A/release.txt | cmp -s - "${RECORD}" \
    || die "the release name in ${IMG} does not read back"
rm -f "${RECORD}"
touch -d "@${IMG_MTIME}" "${IMG}"

# --- Compress ---------------------------------------------------------------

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

# The block map. It must describe a hole-filled image (see
# board/looppad_jack/fill-fs-holes.py): post-image.sh does that, and doing it
# again here costs nothing, changes no byte of content, and covers an image
# built before that step existed. The bmap carries a SHA-256 per range, so
# bmaptool also verifies what it writes.
# Keep the image's mtime: the build-age check above reads it.
IMG_MTIME="$(stat -c %Y "${IMG}")"
python3 "${HERE}/Buildroot/board/looppad_jack/fill-fs-holes.py" "${IMG}" >/dev/null
touch -d "@${IMG_MTIME}" "${IMG}"
bmaptool create -o "${OUTDIR}/${NAME}.img.bmap" "${IMG}"

OUT_SIZE=$(stat -c %s "${OUT}")

# --- Verify -----------------------------------------------------------------

echo "Verifying the archive..."
xz -t "${OUT}" || die "the compressed image failed its integrity check"

echo
echo "Done."
echo "  ${OUT}"
echo "  $(numfmt --to=iec "${OUT_SIZE}")  (from $(numfmt --to=iec "${RAW_SIZE}"), $(( 100 - OUT_SIZE * 100 / RAW_SIZE ))% smaller)"
echo "  $(cat "${OUTDIR}/${NAME}.img.xz.sha256")"
echo "  ${OUTDIR}/${NAME}.img.bmap"
echo
echo "To write it:"
echo "    ./flash-sdcard.sh /dev/sdX ${OUT#"${HERE}"/}"
echo "or, on any OS, Raspberry Pi Imager: \"Use custom\", pick the .img.xz, and no"
echo "customisation settings. /data expands to fill the card at first boot."
echo
echo "Then, before first boot, put an SSH public key on the card's boot partition:"
echo "    cp ~/.ssh/id_ed25519.pub  /media/\$USER/boot/authorized_keys"
fi   # SKIP_IMG

[ "${SKIP_USB:-0}" = 1 ] && exit 0

# --- USB upgrade package for devices running LoopPad_OS -----------------------
#
# Layout of the stick (FAT32 or exFAT, files at the top level):
#
#   rpi_lp1_9_99.bin           LoopPad_OS's pusalp1 installs this as an app
#                              update (any rpi_lp1_*.bin whose version differs
#                              from its own) and reboots; it is really
#                              lpupgrade, the stage-1 upgrader, with LoopPad_OS's
#                              app embedded (put back on any failure). Unsigned:
#                              that updater does not check signatures.
#   looppad-upgrade/
#     manifest.txt             VERSION, ROOTFS <sha256> <bytes> (uncompressed),
#                              FILE <sha256> <bytes> <name> for each file below
#     manifest.sig             RSA-PSS over manifest.txt, with Looperlative's key
#     upgrade.sh               the steps; run by lpupgrade once verified
#     rootfs.ext2.gz           the new rootfs. gzip, not xz: LoopPad_OS's
#                              busybox has zcat
#     boot.tar                 kernel8.img, DTB, overlays/, start4.elf,
#                              fixup4.dat, config.txt, cmdline.txt
#   README.txt

LU="${HERE}/tools/legacy-upgrade"
LPUPGRADE="${HERE}/prebuilt/lpupgrade"
# Looperlative's own settings, which say where the key is; not in the public tree.
if [ -f "${HERE}/public-release/release.conf" ]; then
    cd "${HERE}"
    . public-release/release.conf
fi
KEY="${LOOPPAD_SIGNING_KEY:-}"
if [ ! -f "${KEY}" ]; then
    echo
    echo "No USB packages: they must be signed with Looperlative's key, because"
    echo "devices refuse any other. The card image above does not need it."
    exit 0
fi
[ -f "${LPUPGRADE}" ] || die "missing prebuilt/lpupgrade"
# The upgrader must carry LoopPad_OS's app: it is the only way back for a device
# whose app it replaced (see EMBEDDED APP in lpupgrade.c).
[ "$(tail -c 44 "${LPUPGRADE}" | head -c 8)" = "LPUAPP01" ] \
    || die "prebuilt/lpupgrade has no embedded LoopPad_OS app"
# And the image must carry the upgrader, or an upgraded device cannot roll back
# from a stick (S71usbwatch, looppad-rollback), nor upgrade from one to the
# next release (looppad-upgrade).
if command -v debugfs >/dev/null; then
    debugfs -R "stat /usr/libexec/lpupgrade" "${IMAGES}/rootfs.ext2" 2>/dev/null | grep -q "Type: regular" \
        || die "the image has no /usr/libexec/lpupgrade: rebuild the image"
    for f in /usr/bin/looppad-commit /usr/bin/looppad-rollback /usr/bin/looppad-upgrade \
             /usr/bin/looppad-usbwatch /etc/init.d/S71usbwatch; do
        debugfs -R "stat ${f}" "${IMAGES}/rootfs.ext2" 2>/dev/null | grep -q "Type: regular" \
            || die "the image has no ${f}: rebuild it"
    done
fi
for f in rootfs.ext2 kernel8.img bcm2711-rpi-4-b.dtb start4.elf fixup4.dat config.txt \
         slots/B/cmdline.txt; do
    [ -e "${IMAGES}/${f}" ] || die "missing build artifact: ${IMAGES}/${f}"
done
[ -d "${IMAGES}/overlays" ] || die "missing ${IMAGES}/overlays"
python3 -c 'import cryptography' 2>/dev/null \
    || die "python3 'cryptography' module needed to sign the manifest"

USBNAME="${NAME}-usb"
STAGE="$(mktemp -d)"
trap 'rm -rf "${STAGE}"' EXIT
P="${STAGE}/looppad-upgrade"
mkdir -p "${P}" "${STAGE}/install"

echo
echo "USB package: staging in ${STAGE}"

cp "${LPUPGRADE}" "${STAGE}/install/pusalp1"
chmod 755 "${STAGE}/install/pusalp1"
( cd "${STAGE}" && tar czf rpi_lp1_9_99.bin install && rm -rf install )

cp "${LU}/upgrade.sh" "${P}/upgrade.sh"

BT="${STAGE}/boot"
mkdir -p "${BT}"
cp "${IMAGES}/kernel8.img" "${IMAGES}/bcm2711-rpi-4-b.dtb" "${IMAGES}/start4.elf" \
   "${IMAGES}/fixup4.dat" "${IMAGES}/config.txt" "${BT}/"
cp "${IMAGES}/slots/B/cmdline.txt" "${BT}/cmdline.txt"
cp -r "${IMAGES}/overlays" "${BT}/overlays"
( cd "${BT}" && tar cf "${P}/boot.tar" --owner=0 --group=0 . )
rm -rf "${BT}"

echo "Compressing the rootfs (gzip -9)..."
ROOTFS_SHA="$(sha256sum "${IMAGES}/rootfs.ext2" | cut -d' ' -f1)"
ROOTFS_BYTES="$(stat -c %s "${IMAGES}/rootfs.ext2")"
if command -v pigz >/dev/null; then
    pigz -9 -c "${IMAGES}/rootfs.ext2" > "${P}/rootfs.ext2.gz"
else
    gzip -9 -c "${IMAGES}/rootfs.ext2" > "${P}/rootfs.ext2.gz"
fi

{
    echo "VERSION ${VERSION}"
    echo "ROOTFS ${ROOTFS_SHA} ${ROOTFS_BYTES}"
    for f in upgrade.sh rootfs.ext2.gz boot.tar; do
        echo "FILE $(sha256sum "${P}/${f}" | cut -d' ' -f1) $(stat -c %s "${P}/${f}") ${f}"
    done
} > "${P}/manifest.txt"
python3 "${LU}/sign-manifest.py" "${KEY}" "${P}/manifest.txt" "${P}/manifest.sig"

cp "${LU}/README-USB.txt" "${STAGE}/README.txt"

USBZIP="${OUTDIR}/${USBNAME}.zip"
rm -f "${USBZIP}"
( cd "${STAGE}" && zip -q -0 -r "${USBZIP}" README.txt rpi_lp1_9_99.bin looppad-upgrade )
( cd "${OUTDIR}" && sha256sum "${USBNAME}.zip" > "${USBNAME}.zip.sha256" )

echo
echo "  ${USBZIP}"
echo "  $(numfmt --to=iec "$(stat -c %s "${USBZIP}")")"
echo "  $(cat "${OUTDIR}/${USBNAME}.zip.sha256")"
echo
# --- USB rollback package -----------------------------------------------------
# A separate zip on purpose: a stick left in after an upgrade must not undo it.
RBNAME="${NAME}-rollback-usb"
RB="${STAGE}/rollback"
mkdir -p "${RB}/looppad-rollback"
cp "${LU}/README-ROLLBACK.txt" "${RB}/README.txt"
{
    echo "Plugging a USB stick with this file into a LoopPad that was upgraded"
    echo "from LoopPad_OS takes it back to LoopPad_OS. See ../README.txt."
} > "${RB}/looppad-rollback/ROLLBACK-TO-LOOPPAD-OS.txt"
RBZIP="${OUTDIR}/${RBNAME}.zip"
rm -f "${RBZIP}"
( cd "${RB}" && zip -q -r "${RBZIP}" README.txt looppad-rollback )
( cd "${OUTDIR}" && sha256sum "${RBNAME}.zip" > "${RBNAME}.zip.sha256" )
echo "  ${RBZIP}"
echo
echo "To upgrade a device running LoopPad_OS: copy the CONTENTS of the zip to the"
echo "top of a FAT32 stick, plug it into the device and watch the pads."
echo "To go back: the same with ${RBNAME}.zip. See tools/legacy-upgrade/README.md."

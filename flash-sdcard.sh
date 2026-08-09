#!/bin/bash
# Flash the LoopPad_Jack image to an SD card, then expand the data partition.
#
#   ./flash-sdcard.sh /dev/sdX                     # the build tree's sdcard.img
#   ./flash-sdcard.sh /dev/sdX looppad-....img.xz  # a downloaded release
#
# THE TARGET DEVICE IS REQUIRED. This script destroys everything on whatever it
# is pointed at, so it will not guess - a default here is one absent-minded
# invocation away from erasing the wrong disk.
#
# Accepts a raw .img or a compressed .img.xz; the release images are .img.xz.
# Requires sudo.

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
# shellcheck source=lib-sdcard.sh
. "${HERE}/lib-sdcard.sh"

DEV="${1:-}"
IMG="${2:-${HERE}/Buildroot/build/output/images/sdcard.img}"

[ -n "${DEV}" ] || die "usage: $0 <device> [image.img|image.img.xz]
       e.g. $0 /dev/sdX
            $0 /dev/sdX release/looppad-jack-20260808-c7feb33.img.xz

The target device is required on purpose - see the note at the top of this file."

# --- Checks ---------------------------------------------------------------

[ -f "${IMG}" ] || die "image not found: ${IMG}
Build it first: cd Buildroot/build/buildroot && env -u LD_LIBRARY_PATH make O=../output
or pass a downloaded release image as the second argument."

check_target_device "${DEV}"

# Uncompressed size, for the card-size check. `xz --robot --list` reports it
# without decompressing anything: the "totals" line's 5th field is the
# uncompressed byte count.
case "${IMG}" in
    *.xz)
        command -v xz >/dev/null || die "xz not installed, cannot read ${IMG}"
        IMG_SIZE=$(xz --robot --list "${IMG}" | awk '/^totals/ { print $5 }')
        [ -n "${IMG_SIZE}" ] || die "could not read the uncompressed size of ${IMG}"
        COMPRESSED=yes
        ;;
    *)
        IMG_SIZE=$(stat -c %s "${IMG}")
        COMPRESSED=no
        ;;
esac

# A card big enough for the image.
DEV_SIZE=$(sudo blockdev --getsize64 "${DEV}")
if [ "${DEV_SIZE}" -lt "${IMG_SIZE}" ]; then
    die "card is too small: $((DEV_SIZE/1000/1000/1000)) GB < image $((IMG_SIZE/1000/1000/1000)) GB"
fi

# --- Confirm --------------------------------------------------------------

echo "Image:  ${IMG}"
if [ "${COMPRESSED}" = yes ]; then
    echo "        $(stat -c %s "${IMG}" | numfmt --to=iec) compressed, $(numfmt --to=iec "${IMG_SIZE}") written  ($(date -r "${IMG}" '+%Y-%m-%d %H:%M'))"
else
    echo "        $(numfmt --to=iec "${IMG_SIZE}")  built $(date -r "${IMG}" '+%Y-%m-%d %H:%M')"
fi
echo
echo "Target: ${DEV}"
lsblk -o NAME,SIZE,TYPE,FSTYPE,LABEL,MOUNTPOINT,MODEL "${DEV}"
echo
echo "*** Everything on ${DEV} will be destroyed, INCLUDING /data. ***"
echo "To upgrade the OS while KEEPING /data, use ./upgrade-sdcard.sh instead."
read -r -p "Type ERASE to continue: " reply
[ "${reply}" = "ERASE" ] || die "aborted"

# --- Write ----------------------------------------------------------------

unmount_all_parts "${DEV}"

echo "Writing image (this takes several minutes)..."
if [ "${COMPRESSED}" = yes ]; then
    # Decompress straight to the card - no room needed for a 1 GB temp file.
    # pipefail (set above) makes a decompression failure fail the whole thing
    # rather than leaving a half-written card that dd reports as a success.
    xz -dc "${IMG}" | sudo dd of="${DEV}" bs=4M status=progress conv=fsync
else
    sudo dd if="${IMG}" of="${DEV}" bs=4M status=progress conv=fsync
fi
sync

# --- Expand the data partition to fill the card ---------------------------

# p4 is /data on the A/B layout (p1=boot, p2=rootfsA, p3=rootfsB, p4=data).
#
# NOT OPTIONAL. The image ships /data at 128M so the release download is small;
# this is what turns it into the rest of the card. Anyone who writes the image
# by hand with dd, skipping this script, gets a 128 MB /data and will run out of
# room for recordings and plugins.
echo "Expanding data partition..."
sudo partprobe "${DEV}" || true
sleep 2
sudo parted -s "${DEV}" resizepart 4 100%
sudo e2fsck -fp "${DEV}4" || true    # e2fsck returns 1 when it fixed something
sudo resize2fs "${DEV}4"
sync

echo
echo "Done. ${DEV} is ready.  Layout: p1=boot p2=rootfsA(active) p3=rootfsB(empty) p4=data"
echo
echo "SSH: no key ships in the image. Mount the card's boot partition and copy"
echo "your public key to it as 'authorized_keys', or you will need an HDMI"
echo "console to get in:"
echo "    cp ~/.ssh/id_ed25519.pub  /media/\$USER/boot/authorized_keys"
echo
echo "The WiFi AP passphrase is generated on first boot; read it afterwards from"
echo "looppad-ap-password.txt on the same boot partition."
echo
echo "Restore a /data backup if you have one:"
echo "    ./restore-data.sh ${DEV}"
echo
echo "On first boot, check Ethernet:"
echo "    ip addr show eth0     # expect a DHCP address"
echo "    pgrep -a dhcpcd       # expect exactly ONE instance, on eth0"

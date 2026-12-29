#!/bin/bash
# Upgrade the LoopPad_Jack OS on an SD card WITHOUT touching /data.
#
#   ./upgrade-sdcard.sh            # upgrades the card at /dev/sdf
#   ./upgrade-sdcard.sh /dev/sdX   # some other device
#
# Writes the new rootfs to whichever A/B slot is NOT currently active, installs
# that slot's kernel/DTB/overlays, and flips the active slot. The data partition
# (p4, or p3 on a card migrated from LoopPad_OS) is never opened. Roll back with ./rollback-sdcard.sh.
#
# Requires a card already carrying the 4-partition A/B layout. For an old
# 3-partition card, do a one-time ./flash-sdcard.sh first (that WIPES /data).

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
# shellcheck source=lib-sdcard.sh
. "${HERE}/lib-sdcard.sh"

DEV="${1:-/dev/sdf}"
IMAGES="${HERE}/Buildroot/build/output/images"
ROOTFS="${IMAGES}/rootfs.ext2"

# --- Checks ---------------------------------------------------------------

[ -f "${ROOTFS}" ] || die "rootfs not found: ${ROOTFS}
Build it first: cd Buildroot/build/buildroot && env -u LD_LIBRARY_PATH make O=../output"

for f in kernel8.img bcm2711-rpi-4-b.dtb config.txt slot.txt; do
    [ -e "${IMAGES}/${f}" ] || die "missing build artifact: ${IMAGES}/${f}"
done
[ -d "${IMAGES}/slots" ] || die "missing ${IMAGES}/slots - rebuild with the A/B post-image.sh"

check_target_device "${DEV}"
require_ab_layout "${DEV}"

unmount_all_parts "${DEV}"

MNT="$(mount_boot "${DEV}")"
trap 'umount_boot "${MNT}"' EXIT

ACTIVE="$(read_slot "${MNT}")"
TARGET="$(other_slot "${ACTIVE}")"
TARGET_PART="$(slot_partition "${MNT}" "${TARGET}")"
DATA_PART="$(part_from_map "${MNT}" DATA)"
TARGET_DEV="${DEV}${TARGET_PART}"

[ -b "${TARGET_DEV}" ] || die "${TARGET_DEV} does not exist"

# Refuse to write a rootfs bigger than the slot it has to fit in.
ROOTFS_SIZE=$(stat -c %s "${ROOTFS}")
SLOT_SIZE=$(sudo blockdev --getsize64 "${TARGET_DEV}")
[ "${ROOTFS_SIZE}" -le "${SLOT_SIZE}" ] \
    || die "rootfs ($(numfmt --to=iec "${ROOTFS_SIZE}")) is larger than slot ${TARGET} ($(numfmt --to=iec "${SLOT_SIZE}"))"

# --- Confirm --------------------------------------------------------------

echo "Card:          ${DEV}"
echo "Active slot:   ${ACTIVE}  (keeping it intact as the rollback target)"
echo "Writing slot:  ${TARGET}  -> ${TARGET_DEV}"
echo "New rootfs:    ${ROOTFS}"
echo "               $(numfmt --to=iec "${ROOTFS_SIZE}")  built $(date -r "${ROOTFS}" '+%Y-%m-%d %H:%M')"
echo
echo "/data (${DEV}${DATA_PART}) will NOT be touched."
read -r -p "Type UPGRADE to continue: " reply
[ "${reply}" = "UPGRADE" ] || die "aborted"

# --- Write the inactive slot ----------------------------------------------

# On a card migrated from LoopPad_OS, slot A still holds LoopPad_OS and
# /boot/legacy its boot files (rollback-sdcard.sh --legacy). Writing slot A
# ends that: drop legacy/ first, so it can never boot the old kernel on the
# new rootfs.
if [ "${TARGET}" = "A" ] && sudo test -d "${MNT}/legacy"; then
    echo "Slot A held LoopPad_OS; removing /boot/legacy (no more --legacy rollback)."
    sudo rm -rf "${MNT}/legacy"
    sync
fi

echo "Writing rootfs to slot ${TARGET}..."
sudo dd if="${ROOTFS}" of="${TARGET_DEV}" bs=4M status=progress conv=fsync
sync

echo "Refreshing slot ${TARGET} boot files..."
sudo mkdir -p "${MNT}/slots/${TARGET}"
sudo cp "${IMAGES}/kernel8.img"         "${MNT}/slots/${TARGET}/kernel8.img"
sudo cp "${IMAGES}/bcm2711-rpi-4-b.dtb" "${MNT}/slots/${TARGET}/bcm2711-rpi-4-b.dtb"
sudo rm -rf "${MNT}/slots/${TARGET}/overlays"
sudo cp -r "${IMAGES}/overlays"         "${MNT}/slots/${TARGET}/overlays"
sudo cp "${IMAGES}/slots/${TARGET}/cmdline.txt" "${MNT}/slots/${TARGET}/cmdline.txt"

# config.txt and the firmware blobs are slot-independent.
#
# NOT looppad-board.txt, which config.txt `include`s: that is device state (which
# board this unit is), owned by /etc/init.d/S06boardvariant, and copying the
# build's copy would flip a Pisound back to the CS4270 overlay on every upgrade.
# Staged as config.txt.new: activate_slot puts it in place last.
sudo cp "${IMAGES}/config.txt"  "${MNT}/config.txt.new"
sudo cp "${IMAGES}/start4.elf"  "${MNT}/start4.elf"
sudo cp "${IMAGES}/fixup4.dat"  "${MNT}/fixup4.dat"

echo "Activating slot ${TARGET}..."
activate_slot "${MNT}" "${TARGET}"

umount_boot "${MNT}"
trap - EXIT

echo
echo "Done. Slot ${TARGET} is now active (root=/dev/mmcblk0p${TARGET_PART})."
echo "Slot ${ACTIVE} is untouched - roll back with:  ./rollback-sdcard.sh ${DEV}"
echo
echo "After booting, confirm:"
echo "    cat /proc/cmdline        # root=/dev/mmcblk0p${TARGET_PART}"
echo "    ls /data                 # your data should still be there"

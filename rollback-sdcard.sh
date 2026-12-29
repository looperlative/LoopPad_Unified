#!/bin/bash
# Roll the LoopPad_Jack card back to the other A/B slot.
#
#   ./rollback-sdcard.sh            # /dev/sdf
#   ./rollback-sdcard.sh /dev/sdX
#   ./rollback-sdcard.sh --legacy [/dev/sdX]   # back to LoopPad_OS, see below
#
# No rootfs is written: the previous slot is still sitting on the card intact.
# This only restores that slot's kernel/DTB/overlays/cmdline to the boot root
# and flips slot.txt. /data is never touched.

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
# shellcheck source=lib-sdcard.sh
. "${HERE}/lib-sdcard.sh"

LEGACY=0
if [ "${1:-}" = "--legacy" ]; then
    LEGACY=1
    shift
fi
DEV="${1:-/dev/sdf}"

check_target_device "${DEV}"
require_ab_layout "${DEV}"

unmount_all_parts "${DEV}"

MNT="$(mount_boot "${DEV}")"
trap 'umount_boot "${MNT}"' EXIT

# --- Back to LoopPad_OS ------------------------------------------------------
#
#   ./rollback-sdcard.sh --legacy [/dev/sdX]
#
# For a card upgraded from LoopPad_OS by the USB upgrader. That upgrade left the
# old OS in slot A (p2) and its boot files in /boot/legacy/, and never moved
# /data (p3), so putting the old boot files back boots LoopPad_OS on exactly the
# data it had. The unified OS stays in slot B (p4) and its boot files in
# /boot/slots/B; ./upgrade-sdcard.sh, or the USB stick again, returns to it.
#
# Possible only until the next regular A/B upgrade, which writes slot A.
if [ "${LEGACY}" = 1 ]; then
    [ -f "${MNT}/legacy/config.txt" ] && [ -f "${MNT}/legacy/zImage" ] \
        || die "no LoopPad_OS boot files in /boot/legacy on this card - it was not
upgraded from LoopPad_OS, or slot A has been reused since"
    [ "$(part_from_map "${MNT}" SLOT_A)" = 2 ] && [ "$(part_from_map "${MNT}" DATA)" = 3 ] \
        || die "looppad-parts.txt does not describe a migrated card (want SLOT_A=p2 DATA=p3)"
    sudo blkid -p -u filesystem "${DEV}2" >/dev/null 2>&1 \
        || die "slot A (${DEV}2) has no filesystem - the old OS is gone"

    echo "Card:        ${DEV}"
    echo "Rolling back to LoopPad_OS: boot files from /boot/legacy, root=${DEV}2."
    echo "/data (${DEV}3) is not touched."
    read -r -p "Type ROLLBACK to continue: " reply
    [ "${reply}" = "ROLLBACK" ] || die "aborted"

    # Everything legacy/ holds goes back to the boot root: config.txt (32-bit,
    # no os_prefix), cmdline.txt (root=p2), zImage, the old DTB, overlays and
    # the firmware LoopPad_OS booted with - in an order where the card boots
    # something at every point (same as /usr/bin/looppad-rollback on the device):
    # first config.txt boots slots/B via os_prefix, so the root files are not
    # read; then LoopPad_OS's files into the root; config.txt last.
    sudo rm -f "${MNT}/tryboot.txt"
    if ! sudo grep -q '^os_prefix=slots/B/' "${MNT}/config.txt"; then
        { echo "[all]"; echo "os_prefix=slots/B/"; sudo cat "${MNT}/config.txt"; } \
            | sudo tee "${MNT}/config.txt.new" >/dev/null
        sync
        sudo mv -f "${MNT}/config.txt.new" "${MNT}/config.txt"
        sync
    fi
    for f in "${MNT}"/legacy/*; do
        b=$(basename "${f}")
        case "${b}" in config.txt|overlays) continue ;; esac
        sudo cp -f "${f}" "${MNT}/${b}"
    done
    if [ -d "${MNT}/legacy/overlays" ]; then
        sudo rm -rf "${MNT}/overlays"
        sudo cp -r "${MNT}/legacy/overlays" "${MNT}/overlays"
    fi
    sync
    sudo cp -f "${MNT}/legacy/config.txt" "${MNT}/config.txt.new"
    sync
    sudo mv -f "${MNT}/config.txt.new" "${MNT}/config.txt"
    sync
    umount_boot "${MNT}"
    trap - EXIT
    echo
    echo "Done. The card boots LoopPad_OS. Slot B and /boot/slots/B are kept."
    exit 0
fi

ACTIVE="$(read_slot "${MNT}")"
TARGET="$(other_slot "${ACTIVE}")"
TARGET_PART="$(slot_partition "${MNT}" "${TARGET}")"

[ -d "${MNT}/slots/${TARGET}" ] \
    || die "slot ${TARGET} is not present on this card - nothing to roll back to"

# The rootfs partition itself has to hold a filesystem. A freshly flashed card
# ships slot B EMPTY - genimage leaves that partition as a hole so the release
# download is not carrying a second copy of slot A (see genimage.cfg) - and the
# first upgrade is what fills it. Activating a blank partition would hand the
# kernel a root= it cannot mount, i.e. a card that no longer boots, with no way
# back except a reflash. Refuse instead.
if ! sudo blkid -p -u filesystem "${DEV}${TARGET_PART}" >/dev/null 2>&1; then
    die "slot ${TARGET} (${DEV}${TARGET_PART}) has no filesystem on it.

This card has not been upgraded yet, so there is no previous version to roll
back to - a freshly flashed card ships with only slot ${ACTIVE} populated.
Run ./upgrade-sdcard.sh or ./upgrade-over-ssh.sh once, and slot ${TARGET} becomes
a real fallback."
fi

# --- Show both slots before touching anything -----------------------------

echo "Card:         ${DEV}"
echo "Active slot:  ${ACTIVE}"
echo "Rolling to:   ${TARGET}  (root=/dev/mmcblk0p${TARGET_PART})"
echo
for s in A B; do
    if [ -f "${MNT}/slots/${s}/kernel8.img" ]; then
        printf "  slot %s: kernel8.img %s, %s\n" \
            "${s}" \
            "$(sudo stat -c %s "${MNT}/slots/${s}/kernel8.img" | numfmt --to=iec)" \
            "$(sudo stat -c %y "${MNT}/slots/${s}/kernel8.img" | cut -d. -f1)"
        printf "          %s\n" "$(sudo cat "${MNT}/slots/${s}/cmdline.txt" | tr -d '\n' | cut -c1-90)"
    else
        printf "  slot %s: EMPTY\n" "${s}"
    fi
done
echo
echo "No rootfs will be written; /data is not touched."
read -r -p "Type ROLLBACK to continue: " reply
[ "${reply}" = "ROLLBACK" ] || die "aborted"

# --- Flip ------------------------------------------------------------------

activate_slot "${MNT}" "${TARGET}"

umount_boot "${MNT}"
trap - EXIT

echo
echo "Done. Slot ${TARGET} is now active (root=/dev/mmcblk0p${TARGET_PART})."
echo "Slot ${ACTIVE} is still on the card - run this again to switch back."

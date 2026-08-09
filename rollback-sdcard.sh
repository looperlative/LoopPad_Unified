#!/bin/bash
# Roll the LoopPad_Jack card back to the other A/B slot.
#
#   ./rollback-sdcard.sh            # /dev/sdf
#   ./rollback-sdcard.sh /dev/sdX
#
# No rootfs is written: the previous slot is still sitting on the card intact.
# This only restores that slot's kernel/DTB/overlays/cmdline to the boot root
# and flips slot.txt. /data (p4) is never touched.

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
# shellcheck source=lib-sdcard.sh
. "${HERE}/lib-sdcard.sh"

DEV="${1:-/dev/sdf}"

check_target_device "${DEV}"
require_ab_layout "${DEV}"

unmount_all_parts "${DEV}"

MNT="$(mount_boot "${DEV}")"
trap 'umount_boot "${MNT}"' EXIT

ACTIVE="$(read_slot "${MNT}")"
TARGET="$(other_slot "${ACTIVE}")"
TARGET_PART="$(slot_partition "${TARGET}")"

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

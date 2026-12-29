#!/bin/bash
# Restore a /data backup onto a LoopPad_Jack SD card.
#
#   ./restore-data.sh                          # /dev/sdf <- ~/looppad-data-backup.tar.gz
#   ./restore-data.sh /dev/sdX [backup.tar.gz]
#
# Mounts the data partition (p4, or p3 on a migrated card) on a temporary directory (never /mnt) and
# unpacks the tarball into it. Only the data partition is touched.
#
# Typically run right after ./flash-sdcard.sh, to carry /data across the
# one-time migration to the A/B layout. Restoring /data/dropbear keeps the SSH
# host key stable; restoring /data/.initialized stops S05firstboot re-seeding
# defaults.

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
# shellcheck source=lib-sdcard.sh
. "${HERE}/lib-sdcard.sh"

DEV="${1:-/dev/sdf}"
BACKUP="${2:-${HOME}/looppad-data-backup.tar.gz}"

[ -f "${BACKUP}" ] || die "backup not found: ${BACKUP}"
tar tzf "${BACKUP}" >/dev/null 2>&1 || die "${BACKUP} is not a readable gzip tarball"

check_target_device "${DEV}"
require_ab_layout "${DEV}"

unmount_all_parts "${DEV}"

DATA_PART="$(data_partition "${DEV}")"
MNT="$(mount_part "${DEV}" "${DATA_PART}")"
trap 'umount_data "${MNT}"' EXIT

echo "Card:    ${DEV}  (data partition ${DEV}${DATA_PART})"
echo "Backup:  ${BACKUP}  ($(stat -c %s "${BACKUP}" | numfmt --to=iec))"
echo
echo "Currently on the card:"
sudo ls -A "${MNT}" | sed 's/^/    /' || true
echo
echo "Files from the backup will be unpacked over the top."
read -r -p "Type RESTORE to continue: " reply
[ "${reply}" = "RESTORE" ] || die "aborted"

sudo tar xzf "${BACKUP}" -C "${MNT}"
sync

echo
echo "Restored. ${DEV}${DATA_PART} now contains:"
sudo ls -A "${MNT}" | sed 's/^/    /'

umount_data "${MNT}"
trap - EXIT

echo
echo "Done."

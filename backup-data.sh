#!/bin/bash
# Back up /data from a LoopPad_Jack SD card to a tarball.
#
#   ./backup-data.sh                        # /dev/sdf -> ~/looppad-data-backup.tar.gz
#   ./backup-data.sh /dev/sdX [out.tar.gz]
#
# Mounts the data partition on a temporary directory (never /mnt) and tars it.
# Read-only with respect to the card.
#
# /data can also be grabbed straight off a running device, no card reader:
#   ssh root@<device> 'cd /data && tar cf - .' | gzip > ~/looppad-data-backup.tar.gz
# (busybox tar on the device has no gzip support for creating archives, hence
# compressing on this side.)

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
# shellcheck source=lib-sdcard.sh
. "${HERE}/lib-sdcard.sh"

DEV="${1:-/dev/sdf}"
OUT="${2:-${HOME}/looppad-data-backup.tar.gz}"

check_target_device "${DEV}"
require_ab_layout "${DEV}"

unmount_all_parts "${DEV}"

DATA_PART="$(data_partition "${DEV}")"
MNT="$(mount_part "${DEV}" "${DATA_PART}")"
trap 'umount_data "${MNT}"' EXIT

echo "Backing up ${DEV}${DATA_PART} -> ${OUT}"
sudo tar czf "${OUT}" -C "${MNT}" .
sudo chown "$(id -u):$(id -g)" "${OUT}"

umount_data "${MNT}"
trap - EXIT

echo "Done: ${OUT}  ($(stat -c %s "${OUT}" | numfmt --to=iec))"
tar tzf "${OUT}" | head -15

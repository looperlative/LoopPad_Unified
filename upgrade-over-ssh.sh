#!/bin/bash
# Upgrade a RUNNING LoopPad_Jack device over the network - no card reader.
#
#   ./upgrade-over-ssh.sh root@looppad.local
#
# Writes the new rootfs into whichever A/B slot is NOT currently running,
# installs that slot's kernel/DTB/overlays into /boot/slots/<slot>/, and flips
# the active slot. /data is never touched, and the slot you are currently
# running from is never written.
#
# This is safe to do live precisely because the inactive slot is not mounted.
# The rootfs is streamed straight into dd over the ssh pipe, so no staging space
# is needed on the device, and the write is verified by reading the partition
# back and comparing md5.
#
# LIMITATION: there is no automatic rollback. If the new slot fails to boot you
# cannot ssh in to flip back, and recovery needs a card reader
# (./rollback-sdcard.sh). The previous slot is left completely intact, so that
# recovery is quick - but it is not hands-off. For hands-off rollback the Pi's
# "tryboot" mechanism would be needed.

set -euo pipefail

die() { echo "ERROR: $*" >&2; exit 1; }

HERE="$(cd "$(dirname "$0")" && pwd)"
IMAGES="${HERE}/Buildroot/build/output/images"
ROOTFS="${IMAGES}/rootfs.ext2"

TARGET_HOST="${1:-}"
[ -n "${TARGET_HOST}" ] || die "usage: $0 <user@host>    e.g. $0 root@looppad.local"

SSH_OPTS="-o BatchMode=yes -o ConnectTimeout=10"
# -n is essential: without it ssh swallows this script's stdin, which eats the
# confirmation keystrokes (and, when input is piped, makes `read` hit EOF and
# abort the script under `set -e`). SSH_PIPE is the variant for the calls that
# deliberately feed data in.
SSH="ssh -n ${SSH_OPTS} ${TARGET_HOST}"
SSH_PIPE="ssh ${SSH_OPTS} ${TARGET_HOST}"

# Prompt + read that works whether stdin is a terminal or a pipe. `read -p`
# suppresses its prompt on a non-tty, so print it explicitly.
confirm() {
    local want="$1" reply
    printf 'Type %s to continue: ' "${want}"
    read -r reply || reply=""
    echo
    [ "${reply}" = "${want}" ] || die "aborted"
}

# --- Local artifacts -------------------------------------------------------

[ -f "${ROOTFS}" ] || die "rootfs not found: ${ROOTFS}
Build it first: cd Buildroot/build/buildroot && env -u LD_LIBRARY_PATH make O=../output"
for f in kernel8.img bcm2711-rpi-4-b.dtb config.txt; do
    [ -e "${IMAGES}/${f}" ] || die "missing build artifact: ${IMAGES}/${f}"
done
[ -d "${IMAGES}/slots" ]    || die "missing ${IMAGES}/slots - rebuild with the A/B post-image.sh"
[ -d "${IMAGES}/overlays" ] || die "missing ${IMAGES}/overlays"

# --- Probe the device ------------------------------------------------------

echo "Probing ${TARGET_HOST}..."
probe=$(${SSH} '
    root=$(grep -o "root=[^ ]*" /proc/cmdline | cut -d= -f2)
    slot=$(cat /boot/slot.txt 2>/dev/null | tr -d "[:space:]")
    echo "ROOTDEV=${root}"
    echo "SLOT=${slot}"
    # Partition map: p3 or p4 is slot B depending on the layout. Older images
    # have no looppad-parts and always use the freshly flashed layout.
    if command -v looppad-parts >/dev/null 2>&1; then
        echo "SLOTA_DEV=$(looppad-parts SLOT_A)"
        echo "SLOTB_DEV=$(looppad-parts SLOT_B)"
    else
        echo "SLOTA_DEV=/dev/mmcblk0p2"
        echo "SLOTB_DEV=/dev/mmcblk0p3"
    fi
    for p in 2 3 4; do
        if mount | grep -q "^/dev/mmcblk0p${p} "; then echo "MOUNTED${p}=yes"; else echo "MOUNTED${p}=no"; fi
        echo "SIZE${p}=$(( $(cat /sys/class/block/mmcblk0p${p}/size) * 512 ))"
    done
') || die "cannot reach ${TARGET_HOST}"

eval "$(echo "${probe}" | grep -E '^(ROOTDEV|SLOT|SLOT[AB]_DEV|MOUNTED[234]|SIZE[234])=/?[A-Za-z0-9/]*$')"

case "${SLOT:-}" in
    A|B) ;;
    *) die "device reports slot '${SLOT:-}' - it is not running an A/B image" ;;
esac

# Cross-check slot.txt against what the kernel actually booted. If these
# disagree, something is inconsistent and guessing could overwrite the live fs.
case "${SLOTA_DEV:-}:${SLOTB_DEV:-}" in
    /dev/mmcblk0p[234]:/dev/mmcblk0p[234]) ;;
    *) die "device reports an unusable partition map (A=${SLOTA_DEV:-?} B=${SLOTB_DEV:-?})" ;;
esac
if [ "${SLOT}" = "A" ]; then LIVE_DEV="${SLOTA_DEV}"; else LIVE_DEV="${SLOTB_DEV}"; fi
[ "${ROOTDEV}" = "${LIVE_DEV}" ] || die "slot.txt says ${SLOT} (${LIVE_DEV}) but the kernel booted ${ROOTDEV}.
Refusing to guess which slot is live."

if [ "${SLOT}" = "A" ]; then
    TARGET_SLOT=B; TARGET_DEV="${SLOTB_DEV}"
else
    TARGET_SLOT=A; TARGET_DEV="${SLOTA_DEV}"
fi
TARGET_PART="${TARGET_DEV#/dev/mmcblk0p}"

# Hard safety interlocks.
[ "${TARGET_DEV}" != "${ROOTDEV}" ] || die "target ${TARGET_DEV} is the running rootfs. Refusing."
eval "tgt_mounted=\${MOUNTED${TARGET_PART}}"
[ "${tgt_mounted}" = "no" ] || die "${TARGET_DEV} is mounted on the device. Refusing to write it."

eval "TARGET_SIZE=\${SIZE${TARGET_PART}}"
ROOTFS_SIZE=$(stat -c %s "${ROOTFS}")
[ "${ROOTFS_SIZE}" -le "${TARGET_SIZE}" ] \
    || die "rootfs ($(numfmt --to=iec "${ROOTFS_SIZE}")) exceeds slot ${TARGET_SLOT} ($(numfmt --to=iec "${TARGET_SIZE}"))"

# --- Confirm ---------------------------------------------------------------

echo
echo "Device:       ${TARGET_HOST}"
echo "Running slot: ${SLOT}  (${ROOTDEV})  - will NOT be touched"
echo "Target slot:  ${TARGET_SLOT}  (${TARGET_DEV}, $(numfmt --to=iec "${TARGET_SIZE}"))"
echo "New rootfs:   $(numfmt --to=iec "${ROOTFS_SIZE}")  built $(date -r "${ROOTFS}" '+%Y-%m-%d %H:%M')"
echo
echo "/data is not touched. No automatic rollback: if slot ${TARGET_SLOT} fails to"
echo "boot, recovery needs a card reader (./rollback-sdcard.sh)."
confirm UPGRADE

# --- Stream the rootfs into the inactive slot ------------------------------

echo
# On a card migrated from LoopPad_OS, slot A still holds LoopPad_OS and
# /boot/legacy its boot files (rollback-sdcard.sh --legacy). Writing slot A
# ends that: drop legacy/ first, so it can never boot the old kernel on the
# new rootfs.
if [ "${TARGET_SLOT}" = "A" ]; then
    ${SSH} "[ -d /boot/legacy ] || exit 0
            mount -o remount,rw /boot && rm -rf /boot/legacy && sync
            mount -o remount,ro /boot
            echo 'Slot A held LoopPad_OS; removed /boot/legacy (no more --legacy rollback).'" \
        || die "could not remove /boot/legacy"
fi

echo "Writing rootfs to slot ${TARGET_SLOT} (${TARGET_DEV})..."
LOCAL_MD5=$(md5sum "${ROOTFS}" | cut -d' ' -f1)

# SSH_PIPE (no -n): the rootfs is streamed in on stdin.
# shellcheck disable=SC2086
${SSH_PIPE} "dd of=${TARGET_DEV} bs=1M conv=fsync 2>/dev/null; sync" < "${ROOTFS}" \
    || die "write failed"

echo "Verifying (reading ${TARGET_DEV} back)..."
REMOTE_MD5=$(${SSH} "dd if=${TARGET_DEV} bs=1M count=$((ROOTFS_SIZE / 1048576)) 2>/dev/null | md5sum | cut -d' ' -f1")

[ "${LOCAL_MD5}" = "${REMOTE_MD5}" ] \
    || die "verification FAILED: local ${LOCAL_MD5} != device ${REMOTE_MD5}
Slot ${TARGET_SLOT} is now corrupt, but slot ${SLOT} is untouched and still active,
so the device will keep booting normally. Re-run to retry."
echo "Verified: md5 ${LOCAL_MD5}"

# --- Install the slot's boot files and activate ----------------------------

echo "Installing slot ${TARGET_SLOT} boot files..."
# SSH_PIPE (no -n): the overlays tarball is streamed in on stdin.
tar cf - -C "${IMAGES}" overlays \
    | ${SSH_PIPE} "
        set -e
        mount -o remount,rw /boot
        mkdir -p /boot/slots/${TARGET_SLOT}
        rm -rf /boot/slots/${TARGET_SLOT}/overlays
        tar xf - -C /boot/slots/${TARGET_SLOT}
    " || die "failed to install overlays"

${SSH} "mount -o remount,rw /boot" >/dev/null 2>&1 || true
scp -q -O "${IMAGES}/kernel8.img"                    "${TARGET_HOST}:/boot/slots/${TARGET_SLOT}/kernel8.img"
scp -q -O "${IMAGES}/bcm2711-rpi-4-b.dtb"            "${TARGET_HOST}:/boot/slots/${TARGET_SLOT}/bcm2711-rpi-4-b.dtb"
scp -q -O "${IMAGES}/slots/${TARGET_SLOT}/cmdline.txt" "${TARGET_HOST}:/boot/slots/${TARGET_SLOT}/cmdline.txt"
# NOT looppad-board.txt, which config.txt `include`s: that is device state (which
# board this unit is), owned by /etc/init.d/S06boardvariant. Copying the build's
# copy would flip every Pisound back to the CS4270 overlay on each upgrade and
# cost it a detect-and-reboot cycle. Same reasoning as slot.txt.
# Staged as config.txt.new and renamed into place LAST, after the slot's files
# are in the boot root: until then the old config.txt boots the old slot. (On a
# card migrated from LoopPad_OS it boots slots/B/ via os_prefix, which the new
# config.txt does not have.)
scp -q -O "${IMAGES}/config.txt"                     "${TARGET_HOST}:/boot/config.txt.new"

echo "Activating slot ${TARGET_SLOT}..."
${SSH} "
    set -e
    # Root partition from the device's own map, and pusa mode's kernel
    # arguments carried over so the switch does not cost an extra reboot.
    sed -i 's|root=/dev/mmcblk0p[0-9]*|root=${TARGET_DEV}|' /boot/slots/${TARGET_SLOT}/cmdline.txt
    if grep -q 'isolcpus=3' /proc/cmdline && ! grep -q 'isolcpus=3' /boot/slots/${TARGET_SLOT}/cmdline.txt; then
        sed -i '1s|[[:space:]]*\$| isolcpus=3 nohz_full=3 rcu_nocbs=3|' /boot/slots/${TARGET_SLOT}/cmdline.txt
    fi
    cp /boot/slots/${TARGET_SLOT}/kernel8.img         /boot/kernel8.img
    cp /boot/slots/${TARGET_SLOT}/bcm2711-rpi-4-b.dtb /boot/bcm2711-rpi-4-b.dtb
    rm -rf /boot/overlays
    cp -r /boot/slots/${TARGET_SLOT}/overlays         /boot/overlays
    cp /boot/slots/${TARGET_SLOT}/cmdline.txt         /boot/cmdline.txt
    sync
    mv -f /boot/config.txt.new /boot/config.txt
    sync
    echo ${TARGET_SLOT} > /boot/slot.txt
    sync
    mount -o remount,ro /boot
" || die "activation failed - slot ${SLOT} is still active, device still boots"

echo
echo "Done. Slot ${TARGET_SLOT} is active on next boot (root=${TARGET_DEV})."
echo "Slot ${SLOT} is untouched."
echo
printf 'Reboot %s now? [y/N] ' "${TARGET_HOST}"
read -r r || r=""
echo
if [ "${r}" = "y" ] || [ "${r}" = "Y" ]; then
    ${SSH} reboot 2>/dev/null || true
    echo "Rebooting. Verify after it returns:"
    echo "    ssh ${TARGET_HOST} 'cat /proc/cmdline; cat /boot/slot.txt; aplay -l'"
else
    echo "Not rebooting. The new slot takes effect on the next boot."
fi

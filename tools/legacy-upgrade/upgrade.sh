#!/bin/sh
# upgrade.sh - LoopPad_OS -> unified LoopPad OS, run ON THE OLD OS by lpupgrade
# (stage 1), after lpupgrade has checked every file in looppad-upgrade/ on the
# stick against the signed manifest and copied all but the rootfs to /tmp.
#
# Environment from lpupgrade:
#   LPU_DIR          looppad-upgrade/ on the stick: rootfs.ext2.gz, upgrade.log,
#                    the backup
#   LPU_RUN          the checked /tmp copy of the rest: this script, boot.tar,
#                    the manifest. Runs from RAM so pulling the stick cannot kill
#                    it before it has undone what it did.
#   LPU_SELF         a /tmp copy of lpupgrade: LEDs, MBR, raw writes
#   LPU_RESTORE_BIN  LoopPad_OS's pusalp1 (lpupgrade carries one), for restore
#   LPU_STATE        lpupgrade's state file on /data
#   LPU_LEDS_OK      1 if the pad LEDs work
#
# Exit status (read by lpupgrade):
#   0      staged; reboot "0 tryboot" into the new OS on probation
#   1..14  failed at that step (the pad that blinks red); undone, LoopPad_OS intact
#
# NOTHING IS WRITTEN UNTIL EVERY CHECK THAT CAN BE MADE HAS PASSED (step 4), and
# the owner can always get back without a PC: a failure here is undone and
# shown in red, a failed first boot of the new OS falls back by itself.
#
# WHAT CHANGES ON THE CARD. Nothing that LoopPad_OS boots from, until the very
# last moment, and even then only for one boot:
#
#   p1 boot   gains slots/B/ (new kernel, DTB, overlays, firmware, cmdline),
#             legacy/ (a copy of LoopPad_OS's own boot files),
#             config-unified.txt, tryboot.txt, looppad-parts.txt,
#             looppad-board.txt. config.txt, cmdline.txt, zImage, the DTB and
#             overlays/ that LoopPad_OS boots from are NOT touched here.
#   p2        LoopPad_OS's rootfs: untouched; becomes slot A.
#   p3 /data  untouched except for a few marker files; stays /data.
#   p4        NEW: an MBR entry over the 512 MB LoopPad_OS's pusalp1 left free at
#             the end of the card, holding the new rootfs (slot B). LoopPad_OS
#             never looks at a 4th partition.
#
# Then "reboot 0 tryboot" makes the firmware read tryboot.txt (the new
# config.txt plus os_prefix=slots/B/) for ONE boot. The new OS commits it only
# once its pusalp1 has been running for a while (S04migrate, looppad-commit),
# by replacing config.txt with that same content: one file, nothing else in
# the boot root changes, so a power cut at any moment boots one OS or the
# other. If that boot fails - a panic (panic=10), a hang (the watchdog), an app
# that never comes up (looppad-commit gives up and reboots) - the firmware reads
# config.txt again and LoopPad_OS comes back, with its app.

set -u

DISK=/dev/mmcblk0
SLOT_SECTORS=1048576            # 512 MiB, the slot size of the A/B layout
PUSA_ARGS="isolcpus=3 nohz_full=3 rcu_nocbs=3"
PUSA_LINE="# pusa mode: no audio overlay, pusalp1 drives I2S directly"

LPU_RUN="${LPU_RUN:-${LPU_DIR}}"
LOG="${LPU_DIR}/../upgrade.log"
DATALOG=/data/log/upgrade.log
STEP=4
ADDED_P4=0
STAGED_BOOT=0

# On the stick for whoever reads it next, and on /data in case the stick is gone.
log() {
    echo "upgrade.sh: $*"
    echo "$(date '+%F %T') $*" >> "${LOG}" 2>/dev/null
    echo "$(date '+%F %T') $*" >> "${DATALOG}" 2>/dev/null
}

led() { "${LPU_SELF}" led "$@" >/dev/null 2>&1; }

step() {
    STEP=$1
    shift
    led step "${STEP}"
    log "step ${STEP}: $*"
}

# Undo, in reverse, whatever this run did, then exit with the step number.
fail() {
    log "FAILED at step ${STEP}: $*"
    led danger off
    if [ "${STAGED_BOOT}" = 1 ] && mount -o remount,rw /boot 2>/dev/null; then
        rm -f /boot/tryboot.txt /boot/config-unified.txt /boot/looppad-parts.txt
        rm -rf /boot/slots/B
        sync
        mount -o remount,ro /boot 2>/dev/null
    fi
    if [ "${ADDED_P4}" = 1 ]; then
        "${LPU_SELF}" mbr del4 "${DISK}" && log "removed MBR entry 4 again"
    fi
    rm -f /data/.legacy-looppad-os
    sync
    exit "${STEP}"
}

manifest_value() {      # manifest_value KEY -> rest of the line
    sed -n "s/^$1 //p" "${LPU_RUN}/manifest.txt" | head -n1
}

log "======== upgrade started: $(manifest_value VERSION)"

# --- 4: preflight ----------------------------------------------------------
step 4 "checking this device"
mkdir -p /data/log 2>/dev/null

# Feedback is the pads: without them the owner would not know what happens.
[ "${LPU_LEDS_OK:-0}" = 1 ] || fail "the pad LEDs did not start"

# The way back has to exist before anything is changed.
[ -x "${LPU_RESTORE_BIN}" ] || fail "no LoopPad_OS app to restore"

# Everything below uses these; a missing applet must stop us here, not half way.
for a in zcat gzip gunzip tar sed awk df du cut head tr cat cp mv rm mkdir \
         mount sync date grep; do
    command -v "${a}" >/dev/null 2>&1 || fail "this LoopPad_OS has no ${a}"
done

grep -q "Raspberry Pi 4" /proc/device-tree/model 2>/dev/null \
    || fail "not a Raspberry Pi 4 ($(tr -d '\0' < /proc/device-tree/model 2>/dev/null))"

grep -q "^/dev/mmcblk0p3 /data " /proc/mounts || fail "/data is not mmcblk0p3 - not a LoopPad_OS card"
grep -q "^/dev/mmcblk0p2 / " /proc/mounts || grep -q "root=/dev/mmcblk0p2" /proc/cmdline \
    || fail "not running LoopPad_OS from mmcblk0p2"
[ -d /data/LP1 ] || fail "/data/LP1 is missing"
[ -f /data/LP1/.lp1.dat ] || log "note: no licence file /data/LP1/.lp1.dat (unlicensed unit)"

ROOTFS_LINE=$(manifest_value ROOTFS)            # "<sha256> <bytes>"
ROOTFS_SHA=${ROOTFS_LINE%% *}
ROOTFS_BYTES=${ROOTFS_LINE##* }
case "${ROOTFS_BYTES}" in ''|*[!0-9]*) fail "manifest has no ROOTFS line" ;; esac
[ "${ROOTFS_BYTES}" -le $((SLOT_SECTORS * 512)) ] || fail "new rootfs does not fit a 512 MB slot"

DISK_SECTORS=$(cat /sys/block/mmcblk0/size)
TAIL_START=$((DISK_SECTORS - SLOT_SECTORS))

# Read the partition table: "N TYPE START SECTORS".
MBR=$("${LPU_SELF}" mbr show "${DISK}") || fail "cannot read the partition table"
P3_START=$(echo "${MBR}" | awk '$1==3 {print $3}')
P3_SIZE=$(echo "${MBR}" | awk '$1==3 {print $4}')
P4_TYPE=$(echo "${MBR}" | awk '$1==4 {print $2}')
P4_START=$(echo "${MBR}" | awk '$1==4 {print $3}')
P4_SIZE=$(echo "${MBR}" | awk '$1==4 {print $4}')
P3_END=$((P3_START + P3_SIZE))
log "disk ${DISK_SECTORS} sectors; p3 ${P3_START}+${P3_SIZE}; p4 type ${P4_TYPE}; slot B at ${TAIL_START}"

if [ "${P4_TYPE}" != "00" ]; then
    # Only acceptable if it is exactly our slot B from an earlier run (an
    # earlier attempt, or a card rolled back with rollback-sdcard.sh --legacy).
    if [ "${P4_START}" = "${TAIL_START}" ] && [ "${P4_SIZE}" = "${SLOT_SECTORS}" ]; then
        log "entry 4 is already slot B from an earlier run; reusing it"
    else
        fail "partition 4 already exists and is not ours"
    fi
else
    [ "${P3_END}" -le "${TAIL_START}" ] \
        || fail "no room for slot B: /data ends at ${P3_END}, slot B needs ${TAIL_START}..${DISK_SECTORS}"
fi

# Room on the boot partition: slots/B + legacy/ copies, plus margin.
BOOT_FREE_K=$(df -k /boot | awk 'NR==2 {print $4}')
NEED_K=$(( $(du -sk "${LPU_RUN}/boot.tar" | cut -f1) + $(du -sk /boot | cut -f1) / 2 + 16384 ))
[ "${BOOT_FREE_K:-0}" -ge "${NEED_K}" ] || fail "boot partition too full (${BOOT_FREE_K} KB free, need ${NEED_K})"

# The automatic way back from a failed first boot. Without it the switch would
# be for good on the first try, and undoing it would need a PC: refuse.
[ -e /proc/device-tree/chosen/bootloader/tryboot ] \
    || fail "this LP1's bootloader is too old to try the new OS safely (no tryboot)"
log "firmware supports tryboot: the first boot of the new OS is on probation"

# The 512 MB the new system goes into must read back cleanly before it is
# trusted with it (a card with bad sectors there fails here, untouched).
"${LPU_SELF}" sha-at "${DISK}" "${TAIL_START}" $((SLOT_SECTORS * 512)) >/dev/null 2>&1 \
    || fail "the end of the SD card cannot be read"
log "end of the card reads cleanly"

# --- 5: backup to the stick ------------------------------------------------
step 5 "backing up /data to the USB stick"
CID=$(cut -c1-12 /sys/block/mmcblk0/device/cid 2>/dev/null)
HOST=$(cat /data/config/hostname 2>/dev/null || hostname)
BK="${LPU_DIR}/../looppad-backup-${HOST:-looppad}-${CID:-card}.tgz"
STICK_FREE_K=$(df -k "${LPU_DIR}" | awk 'NR==2 {print $4}')
cd /data || fail "cannot cd /data"
# Everything except the sessions. The current tracks (LP1/track*.dat, at most
# 1 GB together) are kept. LP1/sess<N>/ (archived track audio) and LP1/save/
# (saved audio) are expendable, and together they can run to gigabytes: no one
# file comes near 4 GB, but the backup is ONE .tgz, which would pass FAT32's
# 4 GB file limit, and take a long wait with only the pads to watch. Sessions
# stay where they are on /data either way; this is only the copy on the stick.
# Top-level names rather than tar --exclude, which LoopPad_OS's busybox tar
# may not have.
set --
for f in LP1/* LP1/.[!.]* config dropbear; do
    [ -e "${f}" ] || continue
    case "${f}" in
        LP1/sess[0-9]*|LP1/save) continue ;;
    esac
    set -- "$@" "${f}"
done
DATA_K=$(du -sk "$@" 2>/dev/null | awk '{s+=$1} END {print s+0}')
if [ "${STICK_FREE_K:-0}" -gt $((DATA_K + 65536)) ]; then
    # No "tar z": LoopPad_OS's busybox tar is built without it.
    { tar cf - "$@" | gzip -c > "${BK}.tmp"; } 2>>"${LOG}" || fail "backup failed"
    log "backup (without sessions): ${BK}"
else
    # Not even room for that: keep what cannot be recreated by playing.
    log "USB stick too small for a backup (${STICK_FREE_K} KB free, ${DATA_K} KB needed);" \
        "backing up settings and the licence only"
    set --
    for f in LP1/.lp1.dat LP1/lp1-config.json LP1/effects-config.json LP1/.lp1.config.1 \
             LP1/patterns.json LP1/patterns.dat LP1/pusalp1_version.txt config dropbear; do
        [ -e "${f}" ] && set -- "$@" "${f}"
    done
    { tar cf - "$@" | gzip -c > "${BK}.tmp"; } 2>>"${LOG}" || fail "backup failed"
fi
gunzip -c "${BK}.tmp" | tar tf - >/dev/null 2>&1 || fail "backup on the stick does not read back"
mv -f "${BK}.tmp" "${BK}"
sync
cd / || true

# Nothing must grow /data into slot B from now on, whatever pusalp1 runs.
[ -f /data/.grown ] || echo "reserved for slot B" > /data/.grown
sync

# --- 6..9: write slot B ------------------------------------------------------
led danger on
step 6 "writing the new system to the end of the card"
OUT=$(zcat "${LPU_DIR}/rootfs.ext2.gz" | "${LPU_SELF}" write-at "${DISK}" "${TAIL_START}" \
        "${ROOTFS_BYTES}" 6 8) || fail "writing the new rootfs failed"
[ "${OUT}" = "${ROOTFS_SHA} ${ROOTFS_BYTES}" ] \
    || fail "decompressed rootfs does not match the manifest (${OUT})"

step 9 "reading it back"
OUT=$("${LPU_SELF}" sha-at "${DISK}" "${TAIL_START}" "${ROOTFS_BYTES}") \
    || fail "reading the new rootfs back failed"
[ "${OUT}" = "${ROOTFS_SHA} ${ROOTFS_BYTES}" ] \
    || fail "the card did not store the new rootfs correctly (${OUT})"

# --- 10: partition entry -----------------------------------------------------
step 10 "adding the slot B partition"
if [ "${P4_TYPE}" = "00" ]; then
    "${LPU_SELF}" mbr add4 "${DISK}" "${TAIL_START}" "${SLOT_SECTORS}" \
        || fail "could not add partition 4"
    ADDED_P4=1
fi

# --- 11: boot files ----------------------------------------------------------
step 11 "installing the new boot files"
mount -o remount,rw /boot || fail "cannot write the boot partition"
STAGED_BOOT=1

# LoopPad_OS's own boot files, for rollback-sdcard.sh --legacy. Only the
# first time: on a re-run /boot/legacy is already the real LoopPad_OS set.
if [ ! -f /boot/legacy/config.txt ]; then
    rm -rf /boot/legacy.tmp
    mkdir -p /boot/legacy.tmp || fail "cannot create /boot/legacy"
    for f in config.txt cmdline.txt zImage bcm2711-rpi-4-b.dtb start4.elf fixup4.dat; do
        [ -f "/boot/${f}" ] && { cp "/boot/${f}" "/boot/legacy.tmp/${f}" || fail "backing up /boot/${f}"; }
    done
    [ -d /boot/overlays ] && { cp -r /boot/overlays /boot/legacy.tmp/overlays || fail "backing up overlays"; }
    mv /boot/legacy.tmp /boot/legacy || fail "cannot create /boot/legacy"
    sync
fi

rm -rf /boot/slots/B
mkdir -p /boot/slots/B || fail "cannot create /boot/slots/B"
tar xf "${LPU_RUN}/boot.tar" -C /boot/slots/B || fail "unpacking the boot files failed"
for f in kernel8.img bcm2711-rpi-4-b.dtb cmdline.txt config.txt start4.elf fixup4.dat; do
    [ -f "/boot/slots/B/${f}" ] || fail "boot.tar has no ${f}"
done
[ -d /boot/slots/B/overlays ] || fail "boot.tar has no overlays/"
# Which release this slot holds, for looppad-upgrade on the new OS: the same
# stick, left in or plugged in again, then does nothing.
{
    echo "VERSION $(manifest_value VERSION)"
    echo "ROOTFS ${ROOTFS_SHA} ${ROOTFS_BYTES}"
} > /boot/slots/B/release.txt || fail "cannot write release.txt"

# cmdline: root on p4, pusa mode's kernel arguments (the ones LoopPad_OS
# booted with) so S06boardvariant has nothing to change, and panic=10: a kernel
# that panics on the first boot reboots by itself - and with tryboot spent,
# that reboot is LoopPad_OS. Without it a panic waits for the power switch.
sed -i -e "s|root=/dev/mmcblk0p[0-9]*|root=/dev/mmcblk0p4|" \
       -e "s| panic=[0-9]*||g" \
       -e "1s|[[:space:]]*\$| ${PUSA_ARGS} panic=10|" /boot/slots/B/cmdline.txt \
    || fail "cannot write cmdline.txt"

mv -f /boot/slots/B/config.txt /boot/config-unified.txt || fail "cannot stage config.txt"
{
    echo "DATA=/dev/mmcblk0p3"
    echo "SLOT_A=/dev/mmcblk0p2"
    echo "SLOT_B=/dev/mmcblk0p4"
} > /boot/looppad-parts.txt || fail "cannot write looppad-parts.txt"
echo "${PUSA_LINE}" > /boot/looppad-board.txt || fail "cannot write looppad-board.txt"
sync

# --- 12: /data ---------------------------------------------------------------
step 12 "preparing /data"
mkdir -p /data/config
echo pusa > /data/config/looppad_mode || fail "cannot write /data/config/looppad_mode"
# LoopPad_OS's app goes back to where LoopPad_OS runs it from, now rather than
# at the end: a rollback (or a failed first boot) must find a working app, and
# the new OS ignores this 32-bit binary anyway (S90pusalp1).
cp -f "${LPU_RESTORE_BIN}" /data/bin/pusalp1.tmp && chmod 755 /data/bin/pusalp1.tmp && \
    mv -f /data/bin/pusalp1.tmp /data/bin/pusalp1 || fail "cannot reinstall LoopPad_OS's app"
date > /data/.legacy-looppad-os || fail "cannot write the migration marker"
sync

# --- 13: arm the switch ------------------------------------------------------
step 13 "arming the switch"
# tryboot.txt = the new config.txt, with everything the kernel needs taken
# from slots/B. Firmware (start4.elf) stays LoopPad_OS's, now and after the
# commit: it is what proved it can boot this. looppad-commit makes this very
# content config.txt once the new OS has shown it works.
{
    echo "# The unified LoopPad OS, booted from slots/B/. Written by the LoopPad_OS"
    echo "# USB upgrader: the firmware reads this file for one boot (tryboot), and"
    echo "# the new OS makes it config.txt once that boot has worked."
    echo "[all]"
    echo "os_prefix=slots/B/"
    cat /boot/config-unified.txt
} > /boot/tryboot.txt.new && mv -f /boot/tryboot.txt.new /boot/tryboot.txt \
    || fail "cannot write tryboot.txt"
sync
mount -o remount,ro /boot
led danger off
log "staged; rebooting into the new OS on probation (tryboot)"
exit 0

# Shared helpers for flash-sdcard.sh / upgrade-sdcard.sh / rollback-sdcard.sh.
# Sourced, not executed.

die() { echo "ERROR: $*" >&2; exit 1; }

# Refuse anything that is not a whole disk we are allowed to touch.
check_target_device() {
    local dev="$1"

    [ -b "${dev}" ] || die "${dev} is not a block device (is the card plugged in?)"

    [ "$(lsblk -ndo TYPE "${dev}")" = "disk" ] \
        || die "${dev} is not a whole disk. Use e.g. /dev/sdf, not /dev/sdf1."

    local root_src root_disk
    root_src="$(findmnt -no SOURCE / || true)"
    root_disk="$(lsblk -ndo PKNAME "${root_src}" 2>/dev/null || true)"
    [ -n "${root_disk}" ] && [ "/dev/${root_disk}" = "${dev}" ] \
        && die "${dev} is the disk holding /. Refusing."

    return 0
}

# Unmount anything the desktop auto-mounted, or we would write under a live fs.
unmount_all_parts() {
    local dev="$1" part
    for part in $(lsblk -nlo NAME "${dev}" | tail -n +2); do
        if findmnt -no TARGET "/dev/${part}" >/dev/null 2>&1; then
            echo "Unmounting /dev/${part}..."
            sudo umount "/dev/${part}"
        fi
    done
}

# Confirm the card carries the 4-partition A/B layout this tooling expects.
require_ab_layout() {
    local dev="$1" nparts
    nparts=$(lsblk -nlo NAME "${dev}" | tail -n +2 | wc -l)
    if [ "${nparts}" -ne 4 ]; then
        die "${dev} has ${nparts} partitions, expected 4 (boot, rootfsA, rootfsB, data).
This card predates the A/B layout. Do a one-time full flash with
./flash-sdcard.sh (this WIPES /data - back it up first; see README.md)."
    fi
}

# Mount a partition read-write on a fresh temp dir; echoes the mountpoint.
# Always a mktemp dir - never /mnt, which is commonly in use on dev machines.
mount_part() {
    local dev="$1" part="$2" mnt
    mnt=$(mktemp -d)
    sudo mount "${dev}${part}" "${mnt}" || die "cannot mount ${dev}${part}"
    echo "${mnt}"
}

umount_part() {
    local mnt="$1"
    [ -n "${mnt}" ] || return 0
    sync
    sudo umount "${mnt}" 2>/dev/null || true
    rmdir "${mnt}" 2>/dev/null || true
}

# Boot partition is p1 on this layout.
mount_boot()  { mount_part "$1" 1; }
umount_boot() { umount_part "$1"; }

# --- Partition map ----------------------------------------------------------
#
# Two 4-partition layouts carry this OS:
#
#   freshly flashed   p1 boot  p2 slot A  p3 slot B  p4 data
#   migrated from     p1 boot  p2 slot A  p3 data    p4 slot B
#   LoopPad_OS
#
# A migrated card says so in looppad-parts.txt on its boot partition (written
# by the USB upgrader, tools/legacy-upgrade/). No file = freshly flashed.
# Same parsing rules as /usr/bin/looppad-parts on the device.

# part_from_map <boot mnt> DATA|SLOT_A|SLOT_B -> partition NUMBER
part_from_map() {
    local mnt="$1" key="$2" v
    v=$(sudo sed -n "s|^${key}=/dev/mmcblk0p\([1-4]\)[[:space:]]*\$|\1|p" \
            "${mnt}/looppad-parts.txt" 2>/dev/null | tr -d '\r' | head -n1)
    if [ -z "${v}" ]; then
        case "${key}" in
            DATA)   v=4 ;;
            SLOT_A) v=2 ;;
            SLOT_B) v=3 ;;
        esac
    fi
    echo "${v}"
}

# Data partition number, read from the card's own boot partition.
data_partition() {
    local dev="$1" bmnt n
    bmnt="$(mount_boot "${dev}")"
    n="$(part_from_map "${bmnt}" DATA)"
    umount_boot "${bmnt}"
    echo "${n}"
}

mount_data()  { mount_part "$1" "$(data_partition "$1")"; }
umount_data() { umount_part "$1"; }

# Active slot letter, read from slot.txt on a mounted boot partition.
read_slot() {
    local mnt="$1" slot
    slot=$(sudo cat "${mnt}/slot.txt" 2>/dev/null | tr -d '[:space:]')
    case "${slot}" in
        A|B) echo "${slot}" ;;
        *)   die "slot.txt on the card is missing or invalid ('${slot}').
The card may not have been written by this tooling." ;;
    esac
}

other_slot() { [ "$1" = "A" ] && echo B || echo A; }

# slot_partition <boot mnt> <slot> -> partition number. A=2 on both layouts;
# B=3 on a freshly flashed card, 4 on one migrated from LoopPad_OS.
slot_partition() { part_from_map "$1" "SLOT_$2"; }

# Point a cmdline.txt at the right root partition and carry pusa mode's kernel
# arguments over from the running cmdline, so the slot switch does not cost an
# extra reboot while S06boardvariant puts them back.
#   fix_cmdline <file> <partition number> <boot mnt>
fix_cmdline() {
    local f="$1" part="$2" mnt="$3"
    sudo sed -i "s|root=/dev/mmcblk0p[0-9]*|root=/dev/mmcblk0p${part}|" "${f}"
    if sudo grep -q 'isolcpus=3' "${mnt}/cmdline.txt" 2>/dev/null && \
       ! sudo grep -q 'isolcpus=3' "${f}"; then
        sudo sed -i '1s|[[:space:]]*$| isolcpus=3 nohz_full=3 rcu_nocbs=3|' "${f}"
    fi
}

# Copy a slot's kernel/DTB/overlays/cmdline into the boot root, making it active.
#
# Deliberately NOT looppad-board.txt: which audio overlay this unit uses is a
# property of the board it is plugged into, not of the slot, and a rollback must
# not change which board you are on. It is owned by /etc/init.d/S06boardvariant.
activate_slot() {
    local mnt="$1" slot="$2"
    local src="${mnt}/slots/${slot}"

    [ -d "${src}" ] || die "slot ${slot} is missing from the card (${src})"
    [ -f "${src}/cmdline.txt" ] || die "slot ${slot} has no cmdline.txt"

    fix_cmdline "${src}/cmdline.txt" "$(slot_partition "${mnt}" "${slot}")" "${mnt}"

    sudo cp "${src}/kernel8.img"         "${mnt}/kernel8.img"
    sudo cp "${src}/bcm2711-rpi-4-b.dtb" "${mnt}/bcm2711-rpi-4-b.dtb"
    sudo rm -rf "${mnt}/overlays"
    sudo cp -r "${src}/overlays"         "${mnt}/overlays"
    sudo cp "${src}/cmdline.txt"         "${mnt}/cmdline.txt"
    sync

    # config.txt last, by rename, so a power cut leaves the old one or the new
    # one. A caller with a new config.txt stages it as config.txt.new. A card
    # migrated from LoopPad_OS booted slot B through os_prefix=slots/B/ (see
    # tools/legacy-upgrade): drop that, or the firmware would keep reading
    # slots/B/ and never see the root files just copied.
    if [ -f "${mnt}/config.txt.new" ]; then
        sudo mv -f "${mnt}/config.txt.new" "${mnt}/config.txt"
    elif sudo grep -q '^os_prefix=' "${mnt}/config.txt" 2>/dev/null; then
        sudo sed '/^os_prefix=/d' "${mnt}/config.txt" | sudo tee "${mnt}/config.txt.new" >/dev/null
        sync
        sudo mv -f "${mnt}/config.txt.new" "${mnt}/config.txt"
    fi
    sync

    # slot.txt last: if anything above fails we have not yet claimed success.
    echo "${slot}" | sudo tee "${mnt}/slot.txt" >/dev/null
    sync
}

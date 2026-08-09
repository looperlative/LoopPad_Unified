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

# Data partition is p4 on the A/B layout.
mount_data()  { mount_part "$1" 4; }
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

# Slot letter -> partition number on the card (A=2, B=3).
slot_partition() { [ "$1" = "A" ] && echo 2 || echo 3; }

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

    sudo cp "${src}/kernel8.img"         "${mnt}/kernel8.img"
    sudo cp "${src}/bcm2711-rpi-4-b.dtb" "${mnt}/bcm2711-rpi-4-b.dtb"
    sudo rm -rf "${mnt}/overlays"
    sudo cp -r "${src}/overlays"         "${mnt}/overlays"
    sudo cp "${src}/cmdline.txt"         "${mnt}/cmdline.txt"

    # slot.txt last: if anything above fails we have not yet claimed success.
    echo "${slot}" | sudo tee "${mnt}/slot.txt" >/dev/null
    sync
}

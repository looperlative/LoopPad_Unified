# /usr/lib/looppad/stick.sh - finding a LoopPad USB stick. Sourced by
# looppad-usbwatch, looppad-upgrade and looppad-rollback.
#
# The stick is whichever USB disk holds what we look for, not "sda": other USB
# gear can be a disk too (a Novation Launchpad shows a small "onboarding"
# drive), and whichever enumerated first is sda. Once found, the stick is its
# DISK name (sdb), which is what "still in" and "pulled out" are about.

# USB disks now, one per line: sda, sdb, ...
usb_disks() {
    for d in /sys/block/sd*; do
        [ -e "${d}" ] && echo "${d##*/}"
    done
}

# Devices of DISK to look at: its partitions, or the whole disk if it has none.
disk_devs() {
    found=0
    for p in /sys/block/"$1"/"$1"[0-9]*; do
        [ -e "${p}" ] || continue
        echo "/dev/${p##*/}"
        found=1
    done
    [ "${found}" = 1 ] || echo "/dev/$1"
}

disk_present() { [ -n "$1" ] && [ -e "/sys/block/$1" ]; }

# DISK of the USB filesystem holding PATH; empty if it is not on one.
disk_of() {
    dev=$(df -P "$1" 2>/dev/null | awk 'NR==2 {print $1}')
    case "${dev}" in
        /dev/sd*) dev=${dev#/dev/}; echo "${dev%%[0-9]*}" ;;
    esac
}

# Mount point of DEV: where it is mounted already (pusalp1 mounts a stick
# read-write at /tmp/mnt for its app updates, and the kernel then refuses a
# second, read-only mount), or MNT, mounted read-only. 2 if it cannot be yet.
dev_mount() {   # dev_mount DEV MNT
    mp=$(awk -v d="$1" '$1 == d { print $2; exit }' /proc/mounts)
    if [ -n "${mp}" ]; then
        echo "${mp}"
        return 0
    fi
    mkdir -p "$2"
    mount -o ro "$1" "$2" 2>/dev/null || return 2
    echo "$2"
}

# The USB disk with REL (a file) on it; empty if none. Mounts only to look.
find_stick_with() {   # find_stick_with REL
    for disk in $(usb_disks); do
        for dev in $(disk_devs "${disk}"); do
            mp=$(dev_mount "${dev}" /tmp/looppad-stick-find) || continue
            ok=0
            [ -f "${mp}/$1" ] && ok=1
            [ "${mp}" = /tmp/looppad-stick-find ] && umount "${mp}" 2>/dev/null
            if [ "${ok}" = 1 ]; then
                echo "${disk}"
                return 0
            fi
        done
    done
    return 1
}

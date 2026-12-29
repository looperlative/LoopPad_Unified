#!/bin/sh
set -e

BOARD_DIR="$(dirname "$0")"
GENIMAGE_CFG="${BOARD_DIR}/genimage.cfg"
GENIMAGE_TMP="${BUILD_DIR}/genimage.tmp"

# Copy DTB to images directory if not already there
DTB="${BINARIES_DIR}/bcm2711-rpi-4-b.dtb"
if [ ! -f "${DTB}" ]; then
    echo "ERROR: DTB not found at ${DTB}"
    exit 1
fi

# rpi-firmware package installs to BINARIES_DIR/rpi-firmware/; copy to BINARIES_DIR
# so genimage --inputpath (BINARIES_DIR) can find them at the expected paths.
if [ -d "${BINARIES_DIR}/rpi-firmware" ]; then
    cp -r "${BINARIES_DIR}/rpi-firmware/." "${BINARIES_DIR}/"
fi

# arm64: the Pi firmware loads kernel8.img, but Buildroot builds 'Image'.
if [ -f "${BINARIES_DIR}/Image" ]; then
    cp "${BINARIES_DIR}/Image" "${BINARIES_DIR}/kernel8.img"
else
    echo "ERROR: arm64 kernel Image not found at ${BINARIES_DIR}/Image"
    exit 1
fi

# Always overwrite with board-specific config.txt so changes take effect without
# forcing a full rpi-firmware package rebuild (rpi-firmware is cached).
# cmdline.txt is NOT copied verbatim: it is a template whose root= is filled in
# per slot below.
cp "${BOARD_DIR}/config.txt"  "${BINARIES_DIR}/config.txt"

# Fix /root ownership in the ext4 image.
# mkfs.ext4 -d (e2fsprogs 1.47.0) bypasses fakeroot LD_PRELOAD and reads the
# real host file ownership (UID 1000), so fakeroot/makedevs have no effect.
# Use debugfs to correct the inode directly after image creation.
ROOTFS="${BINARIES_DIR}/rootfs.ext2"
${HOST_DIR}/sbin/debugfs -w -R "sif /root uid 0"   "${ROOTFS}"
${HOST_DIR}/sbin/debugfs -w -R "sif /root gid 0"   "${ROOTFS}"
${HOST_DIR}/sbin/debugfs -w -R "sif /root mode 040700" "${ROOTFS}"

# ---------------------------------------------------------------------------
# A/B slots
# ---------------------------------------------------------------------------
# Slot A is rootfs.ext2 on partition 2. Slot B is partition 3 and SHIPS EMPTY:
# genimage.cfg declares that partition with a size and no image, so it is a
# 512 MiB hole in the image rather than a second copy of the rootfs.
#
# It used to be a byte-identical copy, which doubled the real payload of every
# release download for something the first upgrade overwrites anyway. The two
# copies sit 512 MiB apart, far beyond any practical compressor window, so they
# did not dedup either.
#
# THE COST: a freshly flashed card has nothing to roll back to until it has been
# upgraded once. rollback-sdcard.sh checks for this and refuses with a clear
# message instead of activating an unformatted slot.
${HOST_DIR}/sbin/e2label "${ROOTFS}" rootfsA

# Per-slot boot artifacts. The out-of-tree snd-soc-looppad module lives in the
# rootfs at /lib/modules/<kver>/, so the kernel and rootfs have to move as a
# unit - rolling the rootfs back under a newer kernel would leave modprobe
# unable to find a matching module. Each slot therefore keeps its own kernel,
# DTB and overlays, and switching slots swaps all of them together.
SLOTS_DIR="${BINARIES_DIR}/slots"
rm -rf "${SLOTS_DIR}"

for slot in A B; do
	case "${slot}" in
		A) rootpart="/dev/mmcblk0p2" ;;
		B) rootpart="/dev/mmcblk0p3" ;;
	esac

	slotdir="${SLOTS_DIR}/${slot}"
	mkdir -p "${slotdir}"

	cp "${BINARIES_DIR}/kernel8.img"            "${slotdir}/kernel8.img"
	cp "${BINARIES_DIR}/bcm2711-rpi-4-b.dtb"    "${slotdir}/bcm2711-rpi-4-b.dtb"
	cp -r "${BINARIES_DIR}/overlays"            "${slotdir}/overlays"

	# cmdline.txt is a template: @ROOT@ is replaced with this slot's partition.
	sed "s|@ROOT@|${rootpart}|g" "${BOARD_DIR}/cmdline.txt" > "${slotdir}/cmdline.txt"

	echo "post-image: built slot ${slot} (root=${rootpart})"
done

# A fresh card boots slot A, so the boot root gets slot A's copies.
cp "${SLOTS_DIR}/A/cmdline.txt" "${BINARIES_DIR}/cmdline.txt"
echo "A" > "${BINARIES_DIR}/slot.txt"

# The audio overlay for a freshly flashed card. config.txt `include`s this, and
# from here on it is DEVICE STATE like slot.txt, not a build artifact: on the
# device it is owned by /etc/init.d/S06boardvariant, and the upgrade scripts
# deliberately do not overwrite it - a Pisound would otherwise be flipped back
# to the CS4270 overlay by every upgrade and have to re-detect and reboot.
#
# It is NOT put in slots/{A,B}: which board you are on is not slot state, and a
# rollback must not change it.
#
# LP1 is the seed for the same reason it is the default everywhere else: a
# Pisound announces itself through its HAT EEPROM and self-corrects on first
# boot at the cost of one reboot, while an LP1 has nothing to announce.
echo "dtoverlay=looppad-cs4270" > "${BINARIES_DIR}/looppad-board.txt"

rm -rf "${GENIMAGE_TMP}"

# genimage uses --rootpath as the source for images with no explicit source.
# Point it at an empty directory so the data partition is created empty
# (its content is initialised at first boot by S05firstboot).
EMPTY_ROOTPATH="${BUILD_DIR}/genimage-empty-root"
mkdir -p "${EMPTY_ROOTPATH}"

genimage \
    --rootpath "${EMPTY_ROOTPATH}" \
    --tmppath "${GENIMAGE_TMP}" \
    --inputpath "${BINARIES_DIR}" \
    --outputpath "${BINARIES_DIR}" \
    --config "${GENIMAGE_CFG}"

# flash-sdcard.sh writes only the allocated parts of sdcard.img (bmaptool), so
# every block the filesystems use must be allocated, not a hole. See the script.
python3 "${BOARD_DIR}/fill-fs-holes.py" "${BINARIES_DIR}/sdcard.img"

echo ""
echo "SD card image: ${BINARIES_DIR}/sdcard.img"
echo ""
echo "Flash with:"
echo "  sudo dd if=${BINARIES_DIR}/sdcard.img of=/dev/sdX bs=4M status=progress && sync"
echo ""
echo "The device expands /data to fill the SD card at its first boot."
echo ""
echo "Layout: p1=boot  p2=rootfsA (active)  p3=rootfsB  p4=data"
echo "To upgrade later WITHOUT wiping /data, use ./upgrade-sdcard.sh instead."

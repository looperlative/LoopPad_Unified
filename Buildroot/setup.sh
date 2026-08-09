#!/bin/sh
# Set up the build directory structure for LoopPad_Jack.
# Run once before the first build (safe to re-run).
#
# Clones the Raspberry Pi kernel (rpi-6.12.y, PREEMPT_RT is in-tree — no patch
# needed) into build/linux and downloads a Buildroot LTS release. Everything
# lives under build/ and is independent of ~/Sources/LoopPad_OS.

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="${SCRIPT_DIR}/build"

# --- Versions (bump as desired) ---
KERNEL_BRANCH="rpi-6.12.y"
KERNEL_URL="https://github.com/raspberrypi/linux.git"
# Exact commit this tree is known to build and run against (Linux 6.12.94).
# rpi-6.12.y is a moving branch, so without this pin a fresh clone would pick up
# whatever HEAD happens to be and the build would not be reproducible.
# Set KERNEL_COMMIT="" to track the branch tip instead.
KERNEL_COMMIT="a923c1dcd822385aaa82a4388c6a6ad92cbf9280"
BUILDROOT_VERSION="2025.02.6"     # latest 2025.02 LTS point release
BUILDROOT_URL="https://buildroot.org/downloads/buildroot-${BUILDROOT_VERSION}.tar.gz"

KERNEL_DIR="${BUILD_DIR}/linux"
BUILDROOT_LINK="${BUILD_DIR}/buildroot"

echo "LoopPad_Jack build setup"
echo "========================"

mkdir -p "${BUILD_DIR}"

# --- Kernel: shallow clone of raspberrypi/linux (rpi-6.12.y) ---
if [ ! -d "${KERNEL_DIR}/.git" ]; then
    echo "Cloning kernel ${KERNEL_BRANCH} (shallow)..."
    git clone --depth=1 --branch "${KERNEL_BRANCH}" "${KERNEL_URL}" "${KERNEL_DIR}"
    if [ -n "${KERNEL_COMMIT}" ]; then
        echo "Pinning kernel to ${KERNEL_COMMIT}..."
        git -C "${KERNEL_DIR}" fetch --depth=1 origin "${KERNEL_COMMIT}"
        git -C "${KERNEL_DIR}" checkout --detach "${KERNEL_COMMIT}"
    fi
    echo "Kernel:    ${KERNEL_DIR}"
else
    echo "Kernel:    ${KERNEL_DIR} (already cloned, at $(git -C "${KERNEL_DIR}" rev-parse --short HEAD))"
fi
# NOTE: PREEMPT_RT is enabled via board/looppad_jack/kernel.fragment
# (CONFIG_PREEMPT_RT=y). rpi-6.12.y carries RT support in-tree; no patch step.

# --- Buildroot ---
if [ ! -e "${BUILDROOT_LINK}" ]; then
    TARBALL="${BUILD_DIR}/buildroot-${BUILDROOT_VERSION}.tar.gz"

    if [ ! -f "${TARBALL}" ]; then
        echo "Downloading Buildroot ${BUILDROOT_VERSION}..."
        wget -O "${TARBALL}" "${BUILDROOT_URL}"
    else
        echo "Buildroot tarball already downloaded."
    fi

    echo "Extracting Buildroot ${BUILDROOT_VERSION}..."
    tar -C "${BUILD_DIR}" -xf "${TARBALL}"
    ln -sfn "buildroot-${BUILDROOT_VERSION}" "${BUILDROOT_LINK}"
    echo "Buildroot: ${BUILDROOT_LINK}"
else
    echo "Buildroot: ${BUILDROOT_LINK} (already set up)"
fi

# --- Generate kernel.fragment from its template ---
# CONFIG_EXTRA_FIRMWARE_DIR has to be an absolute path (Kbuild resolves relative
# paths against the kernel source tree, and our firmware lives outside it), so
# the fragment cannot be committed verbatim without tying the repo to one
# machine. Generate it here against this checkout.
FRAGMENT_IN="${SCRIPT_DIR}/board/looppad_jack/kernel.fragment.in"
FRAGMENT="${SCRIPT_DIR}/board/looppad_jack/kernel.fragment"
FIRMWARE_DIR="${SCRIPT_DIR}/board/looppad_jack/rootfs-overlay/lib/firmware"

if [ ! -f "${FRAGMENT_IN}" ]; then
    echo "ERROR: missing ${FRAGMENT_IN}" >&2
    exit 1
fi

sed "s|@FIRMWARE_DIR@|${FIRMWARE_DIR}|g" "${FRAGMENT_IN}" > "${FRAGMENT}"
echo "Fragment:  ${FRAGMENT} (generated, firmware dir = ${FIRMWARE_DIR})"

echo ""
echo "All set. Next steps:"
echo ""
echo "  1. Configure:"
echo "     cd ${BUILD_DIR}/buildroot"
echo "     make O=../output BR2_EXTERNAL=${SCRIPT_DIR} looppad_jack_defconfig"
echo ""
echo "  2. (Optional) Tune config:"
echo "     make O=../output menuconfig          # Buildroot packages"
echo "     make O=../output linux-menuconfig    # Kernel options"
echo ""
echo "  3. Build (~30-60 min first time):"
echo "     make O=../output"
echo ""
echo "  SD card image: ${BUILD_DIR}/output/images/sdcard.img"

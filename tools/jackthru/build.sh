#!/bin/bash
# Cross-compile jackthru against the Buildroot toolchain and staging libjack.
#
#   tools/jackthru/build.sh              # build only
#   tools/jackthru/build.sh root@HOST    # build, copy to /tmp on the device
#
# Produces tools/jackthru/jackthru (aarch64). Not part of the image - this is a
# bench tool, run it from /tmp on the device.

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$(cd "${HERE}/../.." && pwd)/Buildroot/build/output"
CC="${OUT}/host/bin/aarch64-buildroot-linux-gnu-gcc"
SYSROOT="${OUT}/staging"

[ -x "${CC}" ]                              || { echo "ERROR: cross gcc not found: ${CC}" >&2; exit 1; }
[ -f "${SYSROOT}/usr/include/jack/jack.h" ] || { echo "ERROR: jack headers not in staging" >&2; exit 1; }

"${CC}" --sysroot="${SYSROOT}" \
    -O2 -Wall -Wextra \
    -o "${HERE}/jackthru" "${HERE}/jackthru.c" \
    -ljack -lpthread

echo "built: ${HERE}/jackthru"
file "${HERE}/jackthru" | cut -c1-100

if [ $# -ge 1 ]; then
    scp -O -q "${HERE}/jackthru" "$1:/tmp/jackthru"
    ssh -n "$1" 'chmod +x /tmp/jackthru && ls -l /tmp/jackthru'
    echo "Run it on the device with:  ssh $1 /tmp/jackthru"
fi

#!/bin/bash
# Cross-compile cycleprobe against the Buildroot toolchain and staging libjack.
#
#   tools/cycleprobe/build.sh              # build only
#   tools/cycleprobe/build.sh root@HOST    # build, copy to /data/perf on the device
#
# Produces tools/cycleprobe/cycleprobe (aarch64). Not part of the image. It goes
# to /data/perf rather than /tmp, next to perf, because it is for comparing runs
# across reboots and /tmp is tmpfs.

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$(cd "${HERE}/../.." && pwd)/Buildroot/build/output"
CC="${OUT}/host/bin/aarch64-buildroot-linux-gnu-gcc"
SYSROOT="${OUT}/staging"

[ -x "${CC}" ]                              || { echo "ERROR: cross gcc not found: ${CC}" >&2; exit 1; }
[ -f "${SYSROOT}/usr/include/jack/jack.h" ] || { echo "ERROR: jack headers not in staging" >&2; exit 1; }

"${CC}" --sysroot="${SYSROOT}" \
    -std=gnu11 -O2 -Wall -Wextra \
    -o "${HERE}/cycleprobe" "${HERE}/cycleprobe.c" \
    -ljack -lpthread

echo "built: ${HERE}/cycleprobe"
file "${HERE}/cycleprobe" | cut -c1-100

if [ $# -ge 1 ]; then
    ssh -n "$1" 'mkdir -p /data/perf'
    scp -O -q "${HERE}/cycleprobe" "$1:/data/perf/cycleprobe"
    ssh -n "$1" 'chmod +x /data/perf/cycleprobe && ls -l /data/perf/cycleprobe'
    echo "Run it on the device with:  ssh $1 taskset -c 1-3 /data/perf/cycleprobe 30"
fi

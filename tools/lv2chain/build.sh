#!/bin/bash
# Cross-compile lv2chain against the Buildroot toolchain and staging libs.
#
#   tools/lv2chain/build.sh              # build only
#   tools/lv2chain/build.sh root@HOST    # build, copy to /tmp on the device
#
# Bench build. The permanent home for this is a Buildroot package once the
# chain configuration settles - see tools/lv2chain/README.md.

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$(cd "${HERE}/../.." && pwd)/Buildroot/build/output"
CC="${OUT}/host/bin/aarch64-buildroot-linux-gnu-gcc"
SYSROOT="${OUT}/staging"
PKGCONF="${OUT}/host/bin/pkg-config"

[ -x "${CC}" ] || { echo "ERROR: cross gcc not found: ${CC}" >&2; exit 1; }
[ -f "${SYSROOT}/usr/include/lilv-0/lilv/lilv.h" ] \
  || [ -f "${SYSROOT}/usr/include/lilv/lilv.h" ] \
  || { echo "ERROR: lilv headers not in staging" >&2; exit 1; }

# lilv installs under an -0 versioned include dir; ask pkg-config rather than
# guessing the layout.
CFLAGS=$(PKG_CONFIG_SYSROOT_DIR="${SYSROOT}" \
         PKG_CONFIG_LIBDIR="${SYSROOT}/usr/lib/pkgconfig" \
         "${PKGCONF}" --cflags lilv-0 jack lv2 2>/dev/null || true)
LIBS=$(PKG_CONFIG_SYSROOT_DIR="${SYSROOT}" \
       PKG_CONFIG_LIBDIR="${SYSROOT}/usr/lib/pkgconfig" \
       "${PKGCONF}" --libs lilv-0 jack 2>/dev/null || echo "-llilv-0 -ljack")

"${CC}" --sysroot="${SYSROOT}" \
    -O2 -Wall -Wextra \
    -o "${HERE}/lv2chain" "${HERE}/lv2chain.c" \
    ${CFLAGS} ${LIBS} -lm -lpthread

echo "built: ${HERE}/lv2chain"
file "${HERE}/lv2chain" | cut -c1-100

if [ $# -ge 1 ]; then
    scp -O -q "${HERE}/lv2chain" "$1:/tmp/lv2chain"
    ssh -n "$1" 'chmod +x /tmp/lv2chain && ls -l /tmp/lv2chain'
    echo "Run on the device:  ssh $1 '/tmp/lv2chain -l'"
fi

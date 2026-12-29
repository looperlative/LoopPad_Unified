#!/bin/bash
# Build lpupgrade, the USB stick upgrader (static armhf), into build/.
#
#   ./build.sh                       build/lpupgrade
#   ./build.sh --with-app PUSALP1    build/lpupgrade-with-app: the same program
#                                    with LoopPad_OS's 32-bit pusalp1 appended
#                                    (see EMBEDDED APP in lpupgrade.c)
#
# You do not need this to build an image: prebuilt/lpupgrade is the finished
# program, with the app. The app is what puts LoopPad_OS back after a failed
# upgrade or a rollback, because the update that starts lpupgrade overwrites it
# and keeps no copy. It is proprietary; to rebuild lpupgrade with it, get it out
# of the finished program on a device: /usr/libexec/lpupgrade extract-app FILE
#
# Needs:
#   an arm-linux-gnueabihf gcc with a static glibc (CROSS sets its prefix);
#   static armhf libtomcrypt and libtommath, in TOMLIBS as include/ and
#   lib/arm-linux-gnueabihf/. Build them from these commits, with
#   -DLTM_DESC -DUSE_LTM; the released versions lack functions used here:
#     https://github.com/libtom/libtomcrypt 1777e6d5c30f6201e9a78ee4d5b6167a4be32b43
#     https://github.com/libtom/libtommath  4929f09f4304d3a131c11d4e17915db51dfc71d5

set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${HERE}/build"
CROSS="${CROSS:-arm-linux-gnueabihf-}"
TOMLIBS="${TOMLIBS:?set TOMLIBS to the folder with libtomcrypt and libtommath (see above)}"
LIBDIR="${TOMLIBS}/lib/arm-linux-gnueabihf"

APP=""
if [ "${1:-}" = "--with-app" ]; then
    APP="${2:?--with-app needs the 32-bit pusalp1}"
    # It must be a 32-bit ARM ELF: it is what a LoopPad_OS device runs.
    file "${APP}" | grep -q "ELF 32-bit LSB.*ARM" || {
        echo "ERROR: ${APP} is not a 32-bit ARM executable" >&2; exit 1; }
fi
[ -f "${LIBDIR}/libtomcrypt.a" ] && [ -f "${LIBDIR}/libtommath.a" ] || {
    echo "ERROR: no libtomcrypt.a and libtommath.a in ${LIBDIR} (set TOMLIBS)" >&2
    exit 1
}
mkdir -p "${OUT}"

# -Werror=pointer-to-int-cast: that warning was a real bug once (BCMHW_ADDR
# sign-extending the peripheral address into a 64-bit off_t; no LEDs).
"${CROSS}gcc" -O2 -std=gnu99 -Wall -Wno-format -Werror=pointer-to-int-cast \
    -Werror=int-to-pointer-cast -static \
    -DLTM_DESC -DUSE_LTM -D_FILE_OFFSET_BITS=64 \
    -I "${HERE}/include" -I "${TOMLIBS}/include" -iquote "${HERE}/src" \
    -o "${OUT}/lpupgrade" \
    "${HERE}/lpupgrade.c" "${HERE}/src/pad_led.c" "${HERE}/src/bcmhw.c" \
    "${LIBDIR}/libtomcrypt.a" "${LIBDIR}/libtommath.a" \
    -lpthread
"${CROSS}strip" "${OUT}/lpupgrade"
ls -l "${OUT}/lpupgrade"
[ -n "${APP}" ] || exit 0

# EMBEDDED APP: binary, then the app, then a 44-byte trailer
# ("LPUAPP01", little-endian length, sha256 of the app).
python3 - "${OUT}/lpupgrade" "${APP}" "${OUT}/lpupgrade-with-app" <<'EOF'
import hashlib, os, struct, sys
bare, app, out = sys.argv[1:]
a = open(app, "rb").read()
with open(out + ".tmp", "wb") as f:
    f.write(open(bare, "rb").read())
    f.write(a)
    f.write(b"LPUAPP01" + struct.pack("<I", len(a)) + hashlib.sha256(a).digest())
os.chmod(out + ".tmp", 0o755)
os.replace(out + ".tmp", out)
EOF
ls -l "${OUT}/lpupgrade-with-app"

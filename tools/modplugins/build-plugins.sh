#!/bin/bash
# Cross-compile MOD Audio's own LV2 plugins into build/stage/lv2, which
# Buildroot's post-build.sh copies into the image at /usr/lib/lv2.
#
#   tools/modplugins/build-plugins.sh                 # stage for the image
#   tools/modplugins/build-plugins.sh root@HOST       # also push to a device
#
# RUN THIS BEFORE BUILDING AN IMAGE YOU INTEND TO SHIP. Without it the image
# has eg-amp and nothing else - everything else in /usr/lib/lv2 is an LV2
# specification bundle, not an effect.
#
# These are built OUTSIDE Buildroot on purpose: the Buildroot packages of the
# same plugins carry the same URIs but no modgui, so they cannot be used, and
# pinning the forks here keeps the pedal UIs.
#
# The optional deploy writes /data/mod/lv2, which is for ITERATING on a running
# device. That directory is also in LV2_PATH, so anything pushed there that the
# image already ships shows up twice in the plugin browser.
#
# WHY THESE REPOS: they ship modgui in-tree - each plugin's ttl/ directory
# contains modgui.ttl and a modgui/ asset directory, and the per-plugin
# `install` target does `cp -r ttl/*`, so the MOD pedal UI comes along for
# free. None of the 126 LV2 bundles in the image have modgui, so without these
# mod-ui renders everything with generic sliders.
#
# Four trees are built here: the two REPOS above, MOD's mda-lv2 and swh-lv2
# forks, and DISTRHO's DPF-Plugins collection. The last one is the exception to
# the modgui rule - only four of its thirteen bundles have a pedal UI, the other
# nine ship with complete TTL and presets but render with generic sliders. They
# are included anyway because they cost nothing: one vendored source tree, no
# dependencies, and MOD's metadata for all thirteen is already in the
# mod-lv2-data tarball fetched below. See build-dpf.sh.
#
# The build uses the same aarch64 toolchain as the rootfs, so the result is
# ABI-identical to the image by construction.

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
OUT="${ROOT}/Buildroot/build/output"
SYSROOT="${OUT}/staging"
CXX="${OUT}/host/bin/aarch64-buildroot-linux-gnu-g++"
CC="${OUT}/host/bin/aarch64-buildroot-linux-gnu-gcc"

WORK="${HERE}/build"
STAGE="${WORK}/stage"
DEVICE_LV2_DIR="/data/mod/lv2"

REPOS="mod-distortion mod-utilities"

[ -x "${CXX}" ] || { echo "ERROR: cross g++ not found: ${CXX}" >&2; exit 1; }
[ -d "${SYSROOT}" ] || { echo "ERROR: staging sysroot missing: ${SYSROOT}" >&2; exit 1; }

mkdir -p "${WORK}"
rm -rf "${STAGE}"; mkdir -p "${STAGE}"

# --- fetch -----------------------------------------------------------------
for r in ${REPOS}; do
    if [ ! -d "${WORK}/${r}-master" ]; then
        echo "Fetching ${r}..."
        curl -sL --fail -o "${WORK}/${r}.tar.gz" \
            "https://github.com/mod-audio/${r}/archive/refs/heads/master.tar.gz"
        tar xzf "${WORK}/${r}.tar.gz" -C "${WORK}"
    else
        echo "Using cached ${r}-master (delete ${WORK} to refresh)"
    fi
done

# --- build -----------------------------------------------------------------
# A plugin directory is one with a Makefile, src/ and ttl/. The repos also
# contain shared/helper directories (Shared_files, mod_build) that are not
# plugins, and mod-distortion's top-level Makefile only recurses into two of
# its four plugins - so enumerate rather than trusting the top-level target.
#
# CXXFLAGS and LDFLAGS go through the ENVIRONMENT, never the make command line.
# The per-plugin Makefiles do:
#
#   CXXFLAGS += -I. -O3 -ffast-math -Wall -Wextra -c -fPIC -DPIC
#
# A command-line assignment overrides that, losing -c, and the compiler tries
# to link each object instead of compiling it. Environment variables are only
# defaults, so `+=` still appends. Same trap as mod-host.
built=0; failed=0
for r in ${REPOS}; do
    for d in "${WORK}/${r}-master"/*/; do
        [ -f "${d}/Makefile" ] || continue
        [ -d "${d}/src" ] || continue
        [ -d "${d}/ttl" ] || continue
        name="$(basename "${d}")"

        printf '  %-28s ' "${r}/${name}"
        if env CXX="${CXX}" CC="${CC}" \
               CXXFLAGS="--sysroot=${SYSROOT}" \
               CFLAGS="--sysroot=${SYSROOT}" \
               LDFLAGS="--sysroot=${SYSROOT}" \
               make -C "${d}" >"${WORK}/${name}.log" 2>&1 \
           && env CXX="${CXX}" CC="${CC}" \
               make -C "${d}" install \
                    INSTALL_PATH=/lv2 DESTDIR="${STAGE}" \
                    >>"${WORK}/${name}.log" 2>&1; then
            echo "ok"
            built=$((built + 1))
        else
            echo "FAILED (see ${WORK}/${name}.log)"
            failed=$((failed + 1))
        fi
    done
done

echo
echo "built ${built} plugin(s), ${failed} failed"
[ "${built}" -gt 0 ] || { echo "ERROR: nothing built" >&2; exit 1; }

# --- MOD's mda-lv2 fork ------------------------------------------------------
# Built from MOD's own source fork, NOT by grafting MOD metadata onto
# drobilla's mda binaries. That graft was tried and fails twice:
#
#  1. LV2 resolves by URI. MOD's TTL declares
#     http://moddevices.com/plugins/mda/Ambience; drobilla's binary exports
#     http://drobilla.net/... so lilv finds nothing in the .so. (mod-ui still
#     LISTS such a bundle - it only parses TTL - so its plugin count is not
#     evidence that anything works.)
#  2. Forcing the URIs to match fixes loading and the plugin then emits NaN:
#     same binary, our TTL peak 0.087/rms 0.061; MOD TTL peak 0.000/rms nan.
#
# MOD's fork sets the URI as a COMPILE-TIME define, so building it produces
# binaries that export exactly the URIs its metadata declares. Verify any
# change here with `lv2chain -t <uri>`, which runs the plugin offline and
# reports NaN/Inf - that is what caught the graft.

# mda and dpf both need it, and it is the one expensive download here, so keep
# it conditional and independent of the order the two are called in.
MODDATA="${WORK}/mod-lv2-data-master"
fetch_mod_lv2_data() {
    [ -d "${MODDATA}" ] && return
    echo "Fetching mod-lv2-data for modgui assets (large, ~270MB)..."
    curl -sL --fail -o "${WORK}/mod-lv2-data.tar.gz" \
        "https://github.com/mod-audio/mod-lv2-data/archive/refs/heads/master.tar.gz"
    tar xzf "${WORK}/mod-lv2-data.tar.gz" -C "${WORK}"
}

build_mda() {
    local mda="${WORK}/mda-lv2-master"
    local data="${MODDATA}/plugins-fixed"

    if [ ! -d "${mda}" ]; then
        echo "Fetching mda-lv2 (MOD fork)..."
        curl -sL --fail -o "${WORK}/mda-lv2.tar.gz" \
            "https://github.com/mod-audio/mda-lv2/archive/refs/heads/master.tar.gz"
        tar xzf "${WORK}/mda-lv2.tar.gz" -C "${WORK}"
    fi
    fetch_mod_lv2_data

    echo
    echo "Building MOD's mda-lv2 fork:"
    "${HERE}/build-mda.sh" "${mda}" "${data}" "${STAGE}/lv2" "${CXX}" "${SYSROOT}"
}
build_mda

# --- MOD's swh-lv2 fork ------------------------------------------------------
# Replaces Buildroot's swh-plugins package (BR2_PACKAGE_SWH_LV2 must be off -
# the URIs are identical, so having both means 106 duplicate entries). Gains
# real MOD pedal UIs for 9 plugins; loses only `offset` vs the Buildroot
# package. See build-swh.sh for the two non-obvious build traps.
build_swh() {
    local swh="${WORK}/swh-lv2-master"
    if [ ! -d "${swh}" ]; then
        echo "Fetching swh-lv2 (MOD fork)..."
        curl -sL --fail -o "${WORK}/swh-lv2.tar.gz" \
            "https://github.com/mod-audio/swh-lv2/archive/refs/heads/master.tar.gz"
        tar xzf "${WORK}/swh-lv2.tar.gz" -C "${WORK}"
    fi
    echo
    echo "Building MOD's swh-lv2 fork:"
    "${HERE}/build-swh.sh" "${swh}" "${STAGE}/lv2" "${CC}" "${SYSROOT}"
}
build_swh

# --- DISTRHO's DPF-Plugins ---------------------------------------------------
# Thirteen bundles from one vendored tree. Pinned rather than tracking master:
# this is the exact commit mod-plugin-builder pins for both its dpf-plugins and
# dpf-plugins-labs packages, which is the commit mod-lv2-data's TTL was written
# against. We generate no TTL of our own (see build-dpf.sh), so metadata drift
# would mean ports that do not exist. Bump both together or not at all.
build_dpf() {
    local sha="0e92714525c0334908a0eb79d6760e06316c2148"
    local dpf="${WORK}/DPF-Plugins-${sha}"

    if [ ! -d "${dpf}" ]; then
        echo "Fetching DPF-Plugins @ ${sha:0:12}..."
        curl -sL --fail -o "${WORK}/dpf-plugins.tar.gz" \
            "https://github.com/DISTRHO/DPF-Plugins/archive/${sha}.tar.gz"
        tar xzf "${WORK}/dpf-plugins.tar.gz" -C "${WORK}"
    fi
    fetch_mod_lv2_data

    echo
    echo "Building DISTRHO's DPF-Plugins:"
    "${HERE}/build-dpf.sh" "${dpf}" "${MODDATA}" "${STAGE}/lv2" "${CC}" "${CXX}" "${SYSROOT}"
}
build_dpf

# --- basic UIs for the rest --------------------------------------------------
# Links the UIs that upstream ships but never references, and draws a plain one
# for each plugin that has none. post-build.sh does the same to the image; doing
# it here too means a deploy gets them.
echo
python3 "${HERE}/basic-modgui/apply.py" "${STAGE}/lv2"

# --- sanity check ----------------------------------------------------------
# mod-ui only finds a UI that manifest.ttl leads to, so test for that and not
# for the files: five swh bundles once shipped a complete modgui/ that nothing
# referenced, and showed up as NO INTERFACE AVAILABLE. Every bundle should say
# yes; a `NO` is a new plugin that needs an entry in basic-modgui/spec.json.
echo
echo "bundle                                   arch      modgui"
for b in "${STAGE}/lv2"/*.lv2; do
    [ -d "${b}" ] || continue
    so="$(find "${b}" -maxdepth 1 -name '*.so' | head -1)"
    arch="$(file -b "${so}" 2>/dev/null | grep -o 'ARM aarch64' || echo 'NOT-aarch64')"
    if grep -qs 'modgui\.ttl' "${b}/manifest.ttl" ||
       grep -ls 'iconTemplate' "${b}"/*.ttl | grep -qv '/modgui\.ttl$'; then
        gui="yes"
    else
        gui="NO"
    fi
    printf "  %-38s %-9s %s\n" "$(basename "${b}")" "${arch}" "${gui}"
done

# --- deploy ----------------------------------------------------------------
if [ $# -ge 1 ]; then
    host="$1"
    echo
    echo "Deploying to ${host}:${DEVICE_LV2_DIR} ..."
    ssh -n "${host}" "mkdir -p ${DEVICE_LV2_DIR}"
    tar cf - -C "${STAGE}/lv2" . | ssh "${host}" "tar xf - -C ${DEVICE_LV2_DIR}"
    ssh -n "${host}" "ls ${DEVICE_LV2_DIR} | wc -l | xargs -I{} echo '  {} bundles now in ${DEVICE_LV2_DIR}'"
    echo
    echo "Restart the MOD services so they rescan:"
    echo "    ssh ${host} '/etc/init.d/S66modui restart'"
fi

#!/bin/bash
# Build MOD's mda-lv2 fork and overlay the MOD pedal UIs onto it.
#
# Sourced by build-plugins.sh; not normally run directly.
#
# WHY A SEPARATE SCRIPT: mda-lv2 uses waf, and the waf bundled in the repo is a
# Python-2 self-extracting script that will not run on Python 3. It also imports
# waflib.extras.autowaf, which modern waf does not ship. Rather than fight that,
# compile directly - the wscript shows the build is trivial:
#
#   source       src/mda<Name>.cpp + lvz/wrapper.cpp
#   defines      PLUGIN_CLASS=mda<Name>
#                URI_PREFIX="http://moddevices.com/plugins/mda/"
#                PLUGIN_URI_SUFFIX="<Name>"
#                PLUGIN_HEADER="src/mda<Name>.h"
#
# THE URI IS A COMPILE-TIME DEFINE. That is the whole reason this works where
# grafting did not: building MOD's fork produces binaries that export the
# moddevices URIs its TTL declares, so metadata and code agree by construction.
# Pairing MOD's TTL with drobilla's binaries fails twice over - wrong URI, and
# then NaN output once the URI is forced to match. See build-plugins.sh.
#
# modgui assets are NOT in the source fork (its bundles carry TTL only); they
# live in mod-lv2-data: 18 of the 36 in plugins-fixed, the other 18 in plugins.

set -euo pipefail

MDA_SRC="$1"        # mda-lv2-master
MODDATA="$2"        # mod-lv2-data-master/plugins-fixed
STAGE="$3"          # output .../lv2
CXX="$4"
SYSROOT="$5"

PLUGINS="Ambience Bandisto BeatBox Combo DX10 DeEss Degrade Delay Detune Dither
         DubDelay Dynamics EPiano Image JX10 Leslie Limiter Loudness MultiBand
         Overdrive Piano RePsycho RezFilter RingMod RoundPan Shepard Splitter
         Stereo SubSynth TalkBox TestTone ThruZero Tracker Transient VocInput
         Vocoder"

built=0; failed=0; withgui=0
for p in ${PLUGINS}; do
    bundle="mod-mda-${p}.lv2"
    src="${MDA_SRC}/src/mda${p}.cpp"
    ttl="${MDA_SRC}/bundles/${bundle}"

    [ -f "${src}" ] || { echo "    ${p}: no source"; failed=$((failed+1)); continue; }
    [ -d "${ttl}" ] || { echo "    ${p}: no bundle metadata"; failed=$((failed+1)); continue; }

    out="${STAGE}/${bundle}"
    mkdir -p "${out}"

    if ! "${CXX}" --sysroot="${SYSROOT}" \
            -DPLUGIN_CLASS="mda${p}" \
            -DURI_PREFIX='"http://moddevices.com/plugins/mda/"' \
            -DPLUGIN_URI_SUFFIX="\"${p}\"" \
            -DPLUGIN_HEADER="\"src/mda${p}.h\"" \
            -I"${MDA_SRC}" -I"${MDA_SRC}/lvz" -I"${MDA_SRC}/src" \
            -O3 -fPIC -shared \
            "${src}" "${MDA_SRC}/lvz/wrapper.cpp" \
            -o "${out}/${p}.so" 2>/dev/null; then
        echo "    ${p}: compile failed"
        rm -rf "${out}"; failed=$((failed+1)); continue
    fi

    # manifest.ttl.in has a @LIB_EXT@ placeholder that waf substitutes.
    sed 's/@LIB_EXT@/.so/g' "${ttl}/manifest.ttl.in" > "${out}/manifest.ttl"
    cp "${ttl}"/*.ttl "${out}/" 2>/dev/null || true

    # Overlay the MOD pedal UI where one exists. Same URI on both sides, so
    # this is metadata belonging to the same build, not a graft across forks.
    if [ -d "${MODDATA}/${bundle}" ]; then
        cp -r "${MODDATA}/${bundle}/modgui" "${out}/" 2>/dev/null || true
        [ -f "${MODDATA}/${bundle}/modgui.ttl" ] && cp "${MODDATA}/${bundle}/modgui.ttl" "${out}/"
        # manifest must reference modgui.ttl for mod-ui to find it
        if [ -f "${out}/modgui.ttl" ] && ! grep -q 'modgui.ttl' "${out}/manifest.ttl"; then
            cp "${MODDATA}/${bundle}/manifest.ttl" "${out}/manifest.ttl"
        fi
        withgui=$((withgui+1))
    elif [ -f "${MODDATA}/../plugins/${bundle}/modgui.ttl" ]; then
        # Only the UI. The manifest over there also lists a default-preset.ttl
        # this fork does not have, so ours stays and basic-modgui/apply.py adds
        # the reference to modgui.ttl.
        cp -r "${MODDATA}/../plugins/${bundle}/modgui" \
              "${MODDATA}/../plugins/${bundle}/modgui.ttl" "${out}/"
        withgui=$((withgui+1))
    fi
    built=$((built+1))
done

echo "  mda: built ${built}, failed ${failed}, ${withgui} with a MOD UI"

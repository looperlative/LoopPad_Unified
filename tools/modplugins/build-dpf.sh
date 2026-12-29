#!/bin/bash
# Build DISTRHO's DPF-Plugins collection and overlay the MOD metadata onto it.
#
# Sourced by build-plugins.sh; not normally run directly.
#
# WHY THIS IS CHEAP: DPF-Plugins is one vendored source tree - no submodules,
# no external dependencies once the GUI is disabled - and MOD Audio already
# ships all thirteen of its DSP bundles, so the TTL, presets and pedal art are
# already sitting in the mod-lv2-data tarball build-plugins.sh downloads.
#
# THE BUILD PRODUCES NO TTL AT ALL. DPF only runs its lv2_ttl_generator when it
# can execute the target binary (CAN_GENERATE_TTL, which needs EXE_WRAPPER); we
# cross-compile without one, so each bundle comes out holding just the .so.
# Every scrap of metadata below comes from mod-lv2-data. That is fine because
# MOD's manifest.ttl names exactly the file the lv2_dsp target emits:
#
#     lv2:binary <MVerb_dsp.so>
#
# which is why the target is `lv2_dsp` and not `lv2` or `all`. The top-level
# Makefile's `all` and `install` also build LADSPA, DSSI, VST2, VST3, CLAP and
# standalone binaries, then fail installing them. Do not use them.
#
# CXXFLAGS/CFLAGS/LDFLAGS GO THROUGH THE ENVIRONMENT, never the make command
# line - dpf/Makefile.base.mk builds them with `+=` and a command-line
# assignment discards everything it appends (-fvisibility-inlines-hidden and
# friends). Same trap as the MOD repos in build-plugins.sh and as mod-host. The
# HAVE_*/CROSS_COMPILING/NOOPT knobs are the opposite case: plain `=`
# assignments guarded by ifeq, so those must be on the command line to win.
#
# glBars and ProM are excluded - both need OpenGL. MOD excludes them too.
#
# Only four of the thirteen have a MOD pedal UI upstream (Kars, MVerb, Nekobi,
# PingPongPan, all in mod-lv2-data/plugins-fixed). The other nine live in
# mod-lv2-data/plugins with complete TTL and presets but no modgui, so they
# render with generic sliders. That is upstream's state, not a build failure.
#
# MaPitchshift is the exception: its pedal UI is written here, in
# tools/modplugins/modgui/MaPitchshift.lv2, and overlaid onto the staged bundle
# below - so the count this script prints is five, and eight still have none.
# Any other bundle can get the same treatment by adding a directory named after
# it under modgui/; nothing here is MaPitchshift-specific.

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"

DPF_SRC="$1"        # DPF-Plugins-<sha>
MODDATA="$2"        # mod-lv2-data-master
STAGE="$3"          # output .../lv2
CC="$4"
CXX="$5"
SYSROOT="$6"

HOSTBIN="$(dirname "${CC}")"
AR="${HOSTBIN}/aarch64-buildroot-linux-gnu-gcc-ar"
PKG_CONFIG="${HOSTBIN}/pkg-config"

# Source directory names, NOT bundle names - the Max-Gen four disagree
# (bitcrush -> MaBitcrush). The bundle name is read out of each plugin's own
# Makefile below rather than recorded here, so a rename upstream fails loudly
# instead of shipping a bundle whose TTL points at nothing.
PLUGINS="Kars MVerb Nekobi PingPongPan
         3BandEQ 3BandSplitter
         AmplitudeImposer CycleShifter SoulForce
         bitcrush freeverb gigaverb pitchshift"

built=0; failed=0; withgui=0
for p in ${PLUGINS}; do
    dir="${DPF_SRC}/plugins/${p}"
    log="${DPF_SRC}/../${p}.log"

    if [ ! -f "${dir}/Makefile" ]; then
        echo "    ${p}: no Makefile"; failed=$((failed+1)); continue
    fi

    name="$(sed -n 's/^ *NAME *= *//p' "${dir}/Makefile" | head -1)"
    if [ -z "${name}" ]; then
        echo "    ${p}: could not read NAME from Makefile"; failed=$((failed+1)); continue
    fi

    if ! env CC="${CC}" CXX="${CXX}" AR="${AR}" PKG_CONFIG="${PKG_CONFIG}" \
             CFLAGS="--sysroot=${SYSROOT}" \
             CXXFLAGS="--sysroot=${SYSROOT}" \
             LDFLAGS="--sysroot=${SYSROOT}" \
             make lv2_dsp -C "${dir}" -j"$(nproc)" \
                  CROSS_COMPILING=true NOOPT=true \
                  HAVE_CAIRO=false HAVE_OPENGL=false HAVE_DGL=false \
                  HAVE_JACK=false HAVE_LIBLO=false \
                  >"${log}" 2>&1; then
        echo "    ${p}: build failed (see ${log})"; failed=$((failed+1)); continue
    fi

    so="${DPF_SRC}/bin/${name}.lv2/${name}_dsp.so"
    if [ ! -f "${so}" ]; then
        echo "    ${p}: ${name}_dsp.so not produced"; failed=$((failed+1)); continue
    fi

    # The MOD bundle carries manifest.ttl, <name>_dsp.ttl, the presets and -
    # for four of them - modgui.ttl plus a modgui/ asset directory. Same URI on
    # both sides and the same upstream commit, so this is metadata belonging to
    # this build, not a graft across forks. plugins-fixed wins over plugins;
    # only one of the two ever holds a given bundle.
    data=""
    for d in "${MODDATA}/plugins-fixed/${name}.lv2" "${MODDATA}/plugins/${name}.lv2"; do
        [ -d "${d}" ] && { data="${d}"; break; }
    done
    if [ -z "${data}" ]; then
        echo "    ${p}: no MOD metadata for ${name}.lv2"; failed=$((failed+1)); continue
    fi

    out="${STAGE}/${name}.lv2"
    rm -rf "${out}"; mkdir -p "${out}"
    cp -rL "${data}"/* "${out}/"
    cp "${so}" "${out}/"

    # A hand-written pedal UI for a bundle mod-lv2-data ships without one. Any
    # directory under modgui/ named after a bundle is picked up; MaPitchshift is
    # the only one today. It has to be overlaid HERE rather than committed as a
    # finished bundle because the block above wipes ${out} and re-copies from
    # the tarball on every run, and build-plugins.sh rm -rf's the whole stage.
    #
    # The art copy is fatal on failure and the screenshot is not, deliberately:
    # without pedals/ and knobs/ the plugin renders as unstyled divs (see
    # art.list), whereas without a screenshot mod-ui just substitutes a generic
    # one and the pedal itself is fine.
    overlay="${HERE}/modgui/${name}.lv2"
    if [ -d "${overlay}" ]; then
        cp -r "${overlay}/modgui.ttl" "${overlay}/modgui" "${out}/"
        cat "${overlay}/manifest-append.ttl" >> "${out}/manifest.ttl"

        while read -r rel donor; do
            case "${rel}" in ''|'#'*) continue ;; esac
            mkdir -p "${out}/modgui/$(dirname "${rel}")"
            if ! cp "${MODDATA}/${donor}/modgui/${rel}" "${out}/modgui/${rel}"; then
                echo "    ${p}: missing ${donor}/modgui/${rel}"
                # Drop the bundle rather than stage one whose modgui.ttl points
                # at art that is not there - that renders as unstyled divs and
                # looks like a UI bug rather than a missing file.
                rm -rf "${out}"
                failed=$((failed+1)); continue 2
            fi
        done < "${overlay}/art.list"

        "${HERE}/make-modgui-art.py" "${overlay}" "${out}/modgui" "${MODDATA}" || \
            echo "    ${p}: no screenshot generated (needs python3 + Pillow); mod-ui will use its default"
    fi

    [ -f "${out}/modgui.ttl" ] && withgui=$((withgui+1))
    built=$((built+1))
done

echo "  dpf: built ${built}, failed ${failed}, ${withgui} with a MOD UI"

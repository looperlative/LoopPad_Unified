#!/bin/bash
# Clone, cross-compile and install Dave Mollen's Rust LV2 plugins to
# /data/mod/lv2 on the device.
#
#   plugins/build-plugins.sh                            # build everything in plugins.list
#   plugins/build-plugins.sh dm-Reverb dm-Fuzz          # build a subset
#   plugins/build-plugins.sh                            # stage for the image
#   plugins/build-plugins.sh --deploy root@HOST         # build everything, then install
#   plugins/build-plugins.sh --deploy root@HOST dm-Fuzz # build one, then install it
#   plugins/build-plugins.sh --update [name...]         # re-pin plugins.list to upstream HEAD
#   plugins/build-plugins.sh --list                     # show the manifest
#
# Note the departure from tools/*/build.sh, which take a bare trailing user@host:
# plugin names are positional here too, so the deploy host needs an explicit
# --deploy flag to stay unambiguous.
#
# WHY THIS LIVES OUTSIDE BUILDROOT: plugins go on the data partition, not in the
# image, so they can be added and removed without reflashing and they survive an
# A/B upgrade. /data/mod/lv2 is the only writable directory in LV2_PATH - both
# S65modhost and S66modui export LV2_PATH="/usr/lib/lv2:/data/mod/lv2".
#
# WHY THESE PLUGINS: every bundle carries modgui.ttl AND a modgui/ asset
# directory in-tree (pedal art, knob graphics, stylesheet, icon HTML), so mod-ui
# renders a real pedal instead of generic sliders. Same reason tools/modplugins/
# exists; that tree covers the C/C++ MOD repos, this one covers the Rust ones.
#
# +---------------------------------------------------------------------------+
# | TWO THINGS THAT WILL WASTE YOUR TIME IF YOU DO NOT KNOW THEM              |
# +---------------------------------------------------------------------------+
#
#  1. SEVEN OF THESE NEED NIGHTLY RUST. dm-SpaceEcho, dm-Reverb, dm-TubeScreamer,
#     dm-Rat, dm-BigMuff, dm-Fuzz and dm-Shredmaster open their DSP crate with
#     #![feature(portable_simd)]. Upstream's own Buildroot fragments deal with
#     this by flipping the default toolchain around the cargo call
#     (`rustup default nightly` ... `rustup default stable` in dm-spaceecho.mk).
#     We do not: ONE pinned dated nightly builds all of them, and nightly
#     compiles the stable-only crates perfectly well. The date is pinned because
#     a bare `nightly` will eventually stop compiling code this old.
#
#  2. ONE SHARED CARGO_TARGET_DIR FOR ALL OF THEM. These are separate cargo
#     workspaces that all depend on the same rust-lv2 fork. Without sharing, that
#     dependency and the std glue are rebuilt once per plugin and the tree costs
#     several GB. The cdylib package names are unique (dm_graindelay,
#     dm_space_echo, ...) so the outputs cannot collide.
#
# The link step goes through the same aarch64 gcc that built the rootfs
# (CARGO_TARGET_..._LINKER below), so the result is ABI-identical to the image by
# construction. The upstream .cargo/config.toml sets panic = "abort", which also
# keeps unwinder symbols out of the .so.
#
# The Rust toolchain is bootstrapped into plugins/build/rust with RUSTUP_HOME and
# CARGO_HOME pointed there, so ~/.rustup and ~/.cargo are never touched and
# `rm -rf plugins/build/rust` is a complete reset. It costs about 1 GB.

set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "${HERE}/.." && pwd)"
OUT="${ROOT}/Buildroot/build/output"
SYSROOT="${OUT}/staging"
CC="${OUT}/host/bin/aarch64-buildroot-linux-gnu-gcc"

MANIFEST="${HERE}/plugins.list"
WORK="${HERE}/build"
SRC="${WORK}/src"
STAGE="${WORK}/stage"
LOGS="${WORK}/logs"

export CARGO_TARGET_DIR="${WORK}/target"
export RUSTUP_HOME="${WORK}/rust/rustup"
export CARGO_HOME="${WORK}/rust/cargo"
CARGO="${CARGO_HOME}/bin/cargo"
RUSTUP="${CARGO_HOME}/bin/rustup"

RUST_TOOLCHAIN="nightly-2026-08-08"
RUST_TARGET="aarch64-unknown-linux-gnu"
RUSTUP_INIT_URL="https://static.rust-lang.org/rustup/dist/x86_64-unknown-linux-gnu/rustup-init"

DEVICE_LV2_DIR="/data/mod/lv2"

die() { echo "ERROR: $*" >&2; exit 1; }

# --- manifest --------------------------------------------------------------
# Fields are name / url / sha; blank lines and # comments are skipped. Read into
# three parallel arrays so the order of plugins.list is the order we build in.
NAMES=(); URLS=(); SHAS=()
read_manifest() {
    NAMES=(); URLS=(); SHAS=()
    [ -f "${MANIFEST}" ] || die "manifest not found: ${MANIFEST}"
    while read -r name url sha _rest; do
        case "${name}" in ''|'#'*) continue ;; esac
        [ -n "${url}" ] && [ -n "${sha}" ] || die "malformed line in plugins.list: ${name}"
        NAMES+=("${name}"); URLS+=("${url}"); SHAS+=("${sha}")
    done < "${MANIFEST}"
    [ "${#NAMES[@]}" -gt 0 ] || die "no plugins in ${MANIFEST}"
}

index_of() {
    local want="$1" i
    for i in "${!NAMES[@]}"; do
        [ "${NAMES[$i]}" = "${want}" ] && { echo "${i}"; return 0; }
    done
    return 1
}

# --- argument parsing ------------------------------------------------------
DEPLOY_HOST=""
DO_UPDATE=0
SELECTED=()

while [ $# -gt 0 ]; do
    case "$1" in
        --deploy) [ $# -ge 2 ] || die "--deploy needs a user@host"; DEPLOY_HOST="$2"; shift 2 ;;
        --update) DO_UPDATE=1; shift ;;
        --list)   read_manifest
                  for i in "${!NAMES[@]}"; do
                      printf '  %-22s %s\n' "${NAMES[$i]}" "${SHAS[$i]:0:12}"
                  done
                  exit 0 ;;
        -h|--help) sed -n '2,30p' "$0" | sed 's/^# \?//'; exit 0 ;;
        -*)       die "unknown option: $1" ;;
        *)        SELECTED+=("$1"); shift ;;
    esac
done

read_manifest

# Resolve the selection to manifest indices, failing loudly on a typo rather
# than silently building nothing.
PICKED=()
if [ "${#SELECTED[@]}" -eq 0 ]; then
    PICKED=("${!NAMES[@]}")
else
    for want in "${SELECTED[@]}"; do
        idx="$(index_of "${want}")" || die "no such plugin in plugins.list: ${want}"
        PICKED+=("${idx}")
    done
fi

# --- --update: re-pin plugins.list to upstream HEAD ------------------------
# git ls-remote, not the GitHub API: no rate limit and no auth. plugins.list is
# rewritten in place, preserving comments and column alignment.
if [ "${DO_UPDATE}" -eq 1 ]; then
    changed=0
    for i in "${PICKED[@]}"; do
        name="${NAMES[$i]}"; url="${URLS[$i]}"; old="${SHAS[$i]}"
        printf '  %-22s ' "${name}"
        new="$(git ls-remote "${url}" HEAD | cut -f1)"
        [ -n "${new}" ] || die "could not resolve HEAD of ${url}"
        if [ "${new}" = "${old}" ]; then
            echo "up to date (${old:0:12})"
        else
            echo "${old:0:12} -> ${new:0:12}"
            sed -i "s|${old}|${new}|" "${MANIFEST}"
            changed=$((changed + 1))
        fi
    done
    echo
    echo "re-pinned ${changed} plugin(s) in ${MANIFEST}"
    [ "${changed}" -eq 0 ] || echo "Rebuild and re-verify before committing the new pins."
    exit 0
fi

# --- preflight -------------------------------------------------------------
[ -x "${CC}" ]      || die "cross gcc not found: ${CC} (build the rootfs first)"
[ -d "${SYSROOT}" ] || die "staging sysroot missing: ${SYSROOT}"
for t in git curl file tar; do
    command -v "${t}" >/dev/null || die "missing host tool: ${t}"
done

mkdir -p "${SRC}" "${LOGS}"
rm -rf "${STAGE}"; mkdir -p "${STAGE}/lv2"

# --- toolchain bootstrap ---------------------------------------------------
if [ ! -x "${CARGO}" ]; then
    echo "Bootstrapping Rust ${RUST_TOOLCHAIN} into ${WORK}/rust (about 1 GB)..."
    mkdir -p "${RUSTUP_HOME}" "${CARGO_HOME}"
    curl -sL --fail -o "${WORK}/rustup-init" "${RUSTUP_INIT_URL}"
    chmod +x "${WORK}/rustup-init"
    "${WORK}/rustup-init" -y --no-modify-path --profile minimal \
        --default-toolchain "${RUST_TOOLCHAIN}" >"${LOGS}/rustup.log" 2>&1 \
        || { cat "${LOGS}/rustup.log" >&2; die "rustup-init failed"; }
    rm -f "${WORK}/rustup-init"
fi
"${RUSTUP}" toolchain install "${RUST_TOOLCHAIN}" --profile minimal \
    >>"${LOGS}/rustup.log" 2>&1
if ! "${RUSTUP}" target list --toolchain "${RUST_TOOLCHAIN}" --installed \
        | grep -qx "${RUST_TARGET}"; then
    echo "Adding Rust target ${RUST_TARGET}..."
    "${RUSTUP}" target add --toolchain "${RUST_TOOLCHAIN}" "${RUST_TARGET}" \
        >>"${LOGS}/rustup.log" 2>&1 || { cat "${LOGS}/rustup.log" >&2; die "rustup target add failed"; }
fi

# --- fetch at the pinned commit --------------------------------------------
# Fetch only when the pin is not already checked out, so a rebuild works offline.
echo
echo "Fetching sources:"
for i in "${PICKED[@]}"; do
    name="${NAMES[$i]}"; url="${URLS[$i]}"; sha="${SHAS[$i]}"
    dir="${SRC}/${name}"
    printf '  %-22s ' "${name}"
    if [ ! -d "${dir}/.git" ]; then
        rm -rf "${dir}"
        git clone -q "${url}" "${dir}" || die "clone failed: ${url}"
    fi
    if [ "$(git -C "${dir}" rev-parse HEAD 2>/dev/null || true)" = "${sha}" ]; then
        echo "${sha:0:12} (cached)"
        continue
    fi
    git -C "${dir}" fetch -q origin || die "fetch failed: ${url}"
    git -C "${dir}" checkout -q --detach "${sha}" || die "no such commit in ${name}: ${sha}"
    echo "${sha:0:12}"
done

# --- build and stage -------------------------------------------------------
# The bundle directory and the shared-object name are DERIVED, never hardcoded:
# the bundle is the single lv2/*.lv2 in the checkout, and the .so is whatever
# that bundle's manifest.ttl declares as lv2:binary. If upstream renames either,
# the build fails here instead of shipping a bundle whose TTL points at nothing.
echo
echo "Building for ${RUST_TARGET} with ${RUST_TOOLCHAIN}:"
built=0; failed=0
for i in "${PICKED[@]}"; do
    name="${NAMES[$i]}"
    dir="${SRC}/${name}"
    log="${LOGS}/${name}.log"
    printf '  %-22s ' "${name}"

    bundle="$(find "${dir}/lv2" -maxdepth 1 -name '*.lv2' -type d | head -1)"
    if [ -z "${bundle}" ]; then
        echo "FAILED (no lv2/*.lv2 bundle in checkout)"
        failed=$((failed + 1)); continue
    fi
    so="$(grep -o 'lv2:binary[[:space:]]*<[^>]*>' "${bundle}/manifest.ttl" \
          | head -1 | sed 's/.*<//; s/>//')"
    if [ -z "${so}" ]; then
        echo "FAILED (no lv2:binary in $(basename "${bundle}")/manifest.ttl)"
        failed=$((failed + 1)); continue
    fi

    if ! env CARGO_TARGET_AARCH64_UNKNOWN_LINUX_GNU_LINKER="${CC}" \
             "${CARGO}" "+${RUST_TOOLCHAIN}" build --release --locked \
                 --target "${RUST_TARGET}" \
                 --manifest-path "${dir}/lv2/Cargo.toml" \
             >"${log}" 2>&1; then
        echo "FAILED (see ${log})"
        failed=$((failed + 1)); continue
    fi

    artifact="${CARGO_TARGET_DIR}/${RUST_TARGET}/release/${so}"
    if [ ! -f "${artifact}" ]; then
        echo "FAILED (manifest.ttl wants ${so}, cargo did not produce it)"
        failed=$((failed + 1)); continue
    fi

    cp -r "${bundle}" "${STAGE}/lv2/"
    install -m 644 "${artifact}" "${STAGE}/lv2/$(basename "${bundle}")/${so}"
    echo "ok"
    built=$((built + 1))
done

echo
echo "built ${built} plugin(s), ${failed} failed"
[ "${built}" -gt 0 ] || die "nothing built"

# --- sanity check ----------------------------------------------------------
# Unlike the equivalent pass in tools/modplugins/build-plugins.sh this one GATES.
# A host-arch .so and a missing modgui are both silent at build time and only
# show up as "plugin does not load" / "generic sliders" on the device.
echo
printf '  %-24s %-11s %-7s %s\n' bundle arch modgui uri
bad=0
for b in "${STAGE}/lv2"/*.lv2; do
    [ -d "${b}" ] || continue
    so="$(find "${b}" -maxdepth 1 -name '*.so' | head -1)"
    arch="$(file -b "${so}" 2>/dev/null | grep -o 'ARM aarch64' || echo 'NOT-aarch64')"
    if [ -d "${b}/modgui" ] && [ -f "${b}/modgui.ttl" ]; then gui=yes; else gui=NO; fi
    # Skip the @prefix lines first, or the first URI in the file is lv2core#.
    uri="$(grep -v '^@prefix' "${b}/manifest.ttl" \
           | grep -o '<https\?://[^>]*>' | head -1 | tr -d '<>')"
    printf '  %-24s %-11s %-7s %s\n' "$(basename "${b}")" "${arch}" "${gui}" "${uri}"
    [ "${arch}" = "ARM aarch64" ] && [ "${gui}" = yes ] || bad=$((bad + 1))
done
[ "${bad}" -eq 0 ] || die "${bad} bundle(s) failed the arch/modgui check"

# --- deploy ----------------------------------------------------------------
# Untar over the top; never rm -rf the target. mod-ui writes user presets into
# /data/mod/lv2 as new bundles, so wiping it would destroy them.
if [ -n "${DEPLOY_HOST}" ]; then
    echo
    echo "Deploying to ${DEPLOY_HOST}:${DEVICE_LV2_DIR} ..."
    ssh -n "${DEPLOY_HOST}" "mkdir -p ${DEVICE_LV2_DIR}"
    tar cf - -C "${STAGE}/lv2" . | ssh "${DEPLOY_HOST}" "tar xf - -C ${DEVICE_LV2_DIR}"
    ssh -n "${DEPLOY_HOST}" \
        "ls ${DEVICE_LV2_DIR} | wc -l | xargs -I{} echo '  {} bundles now in ${DEVICE_LV2_DIR}'"
    echo
    echo "Restart both services so they rescan - mod-host first, because S66modui"
    echo "refuses to start while mod-host is down, and each builds its lilv world"
    echo "once at process start:"
    echo
    echo "    ssh ${DEPLOY_HOST} '/etc/init.d/S65modhost restart && /etc/init.d/S66modui restart'"
fi

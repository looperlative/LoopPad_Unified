#!/bin/sh
set -e

TARGET="$1"

# Create /data and /boot mountpoints (mounted at runtime via fstab)
mkdir -p "${TARGET}/data"
mkdir -p "${TARGET}/boot"

# /var subdirs: redirect log/run/lib to tmpfs via fstab; create empty dirs now
mkdir -p "${TARGET}/var/log" "${TARGET}/var/run" "${TARGET}/var/lock" "${TARGET}/var/lib"
mkdir -p "${TARGET}/dev/pts"

# /tmp: must be world-writable; fstab mounts it as tmpfs
rm -rf "${TARGET}/tmp"
mkdir -p "${TARGET}/tmp"
chmod 1777 "${TARGET}/tmp"

# Drop /home/looper into the image as an empty placeholder.
# The real content lives on /data/looper (created by S05firstboot).
mkdir -p "${TARGET}/home/looper"
chown -h 1000:1000 "${TARGET}/home/looper" 2>/dev/null || true

# Copy boot files to BINARIES_DIR so genimage/rpi-firmware can pick them up
cp "${BR2_EXTERNAL_LOOPPAD_JACK_PATH}/board/looppad_jack/cmdline.txt" \
   "${BINARIES_DIR}/cmdline.txt"

cp "${BR2_EXTERNAL_LOOPPAD_JACK_PATH}/board/looppad_jack/config.txt" \
   "${BINARIES_DIR}/config.txt"

# dhcpcd writes DNS servers to /etc/resolv.conf; rootfs is read-only, so
# redirect to /var/run which is tmpfs. dhcpcd recreates it at each boot.
ln -sf /var/run/resolv.conf "${TARGET}/etc/resolv.conf"

# Remove Buildroot's stock network init scripts. They compete with our own:
#   S41dhcpcd starts dhcpcd in manager mode across ALL interfaces with pidfile
#   /var/run/dhcpcd/pid, while S11ethernet runs a per-interface instance with
#   pidfile /var/run/dhcpcd/eth0.pid. Different pidfiles means neither detects
#   the other, so two DHCP clients race on eth0.
#   S40network only runs `ifup -a` over an /etc/network/interfaces that contains
#   nothing but lo.
rm -f "${TARGET}/etc/init.d/S41dhcpcd"
rm -f "${TARGET}/etc/init.d/S40network"

# dhcpcd lease files and resolv.conf fragments go to /var/db/dhcpcd (compiled-in
# path). Redirect to /var/run/dhcpcd which is on tmpfs (rootfs is ro).
mkdir -p "${TARGET}/var/db"
rm -rf "${TARGET}/var/db/dhcpcd"
ln -sf /var/run/dhcpcd "${TARGET}/var/db/dhcpcd"

# /etc/dropbear must be a symlink to /data/dropbear so Dropbear can write
# host keys to the writable data partition (rootfs is read-only at runtime).
rm -rf "${TARGET}/etc/dropbear"
ln -sf /data/dropbear "${TARGET}/etc/dropbear"

# /root/.ssh is a tmpfs mount point (see fstab); must exist as a real dir.
rm -rf "${TARGET}/root/.ssh"
mkdir -p "${TARGET}/root/.ssh"
chmod 700 "${TARGET}/root/.ssh"

# EVERYTHING in rootfs-overlay/ ends up in the image. That is obvious until the
# day you rename authorized_keys.root to authorized_keys.root.mine to build a
# release without your key in it, and ship your key anyway under a new name.
#
# So: /etc/ssh keeps exactly one file, the real authorized_keys.root, and every
# variant beside it is deleted. authorized_keys.root.example documents the
# mechanism for someone reading the source and has no business on a device.
#
# The real file is gitignored and exists only in a private build; S00mount
# handles its absence, and a release image simply has no baked-in key. Keep
# your spare copies OUTSIDE rootfs-overlay - board/looppad_jack/ is a good spot.
find "${TARGET}/etc/ssh" -maxdepth 1 -name 'authorized_keys.root.*' -delete 2>/dev/null || true


# Compile the LoopPad_Jack CS4270 device-tree overlay and install it into the
# rpi-firmware overlays directory so genimage copies it to the boot partition.
# The firmware applies it at boot via `dtoverlay=looppad-cs4270` in config.txt.
OVERLAY_SRC="${BR2_EXTERNAL_LOOPPAD_JACK_PATH}/board/looppad_jack/overlays/looppad-cs4270-overlay.dts"
OVERLAY_DIR="${BINARIES_DIR}/rpi-firmware/overlays"
mkdir -p "${OVERLAY_DIR}"
"${HOST_DIR}/bin/dtc" -@ -I dts -O dtb \
	-o "${OVERLAY_DIR}/looppad-cs4270.dtbo" "${OVERLAY_SRC}"
echo "post-build: compiled looppad-cs4270.dtbo"

# Drop the LV2 SDK example plugins. They are demos shipped with the lv2
# package (eg-fifths, eg-metro, eg-midigate, eg-params, eg-scope) and they
# appear in the mod-ui plugin browser as generic-looking effects that do
# nothing musically useful. Buildroot only passes -Dplugins=disabled under
# BR2_STATIC_LIBS, so with shared libraries they are always built.
#
# eg-amp is KEPT ON PURPOSE. It is a transparent unity-gain plugin and is the
# reference used by the capture-noise regression check documented in
# S60jackd:
#     /tmp/lv2chain -v http://lv2plug.in/plugins/eg-amp
# Removing it would silently break that check.
for eg in fifths metro midigate params scope; do
	rm -rf "${TARGET}/usr/lib/lv2/eg-${eg}.lv2"
done
echo "post-build: removed LV2 SDK example plugins (kept eg-amp)"

# ---------------------------------------------------------------------------
# The actual effects
# ---------------------------------------------------------------------------
# Without this the image contains ONE plugin. The other 25 bundles in
# /usr/lib/lv2 are LV2 *specification* bundles - atom, urid, units and friends -
# not effects, and eg-amp is a unity-gain test tone. A freshly flashed card came
# up with a working MOD stack and nothing to put in a pedalboard.
#
# These are cross-compiled outside Buildroot by the two scripts below, which
# stage into their own build directories; this copies whatever they produced
# into the image. They are built out-of-tree because they carry modgui (the MOD
# pedal UIs), which the Buildroot packages of the same plugins do not - and
# BR2_PACKAGE_MDA_LV2 / BR2_PACKAGE_SWH_LV2 must stay OFF, or the same URIs
# appear twice in the plugin browser.
#
#     tools/modplugins/build-plugins.sh    mda, swh, mod-distortion, mod-utilities
#     plugins/build-plugins.sh             davemollen's 20 Rust plugins
#
# THEY SHIP IN THE ROOTFS, NOT ON /data. The rootfs is read-only and versioned,
# so the plugin set moves atomically with an A/B upgrade, cannot be half-deleted
# by a full data partition, and survives restore-data.sh from an old backup.
# /data/mod/lv2 stays writable and stays in LV2_PATH, so users can still add
# their own without reflashing - that is the split: shipped set here, additions
# there.
LV2_STAGES="
${BR2_EXTERNAL_LOOPPAD_JACK_PATH}/../tools/modplugins/build/stage/lv2
${BR2_EXTERNAL_LOOPPAD_JACK_PATH}/../plugins/build/stage/lv2
"
lv2_installed=0
for stage in ${LV2_STAGES}; do
	[ -d "${stage}" ] || continue
	for bundle in "${stage}"/*.lv2; do
		[ -d "${bundle}" ] || continue
		rm -rf "${TARGET}/usr/lib/lv2/$(basename "${bundle}")"
		cp -r "${bundle}" "${TARGET}/usr/lib/lv2/"
		lv2_installed=$((lv2_installed + 1))
	done
done

if [ "${lv2_installed}" -eq 0 ]; then
	echo "post-build: WARNING - no cross-built LV2 plugins found."
	echo "post-build:   This image will contain eg-amp and nothing else."
	echo "post-build:   Build them first, then rebuild:"
	echo "post-build:     ./tools/modplugins/build-plugins.sh"
	echo "post-build:     ./plugins/build-plugins.sh"
else
	echo "post-build: installed ${lv2_installed} LV2 plugin bundles into /usr/lib/lv2"
fi

# A pedal UI for every plugin that came without one, which mod-ui would show as
# NO INTERFACE AVAILABLE. Here and not only in build-plugins.sh, so that eg-amp
# (from Buildroot's lv2 package) and an older stage are covered too.
python3 "${BR2_EXTERNAL_LOOPPAD_JACK_PATH}/../tools/modplugins/basic-modgui/apply.py" \
	"${TARGET}/usr/lib/lv2" || exit 1

# ---------------------------------------------------------------------------
# Looperlative's own plugins, for /data/mod/lv2
# ---------------------------------------------------------------------------
# The lv2lp1 pedal (prebuilt/lv2lp1.lv2) belongs on /data/mod/lv2, not in
# /usr/lib/lv2: it updates on its own cadence, and a plugin that is in both
# places shows up twice in the MOD browser.
#
# So the image carries it OUTSIDE LV2_PATH, in /usr/share/looppad/data-lv2, and
# S64datalv2 copies it into /data/mod/lv2 on the first boot of each new image -
# which is what makes every upgrade path (USB stick, upgrade-over-ssh,
# upgrade-sdcard, a fresh flash) deliver it. .stamp names the set; S64datalv2
# does nothing on a boot whose stamp it has already installed, so a bundle
# deployed by hand stays until the next image.
#
# Other pedals are not bundled: users install them from the Pedal Collection.
PREBUILT_DIR="${BR2_EXTERNAL_LOOPPAD_JACK_PATH}/../prebuilt"
DATA_LV2="${TARGET}/usr/share/looppad/data-lv2"
rm -rf "${DATA_LV2}"
mkdir -p "${DATA_LV2}"

# An aarch64 ELF has e_machine 183 (0xb7) at offset 18. A .so built for the PC
# loads nowhere and fails silently.
is_aarch64() {
	[ "$(od -An -tu2 -j18 -N2 "$1" 2>/dev/null | tr -d ' ')" = 183 ]
}

data_lv2_add() {    # <bundle dir> <where it came from>
	bundle="$1"; from="$2"; name="$(basename "${bundle}")"
	if [ ! -f "${bundle}/manifest.ttl" ]; then
		echo "post-build: WARNING - ${from}: ${name} has no manifest.ttl, skipped"
		return
	fi
	for so in $(find "${bundle}" -name '*.so'); do
		if ! is_aarch64 "${so}"; then
			echo "post-build: WARNING - ${from}: ${so#"${bundle}"/} is not aarch64, ${name} skipped"
			return
		fi
	done
	if [ -e "${DATA_LV2}/${name}" ]; then
		echo "post-build: WARNING - ${from}: a second ${name}, skipped"
		return
	fi
	cp -r "${bundle}" "${DATA_LV2}/${name}"
	echo "post-build: data-lv2: ${name}  (${from})"
}

data_lv2_add "${PREBUILT_DIR}/lv2lp1.lv2" prebuilt

# The stamp is the content: a rebuild with nothing changed installs nothing.
# Bundle names follow it, so S64datalv2 can drop one a later image stops shipping.
# Whatever the modes in this checkout, on the device anyone may read them.
chmod -R u=rwX,go=rX "${DATA_LV2}"
data_lv2_n="$(find "${DATA_LV2}" -mindepth 1 -maxdepth 1 -name '*.lv2' -type d | wc -l)"
if [ "${data_lv2_n}" -gt 0 ]; then
	(
		cd "${DATA_LV2}"
		find . -type f ! -name .stamp -print0 | LC_ALL=C sort -z \
			| xargs -0 sha256sum | sha256sum | cut -d' ' -f1
		ls -d *.lv2
	) > "${DATA_LV2}/.stamp"
fi
echo "post-build: ${data_lv2_n} bundles for /data/mod/lv2"

# Renamed in the overlay; an incremental build keeps the old file in the target.
# S71usbwatch replaced it, and looppad-rollback no longer has --watch.
rm -f "${TARGET}/etc/init.d/S71rollbackwatch"

# The USB stick upgrader (static armhf, runs here through CONFIG_COMPAT), for
# looppad-upgrade (stick upgrades to another release: the signature check, raw
# writes, pad LEDs and the tryboot reboot) and for looppad-rollback on cards
# migrated from LoopPad_OS. Source: tools/legacy-upgrade.
LPUPGRADE="${PREBUILT_DIR}/lpupgrade"
[ -f "${LPUPGRADE}" ] || { echo "post-build: ERROR - ${LPUPGRADE} is missing" >&2; exit 1; }
install -D -m 0755 "${LPUPGRADE}" "${TARGET}/usr/libexec/lpupgrade"
echo "post-build: installed /usr/libexec/lpupgrade (stick upgrades and rollback)"

echo "post-build: done"

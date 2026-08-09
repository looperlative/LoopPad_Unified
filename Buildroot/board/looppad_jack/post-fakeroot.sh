#!/bin/sh
set -e

TARGET="$1"

# Fix ownership of root's SSH files — overlay copies them as the build user
chown 0:0 "${TARGET}/root"
chown -R 0:0 "${TARGET}/root/.ssh"

# /etc/hostname must be a symlink to /data/config/hostname so the hostname
# can be changed at runtime without reflashing the read-only rootfs.
# Must run here (post-fakeroot), after target-finalize has written the file.
rm -f "${TARGET}/etc/hostname"
ln -sf /data/config/hostname "${TARGET}/etc/hostname"

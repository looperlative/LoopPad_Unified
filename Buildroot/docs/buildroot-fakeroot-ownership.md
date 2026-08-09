# Buildroot File Ownership: fakeroot vs. mkfs.ext4

## The Problem

All files in the generated ext4 rootfs image are owned by UID 1000 (the build
user). This includes files that Buildroot's device table explicitly sets to
UID 0, such as `/bin/busybox` (which should be setuid root, mode 4755).

## How Buildroot Is Supposed to Fix Ownership

Buildroot cannot build as root, so it uses `fakeroot` to simulate root
ownership during image creation. The sequence in the generated fakeroot script
(`output/build/buildroot-fs/ext2/fakeroot`) is:

1. `chown -h -R 0:0 <target>` — records UID 0 for every file in fakeroot's
   internal database (keyed by device+inode).
2. `makedevs -d full_devices_table.txt <target>` — applies per-file ownership
   and permission overrides from the device table, also via fakeroot.
3. `mkfs.ext4 -d <target> ...` — creates the ext4 image, calling `stat()` on
   each source file to read its metadata.

The intent: when `mkfs.ext4` calls `stat()`, fakeroot intercepts the call via
`LD_PRELOAD` and substitutes the recorded UID 0 from its database. The
resulting image should have root-owned files.

## Why It Fails

`fakeroot` uses `LD_PRELOAD` to inject `libfakeroot.so`, which intercepts libc
functions (`stat`, `lstat`, `fstatat`, `statx`, `chown`, etc.). This works when
programs call file-metadata functions through libc.

In **e2fsprogs 1.47.0** (shipped with Buildroot 2024.02), the `populate_fs`
function that reads the source directory was significantly rewritten. It now
opens directories with `openat()` using explicit file descriptors and retrieves
metadata via `fstatat()` through `libext2fs`'s internal `io_manager` abstraction
layer. The combination of explicit directory fds and the io_manager path causes
fakeroot's interception to not fire correctly — `mkfs.ext4` reads the real host
UID (1000) rather than fakeroot's recorded value.

### Empirical Evidence

- `lost+found` in the image has UID 0 — mkfs creates this entry itself.
- Every file populated from the source directory has UID 1000 — mkfs read
  the real host ownership.
- `/bin/busybox` has mode 0755 and UID 1000 despite the device table entry
  specifying mode 4755 (setuid) and UID 0. The device table entry was recorded
  by fakeroot but never seen by mkfs.

This is a known incompatibility between fakeroot and newer e2fsprogs. It affects
the entire image, not just specific files.

## Workaround: debugfs Post-Processing

Since `post-image.sh` runs after `mkfs.ext4` creates `rootfs.ext2`, we can use
`debugfs -w` to correct specific inode fields directly in the image before
`genimage` packages it into `sdcard.img`.

In `board/looppad_jack/post-image.sh`:

```sh
ROOTFS="${BINARIES_DIR}/rootfs.ext2"
${HOST_DIR}/sbin/debugfs -w -R "sif /root uid 0"      "${ROOTFS}"
${HOST_DIR}/sbin/debugfs -w -R "sif /root gid 0"      "${ROOTFS}"
${HOST_DIR}/sbin/debugfs -w -R "sif /root mode 040700" "${ROOTFS}"
```

`debugfs sif` (set inode field) modifies the inode metadata directly — no
fakeroot involved. This fixes `/root` ownership so that Dropbear will accept
SSH public key authentication for the root user.

Additional files requiring specific ownership should be added here as
discovered.

## Long-Term Solutions

### 1. Build Inside Docker as Root (Recommended)

The standard Buildroot community approach. Inside a Docker container the build
user is root (UID 0), so `mkfs.ext4 -d` reads UID 0 from the real filesystem
and writes it into the image. fakeroot becomes irrelevant.

```sh
docker run --rm -it \
  -v "$(pwd)":/work \
  -w /work/build \
  debian:bookworm \
  bash -c "apt-get update && apt-get install -y <build-deps> && \
           make O=../output looppad_jack_defconfig && make O=../output"
```

### 2. User Namespaces

`unshare --map-root-user` creates a user namespace where the current user
appears as root without Docker. Lighter weight but less portable across
distributions.

### 3. Switch to Yocto/OpenEmbedded

Yocto uses `pseudo` instead of fakeroot. Pseudo is purpose-built for build
systems and maintains compatibility with modern tools including newer e2fsprogs.
It is a heavier investment but eliminates this entire class of problem.

### 4. Downgrade e2fsprogs

The incompatibility was introduced in e2fsprogs 1.45+. Older Buildroot versions
used `genext2fs` which accepted a device table directly and never needed fakeroot
for ownership. Constraining the host e2fsprogs version is fragile and not
recommended.

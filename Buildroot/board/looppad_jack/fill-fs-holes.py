#!/usr/bin/env python3
"""Make every block an ext2/3/4 filesystem in sdcard.img uses REAL data.

    fill-fs-holes.py sdcard.img

sdcard.img is sparse (1.7 GiB apparent, ~380 MiB allocated), and
flash-sdcard.sh writes it with bmaptool, which copies only the allocated
ranges and leaves the rest of the card as it was. That is only safe if nothing
a filesystem relies on sits in a hole. mke2fs does not guarantee that: on a
regular file it leaves parts of the inode tables, the journal and the reserved
GDT blocks unwritten, as holes that read back as zeros from the file but as
whatever a reused card held before once only the mapped ranges are written.
fsck does not notice (it skips never-used inodes and a clean journal's body),
but /data is read-write, and "fsck is clean" is not "the blocks are zero".

So for each ext partition, take the blocks the filesystem's own bitmaps call in
use, and write explicit zeros into any of them that are holes. They become
allocated, bmaptool copies them, and the card holds exactly what the image
holds for every block either filesystem can see. Costs ~17 MiB of the ~380.

Blocks the bitmaps call free stay holes: their contents are never read. A
partition with no filesystem (slot B) is skipped; flash-sdcard.sh wipes its
signatures on the card instead.
"""

import os
import re
import struct
import subprocess
import sys
import tempfile

SECTOR = 512


def mbr_partitions(fd):
    mbr = os.pread(fd, SECTOR, 0)
    if mbr[510:512] != b"\x55\xaa":
        sys.exit("fill-fs-holes: no MBR signature")
    parts = []
    for i in range(4):
        e = mbr[446 + 16 * i: 446 + 16 * (i + 1)]
        ptype = e[4]
        start, count = struct.unpack("<II", e[8:16])
        if ptype and count:
            parts.append((i + 1, ptype, start * SECTOR, count * SECTOR))
    return parts


EXT_MAGIC_AT = 1024 + 56          # superblock s_magic, 0xEF53


def used_blocks(img, offset, size):
    """(block size, list of in-use bools) from dumpe2fs, or None if not ext.

    dumpe2fs runs on a sparse copy of the partition: the "image?offset=N" form
    worked with e2fsprogs 1.47.0 but 1.47.2 (Buildroot's host build, first in
    PATH under post-image.sh) refuses it, and a silent fallback here would
    leave holes in /data with nothing to say so.
    """
    with open(img, "rb") as f:
        f.seek(offset + EXT_MAGIC_AT)
        if f.read(2) != b"\x53\xef":
            return None
    fd = os.open(img, os.O_RDONLY)
    with tempfile.NamedTemporaryFile(prefix="fill-fs-holes.", suffix=".ext",
                                     dir=os.path.dirname(os.path.abspath(img))) as t:
        t.truncate(size)
        pos = offset
        for hs, he in holes(fd, offset, offset + size):
            copy_range(fd, t.fileno(), pos, hs, offset)
            pos = he
        copy_range(fd, t.fileno(), pos, offset + size, offset)
        t.flush()
        r = subprocess.run(["dumpe2fs", t.name], capture_output=True, text=True)
    os.close(fd)
    if r.returncode != 0:
        sys.exit(f"fill-fs-holes: dumpe2fs failed on an ext filesystem at "
                 f"offset {offset}:\n{r.stderr}")
    out = r.stdout
    bs = int(re.search(r"^Block size:\s+(\d+)", out, re.M).group(1))
    nblk = int(re.search(r"^Block count:\s+(\d+)", out, re.M).group(1))
    first = int(re.search(r"^First block:\s+(\d+)", out, re.M).group(1))
    used = bytearray(b"\x01") * nblk
    for b in range(first):
        used[b] = 0
    for m in re.finditer(r"^\s+Free blocks: (.*)$", out, re.M):
        for r_ in m.group(1).split(","):
            r_ = r_.strip()
            if not r_:
                continue
            a, _, b = r_.partition("-")
            a = int(a)
            b = int(b) if b else a
            used[a:b + 1] = bytes(b - a + 1)
    return bs, used


def copy_range(src, dst, start, end, base):
    """Copy src[start:end) to dst at start - base."""
    while start < end:
        buf = os.pread(src, min(end - start, 1 << 22), start)
        os.pwrite(dst, buf, start - base)
        start += len(buf)


def holes(fd, start, end):
    """Yield (hole_start, hole_end) byte ranges within [start, end)."""
    off = start
    while off < end:
        try:
            h = os.lseek(fd, off, os.SEEK_HOLE)
        except OSError:
            return
        if h >= end:
            return
        try:
            d = os.lseek(fd, h, os.SEEK_DATA)
        except OSError:      # ENXIO: hole runs to EOF
            d = end
        yield h, min(d, end)
        off = d


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    img = sys.argv[1]
    fd = os.open(img, os.O_RDWR)
    total = 0
    for num, ptype, off, size in mbr_partitions(fd):
        if ptype != 0x83:
            continue
        info = used_blocks(img, off, size)
        if info is None:
            print(f"fill-fs-holes: p{num}: no ext filesystem, skipped")
            continue
        bs, used = info
        filled = 0
        for hs, he in holes(fd, off, off + size):
            # Blocks wholly or partly inside this hole.
            b0 = (hs - off) // bs
            b1 = min((he - off + bs - 1) // bs, len(used))
            b = b0
            while b < b1:
                if not used[b]:
                    b += 1
                    continue
                e = b
                while e < b1 and used[e]:
                    e += 1
                # Clamp to the hole: the block's other bytes are already data.
                ws = max(off + b * bs, hs)
                we = min(off + e * bs, he)
                os.pwrite(fd, bytes(we - ws), ws)
                filled += we - ws
                b = e
        print(f"fill-fs-holes: p{num}: {filled // 1024} KiB of in-use holes zero-filled")
        total += filled
    print(f"fill-fs-holes: {total // 1024} KiB in all")
    os.fsync(fd)
    os.close(fd)


if __name__ == "__main__":
    main()

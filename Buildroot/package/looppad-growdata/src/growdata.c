/*
 * looppad-growdata - grow /data to fill the SD card.
 *
 * The release image ships /data (p4) at 128 MB. flash-sdcard.sh expands it on
 * the PC, but a card written with Raspberry Pi Imager or dd arrives as shipped,
 * so S00mount runs this right after mounting /data. Derived from grow_data.c in
 * the pusalp1 source, which did the same job on LoopPad_OS.
 *
 *   step 1   patch p4's size in the MBR, and tell the running kernel
 *            (BLKPG_RESIZE_PARTITION, which works on a mounted partition)
 *   step 2   grow the mounted ext4 (EXT4_IOC_RESIZE_FS, as resize2fs does)
 *
 * The steps are independent and both compare real sizes, so a run cut short by
 * a power loss is finished by the next boot, and on a card that is already full
 * size this reads a few sectors and exits. There is no "done" stamp: /data
 * backups get restored onto other cards, and a stamp would travel with them.
 *
 * NEVER ON A MIGRATED CARD. One upgraded from LoopPad_OS has /data on p3 with
 * rootfs slot B (p4) right behind it. Two independent checks refuse that: the
 * card must have no /boot/looppad-parts.txt, and /data must be p4 with every
 * other partition in front of it. Nothing here shrinks or moves anything.
 *
 * Exit status: 0 = /data is full size, or this card is not ours to grow;
 * 1 = something failed. S00mount ignores it; the message is for the console.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <linux/blkpg.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#ifndef EXT4_IOC_RESIZE_FS
#define EXT4_IOC_RESIZE_FS _IOW('f', 16, uint64_t)
#endif

#define SECTOR      512ULL
#define ALIGN       2048ULL                 /* end on a 1 MiB boundary */
#define SLACK       (64ULL * 1024 * 1024)   /* not worth growing for less */
#define DATA_PART   4
#define MBR_TABLE   446

static int say(int status, const char *what)
{
    fprintf(stderr, "growdata: %s%s%s\n", what,
            status && errno ? ": " : "", status && errno ? strerror(errno) : "");
    return status;
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}

static int sysfs_u64(const char *dir, const char *name, uint64_t *value)
{
    char path[128];
    unsigned long long v;
    FILE *f;
    int n;

    snprintf(path, sizeof(path), "%s/%s", dir, name);
    f = fopen(path, "r");
    if (!f)
        return -1;
    n = fscanf(f, "%llu", &v);
    fclose(f);
    *value = v;
    return n == 1 ? 0 : -1;
}

/* Size in bytes and block size of the ext4 on `part`, from its superblock.
 * Not statvfs, whose block count leaves out the metadata. */
static int ext4_size(const char *part, uint64_t *bytes, uint64_t *block)
{
    uint8_t sb[1024];
    int fd = open(part, O_RDONLY | O_CLOEXEC);
    ssize_t n;

    if (fd < 0)
        return -1;
    n = pread(fd, sb, sizeof(sb), 1024);
    close(fd);
    if (n != (ssize_t)sizeof(sb) || sb[0x38] != 0x53 || sb[0x39] != 0xef ||
        get32(sb + 0x18) > 6) {
        errno = EINVAL;
        return -1;
    }
    *block = 1024ULL << get32(sb + 0x18);
    *bytes = get32(sb + 0x04);
    if (get32(sb + 0x60) & 0x80)            /* INCOMPAT_64BIT */
        *bytes |= (uint64_t)get32(sb + 0x150) << 32;
    *bytes *= *block;
    return 0;
}

int main(void)
{
    struct stat root, boot, data;
    char sys[64], link[512], disk[300], part[300], *s;
    uint64_t partno, start, size, disk_bytes, want, fs_bytes, block;
    uint8_t mbr[SECTOR], *e;
    ssize_t n;
    int fd, i;

    /* --- Is this a card we may touch? ------------------------------------ */

    if (stat("/", &root) || stat("/boot", &boot) || stat("/data", &data))
        return say(1, "cannot stat /, /boot or /data");
    errno = 0;
    if (data.st_dev == root.st_dev)
        return say(1, "/data is not mounted");
    /* Unmounted, /boot could not tell us that this is a migrated card. */
    if (boot.st_dev == root.st_dev)
        return say(1, "/boot is not mounted, leaving /data as it is");
    if (access("/boot/looppad-parts.txt", F_OK) == 0)
        return 0;                           /* migrated from LoopPad_OS */
    if (errno != ENOENT)
        return say(1, "cannot check /boot/looppad-parts.txt");
    errno = 0;

    snprintf(sys, sizeof(sys), "/sys/dev/block/%u:%u",
             major(data.st_dev), minor(data.st_dev));
    if (sysfs_u64(sys, "partition", &partno) || sysfs_u64(sys, "start", &start) ||
        sysfs_u64(sys, "size", &size))
        return say(1, "cannot read /data's partition from sysfs");
    if (partno != DATA_PART)
        return say(0, "/data is not partition 4, leaving it as it is");

    /* The link ends in <disk>/<partition>, e.g. .../block/mmcblk0/mmcblk0p4 */
    n = readlink(sys, link, sizeof(link) - 1);
    if (n <= 0)
        return say(1, "cannot find /data's disk");
    link[n] = '\0';
    s = strrchr(link, '/');
    if (!s)
        return say(1, "cannot find /data's disk");
    snprintf(part, sizeof(part), "/dev/%.255s", s + 1);
    *s = '\0';
    s = strrchr(link, '/');
    if (!s)
        return say(1, "cannot find /data's disk");
    snprintf(disk, sizeof(disk), "/dev/%.255s", s + 1);

    /* --- Step 1: the partition ------------------------------------------- */

    fd = open(disk, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return say(1, "cannot open the disk");
    if (pread(fd, mbr, sizeof(mbr), 0) != (ssize_t)sizeof(mbr) ||
        ioctl(fd, BLKGETSIZE64, &disk_bytes))
        return say(1, "cannot read the disk");
    errno = 0;
    if (mbr[510] != 0x55 || mbr[511] != 0xaa)
        return say(1, "no MBR, leaving the card alone");

    e = mbr + MBR_TABLE + (DATA_PART - 1) * 16;
    if (e[4] != 0x83 || get32(e + 8) != start)
        return say(1, "partition table does not match the kernel's");
    for (i = 0; i < DATA_PART - 1; i++) {
        const uint8_t *o = mbr + MBR_TABLE + i * 16;

        if (o[4] == 0x05 || o[4] == 0x0f || o[4] == 0xee ||
            (uint64_t)get32(o + 8) + get32(o + 12) > start)
            return say(1, "/data is not last on the card, leaving it as it is");
    }

    want = disk_bytes / SECTOR;
    if (want - start > UINT32_MAX)
        want = start + UINT32_MAX;          /* MBR limit */
    want = want / ALIGN * ALIGN;
    want = want > start ? want - start : 0;

    /* A table already bigger than the kernel's idea of it (a BLKPG that
     * failed, say) is left for the kernel to pick up at the next boot. */
    if (get32(e + 12) == size && want > size && (want - size) * SECTOR >= SLACK) {
        struct blkpg_partition p = {
            .start = start * SECTOR, .length = want * SECTOR, .pno = DATA_PART,
        };
        struct blkpg_ioctl_arg a = {
            .op = BLKPG_RESIZE_PARTITION, .datalen = sizeof(p), .data = &p,
        };

        fprintf(stderr, "growdata: growing the data partition from %llu to %llu MB\n",
                (unsigned long long)size / 2048, (unsigned long long)want / 2048);
        put32(e + 12, want);
        e[5] = 0xfe; e[6] = 0xff; e[7] = 0xff;      /* end: beyond CHS */
        if (pwrite(fd, mbr, sizeof(mbr), 0) != (ssize_t)sizeof(mbr) || fsync(fd))
            return say(1, "cannot write the partition table");
        if (ioctl(fd, BLKPG, &a))
            return say(1, "the new size takes effect at the next boot");
        size = want;
    }
    close(fd);

    /* --- Step 2: the filesystem ------------------------------------------ */

    if (ext4_size(part, &fs_bytes, &block))
        return say(1, "cannot read /data's superblock");
    if (fs_bytes + SLACK > size * SECTOR)
        return 0;

    fprintf(stderr, "growdata: growing /data from %llu to %llu MB\n",
            (unsigned long long)fs_bytes >> 20, (unsigned long long)size / 2048);
    want = size * SECTOR / block;
    fd = open("/data", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0 || ioctl(fd, EXT4_IOC_RESIZE_FS, &want) || syncfs(fd))
        return say(1, "cannot grow /data");
    close(fd);
    return say(0, "done");
}

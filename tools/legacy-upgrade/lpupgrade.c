/*
 * lpupgrade - stage 1 of the LoopPad_OS -> unified LoopPad OS upgrade.
 *
 * HOW IT GETS RUN. A device in the field runs LoopPad_OS and its pusalp1, and
 * the only update path it has is pusalp1's own USB app updater
 * (V3.26 and later): any rpi_lp1_<ver>.bin on a stick whose version differs
 * from the running one is unpacked and its install/pusalp1 copied over
 * /data/bin/pusalp1, then the device reboots. The release ships this program
 * as that install/pusalp1, in rpi_lp1_9_99.bin. After the reboot LoopPad_OS's
 * S90pusalp1 starts it, as root, in /data/LP1, with no arguments.
 *
 * WHAT IT DOES. It owns the pad LEDs for the whole upgrade (pusalp1's own
 * pad_led.c driver, so the owner sees progress on the device itself), checks
 * the payload on the stick against a signed manifest, copies the small parts of
 * it to /tmp (so pulling the stick cannot kill the script half way), then runs
 * upgrade.sh from there; it does the actual work and reports progress back
 * through a FIFO by calling this program again ("lpupgrade led ..."). The few
 * things a shell on LoopPad_OS cannot do reliably are subcommands here: MBR
 * edits, raw writes and the tryboot reboot.
 *
 * THE OWNER NEVER NEEDS ANYTHING BUT THE STICK AND THE POWER SWITCH. Whatever
 * happens, the device ends up running a working LP1 app again:
 *
 *   - The app updater that started us overwrote /data/bin/pusalp1 and kept no
 *     copy. So this binary carries a LoopPad_OS pusalp1 inside it (appended by
 *     build.sh, see EMBEDDED APP) and puts it back on every way out that does
 *     not end in the new OS.
 *   - No stick, or a stick without looppad-upgrade/, for WAIT_SECONDS: give up.
 *     Without a stick, restore the app and reboot. With one, show red and wait
 *     for it to be pulled first - rebooting with it still in would only get the
 *     upgrader installed again.
 *   - Any failure: red, app restored, reboot once the stick is out.
 *
 *   lpupgrade                       the upgrader (as started by S90pusalp1)
 *   lpupgrade led wait|step N|danger on|off|fail N|success
 *   lpupgrade ledd                  only the LEDs, driven through the FIFO, until
 *                                   SIGTERM (the new OS's rollback uses this)
 *   lpupgrade extract-app DST       write the embedded LoopPad_OS pusalp1 to DST
 *   lpupgrade verify DIR            check DIR/manifest.txt, .sig and every file
 *   lpupgrade mbr show DISK         partition table, one line per entry
 *   lpupgrade mbr add4 DISK START SECTORS     create entry 4 (type 0x83)
 *   lpupgrade mbr del4 DISK         clear entry 4
 *   lpupgrade write-at DISK SECTOR BYTES S0 S1 < data   raw write, LEDs S0..S1
 *   lpupgrade sha-at DISK SECTOR BYTES                  sha256 read back
 *   lpupgrade reboot-tryboot        sync and reboot "0 tryboot"
 *   lpupgrade reboot                sync and reboot
 *
 * Built static for armhf (tools/legacy-upgrade/build.sh), so it depends on
 * nothing on the old rootfs but the kernel.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <dirent.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/syscall.h>
#include <linux/reboot.h>
#include <libtomcrypt/tomcrypt.h>

#include "pad_led.h"
#include "bcmhw.h"
#include "publickey.h"

/*
 * libtommath calls getrandom(), which the static glibc
 * 2.21 of the Linaro armhf toolchain does not have. LoopPad_OS's kernel does,
 * so go straight to the syscall. Weak, so a newer libc's own wins.
 */
#ifndef SYS_getrandom
#if defined(__arm__)
#define SYS_getrandom 384
#elif defined(__aarch64__)
#define SYS_getrandom 278
#endif
#endif
__attribute__((weak)) ssize_t getrandom(void *buf, size_t len, unsigned int flags)
{
    return syscall(SYS_getrandom, buf, len, flags);
}

#define FIFO_PATH       "/tmp/lpupgrade.fifo"
#define SELF_COPY       "/tmp/lpupgrade"
#define PERSIST_LOG     "/data/log/lpupgrade.log"
#define USB_MNT         "/tmp/lpu-usb"
#define PAYLOAD_DIR     USB_MNT "/looppad-upgrade"
#define RESTORE_BIN     "/data/bin/pusalp1.restore"
#define APP_BIN         "/data/bin/pusalp1"
#define STATE_FILE      "/data/.lpupgrade-state"
#define STICK_SETTLE_SECONDS 30   /* USB enumeration after power-on */
#define RUN_DIR         "/tmp/lpu-run"
#define ROOTFS_FILE     "rootfs.ext2.gz"   /* streamed from the stick, not copied */
#define WAIT_SECONDS    180

/*
 * EMBEDDED APP. build.sh appends a LoopPad_OS pusalp1 to this binary, then this
 * trailer as the very last bytes of the file:
 */
#define APP_MAGIC       "LPUAPP01"
struct app_trailer {
    char          magic[8];
    unsigned char length[4];        /* little endian */
    unsigned char sha256[32];
};

/* Same obfuscation as pusalp1's flash_public_key(). */
static const unsigned char keymodifier[4] = { 0x55, 0xa5, 0xaa, 0x5a };

/* ------------------------------------------------------------------------ */
/* Logging: stdout is LoopPad_OS's /var/log/pusalp1.log.                     */

static void lpu_log(const char *fmt, ...)
{
    va_list ap;
    time_t t = time(NULL);
    char ts[32];

    strftime(ts, sizeof(ts), "%H:%M:%S", localtime(&t));
    printf("lpupgrade %s: ", ts);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);

    /*
     * LoopPad_OS's S90 sends stdout to /dev/null, so keep a copy on /data as
     * well; a failure in the field is otherwise invisible.
     */
    FILE *fp = fopen(PERSIST_LOG, "a");
    if (fp)
    {
        fprintf(fp, "lpupgrade %s: ", ts);
        va_start(ap, fmt);
        vfprintf(fp, fmt, ap);
        va_end(ap);
        fprintf(fp, "\n");
        fclose(fp);
    }
}

/* ------------------------------------------------------------------------ */
/* LEDs                                                                      */
/*
 * The 16 pads, index i = row * 4 + col, light up in reading order.
 *
 *   wait      the four corners blink amber: insert the USB stick
 *   step N    pads 0..N-1 solid, pad N blinking: work in progress. Blue, or
 *             AMBER while "danger" is on - the card is being written and power
 *             must not be removed (it is safe, but the upgrade has to start
 *             over).
 *   fail N    every pad dim red, pad N blinking bright red. Nothing has been
 *             changed that the old OS cannot boot from; remove the stick and
 *             the device restarts on LoopPad_OS.
 *   success   every pad green, just before the reboot into the new OS.
 */

enum led_mode { LED_OFF, LED_WAIT, LED_STEP, LED_FAIL, LED_SUCCESS };

static pthread_mutex_t led_lock = PTHREAD_MUTEX_INITIALIZER;
static enum led_mode led_mode = LED_OFF;
static int led_n = 0;
static int led_danger = 0;
static int leds_ok = 0;

static void led_render(void)
{
    if (!leds_ok)
        return;

    for (int i = 0; i < 16; i++)
    {
        int col = i % 4, row = i / 4;
        int r = 0, g = 0, b = 0, blink = 0;

        switch (led_mode)
        {
        case LED_OFF:
            break;
        case LED_WAIT:
            if (i == 0 || i == 3 || i == 12 || i == 15)
            {
                r = 2; g = 1; blink = 1;
            }
            break;
        case LED_STEP:
            if (i <= led_n)
            {
                if (led_danger) { r = 2; g = 1; } else { b = 2; }
                blink = (i == led_n);
            }
            break;
        case LED_FAIL:
            r = (i == led_n) ? 2 : 1;
            blink = (i == led_n);
            break;
        case LED_SUCCESS:
            g = 2;
            break;
        }
        pad_led_set_color(col, row, r, g, b, blink);
    }
}

static void led_set(enum led_mode mode, int n)
{
    pthread_mutex_lock(&led_lock);
    led_mode = mode;
    if (n < 0) n = 0;
    if (n > 15) n = 15;
    led_n = n;
    led_render();
    pthread_mutex_unlock(&led_lock);
}

static void led_command(char *line)
{
    char *nl = strchr(line, '\n');
    if (nl) *nl = 0;

    if (strcmp(line, "wait") == 0)
        led_set(LED_WAIT, 0);
    else if (strncmp(line, "step ", 5) == 0)
        led_set(LED_STEP, atoi(line + 5));
    else if (strncmp(line, "fail ", 5) == 0)
        led_set(LED_FAIL, atoi(line + 5));
    else if (strcmp(line, "success") == 0)
        led_set(LED_SUCCESS, 0);
    else if (strcmp(line, "danger on") == 0 || strcmp(line, "danger off") == 0)
    {
        pthread_mutex_lock(&led_lock);
        led_danger = (line[8] == 'n');
        led_render();
        pthread_mutex_unlock(&led_lock);
    }
}

/* Reads LED commands from the FIFO forever. */
static void *fifo_thread(void *arg)
{
    (void) arg;
    char line[64];

    /*
     * O_RDWR, not O_RDONLY: holding a write end ourselves means the FIFO always
     * has a reader (so "lpupgrade led", which opens O_NONBLOCK, never misses)
     * and never reports EOF between writers.
     */
    for (;;)
    {
        int fd = open(FIFO_PATH, O_RDWR);
        FILE *fp = fd >= 0 ? fdopen(fd, "r") : NULL;
        if (fp == NULL)
        {
            if (fd >= 0) close(fd);
            sleep(1);
            continue;
        }
        while (fgets(line, sizeof(line), fp) != NULL)
            led_command(line);
        fclose(fp);
    }
    return NULL;
}

static void leds_init(void)
{
    if (bcmhw_init() < 0)
    {
        lpu_log("no BCM hardware access - continuing without LEDs");
        return;
    }
    if (pad_led_init() < 0 || pad_led_start() < 0)
    {
        lpu_log("pad LED driver failed to start - continuing without LEDs");
        return;
    }
    leds_ok = 1;
}

/* "lpupgrade led ..." - hand one command to the running upgrader. */
static int cmd_led(int argc, char **argv)
{
    char line[64];

    if (argc < 1)
        return 2;
    snprintf(line, sizeof(line), "%s%s%s\n", argv[0],
             argc > 1 ? " " : "", argc > 1 ? argv[1] : "");

    int fd = open(FIFO_PATH, O_WRONLY | O_NONBLOCK);
    if (fd < 0)
        return 0;       /* no upgrader listening: progress is cosmetic */
    if (write(fd, line, strlen(line)) < 0) { /* ignore */ }
    close(fd);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Manifest verification                                                     */
/*
 * looppad-upgrade/manifest.txt:
 *     VERSION <version>
 *     FILE <sha256 hex> <size> <path relative to the directory>
 *     ...
 * looppad-upgrade/manifest.sig: RSA-PSS (SHA-256, salt 8) over manifest.txt,
 * made with Looperlative's private key - the same key and scheme pusalp1's
 * signed app updates use (tools/upgradesign, flash_process_upgrade()).
 */

static int crypto_ready = 0;

static void crypto_init(void)
{
    if (crypto_ready)
        return;
    /* Same order as pusalp1's flash_license_thread(): the hash registry
     * (chc) wants AES registered first. */
    register_all_ciphers();
    register_all_hashes();
    crypt_mp_init("ltm");
    crypto_ready = 1;
}

static unsigned char *read_file(const char *path, long *len, long max)
{
    FILE *fp = fopen(path, "rb");
    if (fp == NULL)
        return NULL;
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (n < 0 || n > max)
    {
        fclose(fp);
        return NULL;
    }
    unsigned char *buf = malloc(n + 1);
    if (buf == NULL || fread(buf, 1, n, fp) != (size_t) n)
    {
        free(buf);
        fclose(fp);
        return NULL;
    }
    buf[n] = 0;
    fclose(fp);
    *len = n;
    return buf;
}

static int sha256_file(const char *path, unsigned char out[32], long long *size)
{
    hash_state md;
    static unsigned char buf[1 << 16];
    FILE *fp = fopen(path, "rb");
    if (fp == NULL)
        return -1;

    sha256_init(&md);
    *size = 0;
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0)
    {
        sha256_process(&md, buf, n);
        *size += n;
    }
    int err = ferror(fp);
    fclose(fp);
    if (err)
        return -1;
    sha256_done(&md, out);
    return 0;
}

static int verify_signature(const unsigned char *msg, long msglen,
                            const unsigned char *sig, long siglen)
{
    unsigned char key[sizeof(publickey)];
    unsigned char hash[32];
    unsigned long hashlen = sizeof(hash);
    rsa_key rsa;
    int stat = 0;
    int hash_num = find_hash("sha256");

    for (size_t i = 0; i < sizeof(publickey); i++)
        key[i] = publickey[i] ^ keymodifier[i % 4];

    if (hash_memory(hash_num, msg, msglen, hash, &hashlen) != CRYPT_OK)
        return -1;
    if (rsa_import(key, sizeof(key), &rsa) != CRYPT_OK)
        return -1;
    int err = rsa_verify_hash(sig, siglen, hash, hashlen, hash_num, 8, &stat, &rsa);
    rsa_free(&rsa);
    return (err == CRYPT_OK && stat == 1) ? 0 : -1;
}

/*
 * Returns 0 if the manifest is signed and every listed file matches. progress
 * is called per file so the LEDs move during the long rootfs hash. skip names
 * one file that is allowed to be absent (the rootfs, when checking the /tmp
 * copies of the rest).
 */
static int verify_dir(const char *dir, void (*progress)(int), const char *skip)
{
    char path[512];
    long mlen, slen;

    crypto_init();

    snprintf(path, sizeof(path), "%s/manifest.txt", dir);
    unsigned char *manifest = read_file(path, &mlen, 1 << 20);
    snprintf(path, sizeof(path), "%s/manifest.sig", dir);
    unsigned char *sig = read_file(path, &slen, 4096);
    if (manifest == NULL || sig == NULL)
    {
        lpu_log("verify: %s has no manifest.txt / manifest.sig", dir);
        return -1;
    }
    if (verify_signature(manifest, mlen, sig, slen) != 0)
    {
        lpu_log("verify: manifest signature is NOT valid");
        return -1;
    }
    lpu_log("verify: manifest signature good");

    int files = 0, bad = 0;
    char *save = NULL;
    for (char *line = strtok_r((char *) manifest, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save))
    {
        char hex[65], rel[256];
        long long want_size, size;
        unsigned char sum[32];
        char got[65];

        if (strncmp(line, "FILE ", 5) != 0)
            continue;
        if (sscanf(line + 5, "%64s %lld %255s", hex, &want_size, rel) != 3 ||
            strstr(rel, "..") != NULL || rel[0] == '/')
        {
            lpu_log("verify: malformed line: %s", line);
            bad++;
            continue;
        }
        if (skip && strcmp(rel, skip) == 0)
            continue;
        snprintf(path, sizeof(path), "%s/%s", dir, rel);
        if (sha256_file(path, sum, &size) != 0)
        {
            lpu_log("verify: cannot read %s", rel);
            bad++;
            continue;
        }
        for (int i = 0; i < 32; i++)
            sprintf(got + 2 * i, "%02x", sum[i]);
        if (size != want_size || strcmp(got, hex) != 0)
        {
            lpu_log("verify: %s does NOT match (size %lld/%lld)", rel, size, want_size);
            bad++;
            continue;
        }
        files++;
        if (progress)
            progress(files);
    }
    free(manifest);
    free(sig);

    if (bad || files == 0)
        return -1;
    lpu_log("verify: %d files good", files);
    return 0;
}

static int cmd_verify(int argc, char **argv)
{
    if (argc < 1)
        return 2;
    int r = verify_dir(argv[0], NULL, NULL);
    printf("%s\n", r == 0 ? "OK" : "FAILED");
    return r == 0 ? 0 : 1;
}

/* ------------------------------------------------------------------------ */
/* Raw writes at a sector offset                                             */
/*
 * Slot B goes into space that is not (yet) a partition the running kernel
 * knows about, and its start need not be 1 MiB aligned (it is wherever
 * LoopPad_OS's grow_data stopped), so busybox dd would have to do it 512 bytes
 * per syscall. These do it with big buffers and move the LEDs as they go.
 */

static char hexbuf[65];

static const char *hex32(const unsigned char sum[32])
{
    for (int i = 0; i < 32; i++)
        sprintf(hexbuf + 2 * i, "%02x", sum[i]);
    return hexbuf;
}

/* write-at DISK START_SECTOR EXPECTED_BYTES STEP_FIRST STEP_LAST < data
 * Prints "<sha256> <bytes>" of what was written. */
static int cmd_write_at(int argc, char **argv)
{
    static unsigned char buf[1 << 20];
    hash_state md;
    unsigned char sum[32];

    if (argc < 5)
        return 2;
    crypto_init();
    off_t off = (off_t) strtoull(argv[1], NULL, 0) * 512;
    long long expect = strtoll(argv[2], NULL, 0);
    int s0 = atoi(argv[3]), s1 = atoi(argv[4]);

    int fd = open(argv[0], O_WRONLY);
    if (fd < 0)
    {
        perror("write-at: open");
        return 1;
    }
    sha256_init(&md);
    long long total = 0;
    int last_step = -1;
    for (;;)
    {
        size_t have = 0;
        ssize_t n;
        /* Fill the buffer completely (pipes deliver short reads). */
        while (have < sizeof(buf) && (n = read(0, buf + have, sizeof(buf) - have)) > 0)
            have += n;
        if (have == 0)
            break;
        if (pwrite(fd, buf, have, off + total) != (ssize_t) have)
        {
            perror("write-at: write");
            close(fd);
            return 1;
        }
        sha256_process(&md, buf, have);
        total += have;
        if (expect > 0)
        {
            int step = s0 + (int) ((long long) (s1 - s0 + 1) * total / (expect + 1));
            if (step > s1) step = s1;
            if (step != last_step)
            {
                char a[16];
                char *av[2] = { "step", a };
                snprintf(a, sizeof(a), "%d", step);
                cmd_led(2, av);
                last_step = step;
            }
        }
    }
    if (fsync(fd) != 0)
    {
        perror("write-at: fsync");
        close(fd);
        return 1;
    }
    close(fd);
    sha256_done(&md, sum);
    printf("%s %lld\n", hex32(sum), total);
    return 0;
}

/* sha-at DISK START_SECTOR BYTES - read back from the card, not the page cache. */
static int cmd_sha_at(int argc, char **argv)
{
    static unsigned char buf[1 << 20];
    hash_state md;
    unsigned char sum[32];

    if (argc < 3)
        return 2;
    crypto_init();
    off_t off = (off_t) strtoull(argv[1], NULL, 0) * 512;
    long long left = strtoll(argv[2], NULL, 0);

    sync();
    int dc = open("/proc/sys/vm/drop_caches", O_WRONLY);
    if (dc >= 0)
    {
        if (write(dc, "3\n", 2) < 0) { /* best effort */ }
        close(dc);
    }
    int fd = open(argv[0], O_RDONLY);
    if (fd < 0)
    {
        perror("sha-at: open");
        return 1;
    }
    posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
    sha256_init(&md);
    long long pos = 0;
    while (left > 0)
    {
        size_t want = left < (long long) sizeof(buf) ? (size_t) left : sizeof(buf);
        ssize_t n = pread(fd, buf, want, off + pos);
        if (n <= 0)
        {
            perror("sha-at: read");
            close(fd);
            return 1;
        }
        sha256_process(&md, buf, n);
        pos += n;
        left -= n;
    }
    close(fd);
    sha256_done(&md, sum);
    printf("%s %lld\n", hex32(sum), pos);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* MBR                                                                       */

static unsigned int get_le32(const unsigned char *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned int) p[3] << 24);
}

static void put_le32(unsigned char *p, unsigned int v)
{
    p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}

static int mbr_read(const char *disk, unsigned char mbr[512])
{
    int fd = open(disk, O_RDONLY);
    if (fd < 0 || pread(fd, mbr, 512, 0) != 512)
    {
        if (fd >= 0) close(fd);
        return -1;
    }
    close(fd);
    return (mbr[510] == 0x55 && mbr[511] == 0xaa) ? 0 : -1;
}

static int mbr_write(const char *disk, const unsigned char mbr[512])
{
    int fd = open(disk, O_WRONLY);
    if (fd < 0)
        return -1;
    int ok = pwrite(fd, mbr, 512, 0) == 512 && fsync(fd) == 0;
    close(fd);
    return ok ? 0 : -1;
}

/* One line per entry: "N TYPE START SECTORS" (type in hex, 0 = unused). */
static int cmd_mbr(int argc, char **argv)
{
    unsigned char mbr[512];

    if (argc < 2)
        return 2;
    if (mbr_read(argv[1], mbr) != 0)
    {
        fprintf(stderr, "mbr: cannot read an MBR from %s\n", argv[1]);
        return 1;
    }

    if (strcmp(argv[0], "show") == 0)
    {
        for (int i = 0; i < 4; i++)
        {
            const unsigned char *e = mbr + 446 + 16 * i;
            printf("%d %02x %u %u\n", i + 1, e[4], get_le32(e + 8), get_le32(e + 12));
        }
        return 0;
    }

    unsigned char *e4 = mbr + 446 + 16 * 3;

    if (strcmp(argv[0], "del4") == 0)
    {
        memset(e4, 0, 16);
        return mbr_write(argv[1], mbr) == 0 ? 0 : 1;
    }

    if (strcmp(argv[0], "add4") == 0 && argc >= 4)
    {
        unsigned long long start = strtoull(argv[2], NULL, 0);
        unsigned long long count = strtoull(argv[3], NULL, 0);

        if (count == 0 || start + count > 0xffffffffULL)
            return 1;
        /* Refuse to overlap any of entries 1-3. */
        for (int i = 0; i < 3; i++)
        {
            const unsigned char *e = mbr + 446 + 16 * i;
            unsigned long long s = get_le32(e + 8), n = get_le32(e + 12);
            if (e[4] == 0 || n == 0)
                continue;
            if (start < s + n && s < start + count)
            {
                fprintf(stderr, "mbr: new entry 4 overlaps entry %d\n", i + 1);
                return 1;
            }
        }
        memset(e4, 0, 16);
        /* CHS fields: the "use LBA" placeholder, as every modern tool writes. */
        e4[1] = 0xfe; e4[2] = 0xff; e4[3] = 0xff;
        e4[4] = 0x83;
        e4[5] = 0xfe; e4[6] = 0xff; e4[7] = 0xff;
        put_le32(e4 + 8, (unsigned int) start);
        put_le32(e4 + 12, (unsigned int) count);
        return mbr_write(argv[1], mbr) == 0 ? 0 : 1;
    }

    return 2;
}

/* ------------------------------------------------------------------------ */
/* Reboot                                                                    */

static void do_reboot(int tryboot)
{
    sync();
    sleep(1);
    sync();
    if (tryboot)
    {
        /*
         * The Raspberry Pi firmware driver reads the restart command: with
         * "tryboot" in it, the bootloader loads tryboot.txt instead of
         * config.txt for the next boot only - the same as `reboot '0 tryboot'`.
         */
        syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
                LINUX_REBOOT_CMD_RESTART2, "0 tryboot");
        lpu_log("tryboot reboot refused (%s); plain reboot", strerror(errno));
    }
    reboot(RB_AUTOBOOT);
}

/* ------------------------------------------------------------------------ */
/* The upgrader                                                              */

static int run(const char *cmd)
{
    int r = system(cmd);
    return (r != -1 && WIFEXITED(r)) ? WEXITSTATUS(r) : -1;
}

/*
 * The stick is whichever USB disk holds looppad-upgrade/, not "sda": other USB
 * gear can be a disk too (a Novation Launchpad shows a small "onboarding"
 * drive), and whichever enumerates first is sda. Once found, its disk name is
 * what "still in" and "pulled out" are about.
 */
static char stick_disk[32];

/* Mount dev at USB_MNT; keep it, and note disk, if it holds the payload. */
static int try_stick(const char *dev, const char *disk)
{
    char cmd[128];
    /* busybox mount works out vfat/exfat itself; rw for the backup. */
    snprintf(cmd, sizeof(cmd), "mount -o rw %s " USB_MNT " 2>/dev/null", dev);
    if (run(cmd) != 0)
        return 0;
    if (access(PAYLOAD_DIR, F_OK) == 0)
    {
        snprintf(stick_disk, sizeof(stick_disk), "%s", disk);
        lpu_log("USB stick: %s", dev);
        return 1;
    }
    run("umount " USB_MNT " 2>/dev/null");
    return 0;
}

/* Look at every USB disk, partitions first, the whole disk if it has none. */
static int find_stick(void)
{
    mkdir(USB_MNT, 0755);
    /* Whatever is there is not known to be ours: start clean. */
    run("umount " USB_MNT " 2>/dev/null");
    DIR *blk = opendir("/sys/block");
    if (blk == NULL)
        return -1;
    struct dirent *e;
    int found = 0;
    while (!found && (e = readdir(blk)) != NULL)
    {
        if (strncmp(e->d_name, "sd", 2) != 0)
            continue;
        char path[300], dev[300];
        snprintf(path, sizeof(path), "/sys/block/%s", e->d_name);
        DIR *d = opendir(path);
        int parts = 0;
        struct dirent *p;
        size_t n = strlen(e->d_name);
        while (d != NULL && !found && (p = readdir(d)) != NULL)
        {
            if (strncmp(p->d_name, e->d_name, n) != 0 || p->d_name[n] < '0' || p->d_name[n] > '9')
                continue;
            parts++;
            snprintf(dev, sizeof(dev), "/dev/%s", p->d_name);
            found = try_stick(dev, e->d_name);
        }
        if (d != NULL)
            closedir(d);
        if (!found && parts == 0)
        {
            snprintf(dev, sizeof(dev), "/dev/%s", e->d_name);
            found = try_stick(dev, e->d_name);
        }
    }
    closedir(blk);
    return found ? 0 : -1;
}

/* The stick is in: the one found before, or one that can be found now. */
static int usb_present(void)
{
    if (stick_disk[0])
    {
        char path[64];
        snprintf(path, sizeof(path), "/sys/block/%s", stick_disk);
        return access(path, F_OK) == 0;
    }
    return find_stick() == 0;
}

static int mount_usb(void)
{
    if (stick_disk[0] && access(PAYLOAD_DIR, F_OK) == 0)
        return 0;
    return find_stick();
}

static void verify_progress(int n)
{
    /* Steps 1..3 belong to verification. */
    led_set(LED_STEP, n < 3 ? n : 3);
}

static void restore_app(void)
{
    if (access(RESTORE_BIN, X_OK) == 0)
    {
        if (rename(RESTORE_BIN, APP_BIN) == 0)
            lpu_log("restored LoopPad_OS's pusalp1 to " APP_BIN);
        else
            lpu_log("could not restore " APP_BIN ": %s", strerror(errno));
    }
    sync();
}

/* Show the failure, put the old app back, reboot once the stick is out. */
static void fail_and_wait(int step, const char *why)
{
    lpu_log("FAILED at step %d: %s", step, why);
    led_set(LED_FAIL, step);
    restore_app();
    sync();
    lpu_log("remove the USB stick to restart on LoopPad_OS");
    run("umount " USB_MNT " 2>/dev/null");

    /*
     * This can run a second after power-on (step 15), before USB has found the
     * stick: not finding it then means "not there YET", not "pulled".
     * Give it STICK_SETTLE_SECONDS to show up before waiting for it to go.
     */
    int seen = 0;
    for (int i = 0; i < STICK_SETTLE_SECONDS && !seen; i++)
    {
        if (usb_present())
            seen = 1;
        else
            sleep(1);
    }
    if (seen)
    {
        while (usb_present())
            sleep(1);
        /*
         * Only an owner who pulled the stick has asked for another try: the
         * "it already failed" note goes now, and putting the stick back in
         * starts over. Never seen it? Keep the note, so a stick that was there
         * but slow to appear shows this red again instead of re-upgrading.
         */
        unlink(STATE_FILE);
        lpu_log("USB stick removed");
    }
    else
        lpu_log("no USB stick seen in %d s", STICK_SETTLE_SECONDS);
    sync();
    sleep(2);
    do_reboot(0);
    for (;;) pause();
}

static void write_state(const char *s)
{
    FILE *fp = fopen(STATE_FILE, "w");
    if (fp)
    {
        fprintf(fp, "%s\n", s);
        fclose(fp);
    }
    sync();
}

/* Make a rename in path's directory durable (the file itself was fsync'ed). */
static void fsync_dir_of(const char *path)
{
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash == NULL)
        snprintf(dir, sizeof(dir), ".");
    else if (slash == dir)
        dir[1] = 0;
    else
        *slash = 0;
    int fd = open(dir, O_RDONLY | O_DIRECTORY);
    if (fd >= 0)
    {
        fsync(fd);
        close(fd);
    }
}

/* Copy src to dst through dst.tmp and a rename, so dst is never half written. */
static int copy_file(const char *src, const char *dst, mode_t mode)
{
    char tmp[512], buf[65536];
    ssize_t n = 0;
    int ok = 1;

    snprintf(tmp, sizeof(tmp), "%s.tmp", dst);
    int in = open(src, O_RDONLY);
    int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (in < 0 || out < 0)
        ok = 0;
    while (ok && (n = read(in, buf, sizeof(buf))) > 0)
        if (write(out, buf, n) != n)
            ok = 0;
    if (n < 0)
        ok = 0;
    if (in >= 0)
        close(in);
    if (out >= 0 && (fsync(out) != 0 || close(out) != 0))
        ok = 0;
    if (ok && (chmod(tmp, mode) != 0 || rename(tmp, dst) != 0))
        ok = 0;
    if (!ok)
    {
        lpu_log("copy %s -> %s failed: %s", src, dst, strerror(errno));
        unlink(tmp);
        return -1;
    }
    fsync_dir_of(dst);
    return 0;
}

/*
 * Write the LoopPad_OS pusalp1 that build.sh appended to this binary to dst,
 * after checking its sha256. Reads /proc/self/exe, so it works from any copy.
 */
static int extract_app(const char *dst)
{
    struct app_trailer t;
    unsigned char sum[32];
    char tmp[512];
    int ok = 0;

    int fd = open("/proc/self/exe", O_RDONLY);
    if (fd < 0)
        return -1;
    off_t size = lseek(fd, 0, SEEK_END);
    if (size > (off_t) sizeof(t) &&
        pread(fd, &t, sizeof(t), size - sizeof(t)) == (ssize_t) sizeof(t) &&
        memcmp(t.magic, APP_MAGIC, 8) == 0)
    {
        long len = t.length[0] | (t.length[1] << 8) | (t.length[2] << 16) |
                   ((long) t.length[3] << 24);
        off_t start = size - (off_t) sizeof(t) - len;
        unsigned char *app = (len > 0 && start > 0) ? malloc(len) : NULL;
        if (app && pread(fd, app, len, start) == len)
        {
            hash_state md;
            sha256_init(&md);
            sha256_process(&md, app, len);
            sha256_done(&md, sum);
            if (memcmp(sum, t.sha256, 32) == 0)
            {
                snprintf(tmp, sizeof(tmp), "%s.tmp", dst);
                int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0755);
                if (out >= 0 && write(out, app, len) == len && fsync(out) == 0 &&
                    close(out) == 0 && chmod(tmp, 0755) == 0 && rename(tmp, dst) == 0)
                    ok = 1;
                else
                {
                    if (out >= 0) close(out);
                    unlink(tmp);
                }
            }
            else
                lpu_log("embedded app: checksum mismatch");
        }
        free(app);
    }
    else
        lpu_log("embedded app: none in this binary");
    close(fd);
    if (ok)
        fsync_dir_of(dst);
    return ok ? 0 : -1;
}

static int cmd_extract_app(int argc, char **argv)
{
    if (argc < 1)
        return 2;
    crypto_init();
    return extract_app(argv[0]) == 0 ? 0 : 1;
}

/*
 * Copy everything the manifest lists except the rootfs, plus the manifest and
 * its signature, from the stick to RUN_DIR, and check the copies against the
 * same signed manifest. upgrade.sh then runs from RAM: pulling the stick half
 * way makes the rootfs stream fail (which it reports and undoes) instead of
 * killing the script that does the undoing.
 */
static int stage_run_dir(void)
{
    char src[512], dst[512];
    long mlen;

    run("rm -rf " RUN_DIR);
    if (mkdir(RUN_DIR, 0700) != 0)
        return -1;
    if (copy_file(PAYLOAD_DIR "/manifest.txt", RUN_DIR "/manifest.txt", 0644) != 0 ||
        copy_file(PAYLOAD_DIR "/manifest.sig", RUN_DIR "/manifest.sig", 0644) != 0)
        return -1;

    unsigned char *manifest = read_file(RUN_DIR "/manifest.txt", &mlen, 1 << 20);
    if (manifest == NULL)
        return -1;
    int bad = 0;
    char *save = NULL;
    for (char *line = strtok_r((char *) manifest, "\n", &save); line && !bad;
         line = strtok_r(NULL, "\n", &save))
    {
        char hex[65], rel[256];
        long long size;
        if (strncmp(line, "FILE ", 5) != 0 ||
            sscanf(line + 5, "%64s %lld %255s", hex, &size, rel) != 3 ||
            strcmp(rel, ROOTFS_FILE) == 0 || strchr(rel, '/') != NULL)
            continue;
        snprintf(src, sizeof(src), "%s/%s", PAYLOAD_DIR, rel);
        snprintf(dst, sizeof(dst), "%s/%s", RUN_DIR, rel);
        if (copy_file(src, dst, 0755) != 0)
            bad = 1;
    }
    free(manifest);
    if (bad)
        return -1;
    return verify_dir(RUN_DIR, NULL, ROOTFS_FILE);
}

static int read_state(char *buf, size_t len)
{
    FILE *fp = fopen(STATE_FILE, "r");
    if (fp == NULL)
        return -1;
    if (fgets(buf, len, fp) == NULL)
        buf[0] = 0;
    fclose(fp);
    char *nl = strchr(buf, '\n');
    if (nl) *nl = 0;
    return 0;
}

/* Put the LoopPad_OS app back and restart into it (no stick in the slot). */
static void restore_and_reboot(const char *why)
{
    lpu_log("giving up: %s", why);
    led_set(LED_OFF, 0);
    restore_app();
    unlink(STATE_FILE);
    sync();
    do_reboot(0);
    for (;;) pause();
}

static int upgrader(void)
{
    pthread_t th;
    char state[64];

    signal(SIGPIPE, SIG_IGN);
    mkdir("/data/log", 0775);           /* PERSIST_LOG's directory */
    lpu_log("LoopPad_OS -> unified LoopPad OS upgrader starting");
    crypto_init();

    /*
     * First of all, the way back: the app updater that started us left no copy
     * of the app we replaced. Until this file exists, nothing else is tried.
     */
    if (extract_app(RESTORE_BIN) != 0)
    {
        /* Cannot happen with a binary build.sh made; nothing to restore. */
        lpu_log("FATAL: no LoopPad_OS app inside this upgrader");
    }

    /*
     * A copy that survives upgrade.sh replacing /data/bin/pusalp1. Copied
     * here, in this process: "cp /proc/self/exe" through system() copies cp,
     * i.e. busybox.
     */
    if (copy_file("/proc/self/exe", SELF_COPY, 0755) != 0)
        fail_and_wait(4, "cannot copy the upgrader to /tmp");

    unlink(FIFO_PATH);
    if (mkfifo(FIFO_PATH, 0600) != 0)
        lpu_log("mkfifo: %s", strerror(errno));
    leds_init();
    pthread_create(&th, NULL, fifo_thread, NULL);

    /*
     * Did the last attempt already reboot into the new OS on probation? If we
     * are running again, on the old OS, then that boot did not commit - it
     * failed, and the firmware fell back to config.txt. Do not loop: report it,
     * and only start over once the stick has been pulled and put back.
     */
    if (read_state(state, sizeof(state)) == 0 && strcmp(state, "tryboot") == 0)
        fail_and_wait(15, "the new OS did not start properly; "
                          "LoopPad_OS has been kept");

    /*
     * Wait for the stick, but not forever: an owner who pulled it during the
     * reboot, or whose stick has the files in a subfolder, must get their LP1
     * back without help.
     */
    led_set(LED_WAIT, 0);
    lpu_log("waiting for the USB stick, up to %d s", WAIT_SECONDS);
    time_t start = time(NULL);
    while (!(usb_present() && mount_usb() == 0 && access(PAYLOAD_DIR, F_OK) == 0))
    {
        /*
         * No disk holds looppad-upgrade/ at its top: no stick, or the files are
         * in a subfolder. Any USB disk is no sign of either - a Launchpad is
         * one - so both go back to LoopPad_OS.
         */
        if (time(NULL) - start > WAIT_SECONDS)
            restore_and_reboot("no USB stick with a looppad-upgrade folder at its top");
        sleep(2);
    }

    lpu_log("payload found at %s", PAYLOAD_DIR);
    led_set(LED_STEP, 0);

    if (verify_dir(PAYLOAD_DIR, verify_progress, NULL) != 0)
        fail_and_wait(1, "the files on the USB stick are damaged or not signed");

    if (access(RESTORE_BIN, X_OK) != 0)
        fail_and_wait(2, "no LoopPad_OS app to restore - not starting");
    if (stage_run_dir() != 0)
        fail_and_wait(2, "cannot copy the upgrade files to /tmp");
    sync();

    led_set(LED_STEP, 4);
    lpu_log("running upgrade.sh");

    pid_t pid = fork();
    if (pid == 0)
    {
        setenv("LPU_DIR", PAYLOAD_DIR, 1);
        setenv("LPU_RUN", RUN_DIR, 1);
        setenv("LPU_SELF", SELF_COPY, 1);
        setenv("LPU_RESTORE_BIN", RESTORE_BIN, 1);
        setenv("LPU_STATE", STATE_FILE, 1);
        setenv("LPU_LEDS_OK", leds_ok ? "1" : "0", 1);
        execl("/bin/sh", "sh", RUN_DIR "/upgrade.sh", (char *) NULL);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        ;
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 99;
    lpu_log("upgrade.sh exited %d", code);

    /*
     * upgrade.sh exit codes:
     *   0     staged; reboot "0 tryboot" into the new OS on probation
     *   1-14  failed at that step, and undid what it had done
     *   other failed without saying where
     */
    if (code == 0)
    {
        led_set(LED_SUCCESS, 0);
        run("umount " USB_MNT " 2>/dev/null");
        sleep(3);
        write_state("tryboot");
        do_reboot(1);
        for (;;) pause();
    }

    if (code >= 1 && code <= 14)
        fail_and_wait(code, "see upgrade.log on the USB stick");
    fail_and_wait(14, "upgrade.sh died");
    return 1;
}

/*
 * "lpupgrade ledd": the LED half of the upgrader on its own, for the new OS's
 * rollback script, which stops pusalp1 and then drives the pads with
 * "lpupgrade led ...". Runs until SIGTERM, then turns the pads off.
 */
static volatile sig_atomic_t ledd_stop = 0;
static void ledd_signal(int sig) { (void) sig; ledd_stop = 1; }

static int cmd_ledd(void)
{
    pthread_t th;

    signal(SIGTERM, ledd_signal);
    signal(SIGINT, ledd_signal);
    unlink(FIFO_PATH);
    if (mkfifo(FIFO_PATH, 0600) != 0)
        lpu_log("mkfifo: %s", strerror(errno));
    leds_init();
    if (!leds_ok)
        return 1;
    pthread_create(&th, NULL, fifo_thread, NULL);
    while (!ledd_stop)
        pause();
    led_set(LED_OFF, 0);
    usleep(200000);
    pad_led_stop();
    pad_led_cleanup();
    unlink(FIFO_PATH);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2)
    {
        if (strcmp(argv[1], "led") == 0)
            return cmd_led(argc - 2, argv + 2);
        if (strcmp(argv[1], "ledd") == 0)
            return cmd_ledd();
        if (strcmp(argv[1], "extract-app") == 0)
            return cmd_extract_app(argc - 2, argv + 2);
        if (strcmp(argv[1], "verify") == 0)
            return cmd_verify(argc - 2, argv + 2);
        if (strcmp(argv[1], "mbr") == 0)
            return cmd_mbr(argc - 2, argv + 2);
        if (strcmp(argv[1], "write-at") == 0)
            return cmd_write_at(argc - 2, argv + 2);
        if (strcmp(argv[1], "sha-at") == 0)
            return cmd_sha_at(argc - 2, argv + 2);
        if (strcmp(argv[1], "reboot-tryboot") == 0)
            do_reboot(1);
        if (strcmp(argv[1], "reboot") == 0)
            do_reboot(0);
        fprintf(stderr, "lpupgrade: unknown command %s\n", argv[1]);
        return 2;
    }

    /*
     * pusalp1 updates are also started by LoopPad_OS's flash_disk thread with
     * a plain reboot, so the only way in here without arguments is S90pusalp1.
     * Refuse to run anywhere that is not LoopPad_OS on a Pi 4.
     */
    if (getuid() != 0)
    {
        fprintf(stderr, "lpupgrade: must run as root\n");
        return 1;
    }
    return upgrader();
}

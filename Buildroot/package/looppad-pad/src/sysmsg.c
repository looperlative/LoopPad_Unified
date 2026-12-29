/*
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This header file is part of padd, which is licensed under LGPL-2.1 or later.
 *
 */

#define _GNU_SOURCE	/* pipe2 */

#include "sysmsg.h"

#include <errno.h>
#include <pthread.h>
#include <stdbool.h>	/* sys_host.h uses bool without including this */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

/*
 * SERVER_MODE picks our half of the header: sys_serial_read() gains the
 * page/subpage arguments that match what mod-host (which compiles WITHOUT
 * SERVER_MODE) writes, and the event-type whitelist switches to the
 * client->server set. It must be defined before the include, and mod-host must
 * not define it. Correct as it stands -- do not "fix" the asymmetry.
 */
#define SERVER_MODE
#include "modhost/sys_host.h"

/*
 * The whole channel depends on both processes agreeing on this layout, and a
 * disagreement is silent: they would simply read head/tail from different
 * offsets. sizeof(sem_t) is the moving part -- mod-host swaps in a 4-byte futex
 * struct when __MOD_DEVICES__ is set on GCC < 9, which is exactly why
 * package/mod-host/0004 leaves mod-semaphore.h alone.
 */
_Static_assert(sizeof(sys_serial_shm_data) == 2 * 8192,
	       "sys_serial_shm_data must be two 8192-byte channels; "
	       "padd and mod-host disagree about sizeof(sem_t)");

/* sysmsg.h spells these out so padd.c does not need this header. Keep honest.
 * Cast to int: the two are unrelated anonymous enums, and comparing them
 * directly is what -Wenum-compare exists to complain about. */
_Static_assert((int) SYSMSG_SPECIAL_REQ    == (int) sys_serial_event_type_special_req,
	       "SYSMSG_SPECIAL_REQ drifted from sys_host.h");
_Static_assert((int) SYSMSG_UNASSIGN       == (int) sys_serial_event_type_unassign,
	       "SYSMSG_UNASSIGN drifted from sys_host.h");
_Static_assert((int) SYSMSG_LED_BLINK      == (int) sys_serial_event_type_led_blink,
	       "SYSMSG_LED_BLINK drifted from sys_host.h");
_Static_assert((int) SYSMSG_LED_BRIGHTNESS == (int) sys_serial_event_type_led_brightness,
	       "SYSMSG_LED_BRIGHTNESS drifted from sys_host.h");
_Static_assert((int) SYSMSG_LED_RGB        == (int) sys_serial_event_type_led_rgb,
	       "SYSMSG_LED_RGB drifted from sys_host.h -- is the vendored copy stale?");

#define SYSMSG_MAX_MSG	255	/* one length byte in the pipe framing */

static int			shmfd = -1;
static sys_serial_shm_data     *shm;
static int			pipefd[2] = { -1, -1 };
static pthread_t		reader;
static int			reader_running;
static volatile int		reader_stop;
static sysmsg_cb		user_cb;
static void		       *user_arg;

/*
 * SYS_SERIAL_SHM_DATA_SIZE is a little over 8 KB, which is more than belongs on
 * a thread stack. There is exactly one reader thread, so file scope is honest.
 */
static char reader_msg[SYS_SERIAL_SHM_DATA_SIZE];

int sysmsg_open(void)
{
    struct stat st;
    int created = 0;
    int fd;

    /*
     * Adopt an existing segment in preference to replacing it. mod-host may
     * already be mapped onto it and will not reopen: shm_unlink() + create,
     * which is what sys_serial_open() does under SERVER_MODE, would leave it
     * writing into a segment nothing reads. The symptom is LEDs that work until
     * the first `looppad-hmi-restart` and then silently stop.
     */
    fd = shm_open(SYS_SERIAL_SHM, O_RDWR, 0600);

    if (fd >= 0)
    {
	if (fstat(fd, &st) != 0)
	{
	    perror("padd: fstat " SYS_SERIAL_SHM);
	    close(fd);
	    shm_unlink(SYS_SERIAL_SHM);
	    fd = -1;
	}
	else if ((size_t) st.st_size != sizeof(sys_serial_shm_data))
	{
	    /* Not ours, or built against a different layout. Start over. */
	    fprintf(stderr, "padd: %s is %ld bytes, expected %zu -- recreating\n",
		    SYS_SERIAL_SHM, (long) st.st_size,
		    sizeof(sys_serial_shm_data));
	    close(fd);
	    shm_unlink(SYS_SERIAL_SHM);
	    fd = -1;
	}
    }

    if (fd < 0)
    {
	fd = shm_open(SYS_SERIAL_SHM, O_CREAT | O_EXCL | O_RDWR, 0600);

	if (fd < 0)
	{
	    perror("padd: shm_open " SYS_SERIAL_SHM);
	    return -1;
	}

	if (ftruncate(fd, sizeof(sys_serial_shm_data)) != 0)
	{
	    perror("padd: ftruncate " SYS_SERIAL_SHM);
	    close(fd);
	    shm_unlink(SYS_SERIAL_SHM);
	    return -1;
	}

	created = 1;
    }

    /* MAP_LOCKED to match mod-host's mapping. It needs privilege or headroom;
     * losing it only costs us paging, so it is not worth failing over. */
    shm = mmap(NULL, sizeof(sys_serial_shm_data), PROT_READ | PROT_WRITE,
	       MAP_SHARED | MAP_LOCKED, fd, 0);

    if (shm == MAP_FAILED)
    {
	shm = mmap(NULL, sizeof(sys_serial_shm_data), PROT_READ | PROT_WRITE,
		   MAP_SHARED, fd, 0);

	if (shm != MAP_FAILED)
	    fprintf(stderr, "padd: %s mapped unlocked (MAP_LOCKED refused)\n",
		    SYS_SERIAL_SHM);
    }

    if (shm == MAP_FAILED)
    {
	perror("padd: mmap " SYS_SERIAL_SHM);
	shm = NULL;
	close(fd);
	if (created)
	    shm_unlink(SYS_SERIAL_SHM);
	return -1;
    }

    if (created)
    {
	memset(shm, 0, sizeof(*shm));

	if (sem_init(&shm->server.sem, 1, 0) != 0 ||
	    sem_init(&shm->client.sem, 1, 0) != 0)
	{
	    perror("padd: sem_init " SYS_SERIAL_SHM);
	    munmap(shm, sizeof(*shm));
	    shm = NULL;
	    close(fd);
	    shm_unlink(SYS_SERIAL_SHM);
	    return -1;
	}
    }
    else
    {
	/*
	 * Reset the rings but NOT the semaphores. mod-host may be blocked in
	 * sem_wait() on the client channel right now, and re-initialising a
	 * semaphore that has a waiter is undefined.
	 */
	shm->server.head = shm->server.tail = 0;
	shm->client.head = shm->client.tail = 0;
    }

    shmfd = fd;

    printf("padd: %s %s (sem_t %zu, channel %zu, ring %zu)\n",
	   SYS_SERIAL_SHM, created ? "created" : "adopted",
	   sizeof(sem_t), sizeof(sys_serial_shm_data_channel),
	   (size_t) SYS_SERIAL_SHM_DATA_SIZE);
    fflush(stdout);

    return 0;
}

/* Re-frame one decoded message into the pipe: [etype][page][subpage][len][msg].
 * Bounded well under PIPE_BUF, so the write is atomic and the reader never has
 * to reassemble a split frame -- only to handle a short read at the boundary. */
static void post_to_pipe(sys_serial_event_type etype, uint8_t page,
			 uint8_t subpage, const char *msg)
{
    unsigned char frame[4 + SYSMSG_MAX_MSG];
    size_t len = strlen(msg);

    if (len > SYSMSG_MAX_MSG)
    {
	/* Only popup_message could get here, and padd has no screen. */
	fprintf(stderr, "padd: sysmsg %02x too long (%zu bytes), dropped\n",
		(unsigned) etype, len);
	return;
    }

    frame[0] = (unsigned char) etype;
    frame[1] = page;
    frame[2] = subpage;
    frame[3] = (unsigned char) len;
    memcpy(frame + 4, msg, len);

    ssize_t n = write(pipefd[1], frame, 4 + len);
    (void) n;	/* A full pipe means the main loop is wedged; dropping an LED
		 * update is better than stalling the reader on it. */
}

static void *reader_thread(void *arg)
{
    (void) arg;

    while (!reader_stop)
    {
	if (sem_wait(&shm->server.sem) != 0)
	{
	    if (errno == EINTR)
		continue;
	    perror("padd: sysmsg sem_wait");
	    break;
	}

	if (reader_stop)
	    break;

	/*
	 * Drain rather than read one per post. A burst, or a post that arrives
	 * between the wait and the read, would otherwise strand messages until
	 * the next one showed up.
	 */
	while (shm->server.head != shm->server.tail)
	{
	    sys_serial_event_type etype;
	    uint8_t page, subpage;

	    /* On a bad first byte this advances tail by one and returns false,
	     * which is the only resynchronisation the ring has. Keep going. */
	    if (!sys_serial_read(&shm->server, &etype, &page, &subpage, reader_msg))
		continue;

	    post_to_pipe(etype, page, subpage, reader_msg);
	}
    }

    return NULL;
}

int sysmsg_start(sysmsg_cb cb, void *user)
{
    if (shm == NULL)
	return -1;

    if (pipe2(pipefd, O_NONBLOCK | O_CLOEXEC) < 0)
    {
	perror("padd: sysmsg pipe2");
	return -1;
    }

    user_cb = cb;
    user_arg = user;
    reader_stop = 0;

    if (pthread_create(&reader, NULL, reader_thread, NULL) != 0)
    {
	perror("padd: sysmsg pthread_create");
	close(pipefd[0]);
	close(pipefd[1]);
	pipefd[0] = pipefd[1] = -1;
	return -1;
    }

    reader_running = 1;
    return 0;
}

int sysmsg_fd(void)
{
    return pipefd[0];
}

void sysmsg_drain(void)
{
    /* Held across calls: a read can still stop mid-frame when more is buffered
     * than fits, even though each individual write was atomic. */
    static unsigned char buf[4096];
    static size_t have;

    for (;;)
    {
	ssize_t n = read(pipefd[0], buf + have, sizeof(buf) - have);

	if (n < 0)
	{
	    if (errno == EINTR)
		continue;
	    break;			/* EAGAIN: drained */
	}

	if (n == 0)
	    break;

	have += (size_t) n;

	size_t off = 0;

	while (have - off >= 4)
	{
	    size_t len = buf[off + 3];

	    if (have - off < 4 + len)
		break;			/* frame still incomplete */

	    char msg[SYSMSG_MAX_MSG + 1];
	    memcpy(msg, buf + off + 4, len);
	    msg[len] = '\0';

	    if (user_cb != NULL)
		user_cb(buf[off], buf[off + 1], buf[off + 2], msg, user_arg);

	    off += 4 + len;
	}

	if (off > 0)
	{
	    memmove(buf, buf + off, have - off);
	    have -= off;
	}

	if (have == sizeof(buf))
	{
	    /* Cannot happen: a frame is at most 259 bytes. Belt and braces --
	     * without this a wedged parse would spin forever. */
	    fprintf(stderr, "padd: sysmsg pipe buffer stuck, discarding\n");
	    have = 0;
	}
    }
}

void sysmsg_close(void)
{
    if (reader_running)
    {
	reader_stop = 1;
	sem_post(&shm->server.sem);
	pthread_join(reader, NULL);
	reader_running = 0;
    }

    if (pipefd[0] >= 0)
    {
	close(pipefd[0]);
	close(pipefd[1]);
	pipefd[0] = pipefd[1] = -1;
    }

    if (shm != NULL)
    {
	munmap(shm, sizeof(*shm));
	shm = NULL;
    }

    if (shmfd >= 0)
    {
	close(shmfd);
	shmfd = -1;
    }

    /* No shm_unlink -- see the note in sysmsg.h. */
}

/*
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This header file is part of padd, which is licensed under LGPL-2.1 or later.
 *
 * pty plumbing and MOD HMI protocol framing.
 *
 * mod-ui expects its control surface on a serial port. Rather than patch it, we
 * hand it one: a pty whose slave side is symlinked to /dev/ttyHMI0. mod-ui
 * already anticipates this -- mod/hmi.py treats any port whose name starts with
 * "/dev/ttyHMI" as virtual and enables rtscts/dsrdtr accordingly, which a pty
 * accepts and ignores.
 *
 * Framing is the same in both directions: ASCII, space-separated, terminated by
 * a NUL byte (not a newline). Every message gets a reply; mod-ui's replies
 * start with "r" or "resp" (mod/protocol.py RESPONSES).
 */

#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <termios.h>

#include "hmi_link.h"

int hmi_link_open(struct hmi_link *l, const char *link_path)
{
    memset(l, 0, sizeof(*l));
    l->fd = -1;

    int fd = posix_openpt(O_RDWR | O_NOCTTY);
    if (fd < 0)
    {
	perror("hmi: posix_openpt");
	return -1;
    }

    if (grantpt(fd) < 0 || unlockpt(fd) < 0)
    {
	perror("hmi: grantpt/unlockpt");
	close(fd);
	return -1;
    }

    if (ptsname_r(fd, l->slave, sizeof(l->slave)) != 0)
    {
	perror("hmi: ptsname_r");
	close(fd);
	return -1;
    }

    /*
     * Raw mode on the master. Without this the line discipline is in the path:
     * it would echo everything mod-ui writes straight back at us, and mangle
     * bytes on the way through (CR/LF translation, ^C as a signal). The
     * protocol is binary-ish framed data, not a terminal session.
     */
    struct termios t;
    if (tcgetattr(fd, &t) == 0)
    {
	cfmakeraw(&t);
	t.c_cc[VMIN] = 0;
	t.c_cc[VTIME] = 0;
	tcsetattr(fd, TCSANOW, &t);
    }

    if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0)
    {
	perror("hmi: F_SETFL O_NONBLOCK");
	close(fd);
	return -1;
    }

    /*
     * Replace any stale link. /dev is devtmpfs, so this does not survive a
     * reboot and there is nothing to clean up on the image.
     */
    unlink(link_path);
    if (symlink(l->slave, link_path) < 0)
    {
	fprintf(stderr, "hmi: symlink %s -> %s: %s\n",
		link_path, l->slave, strerror(errno));
	close(fd);
	return -1;
    }

    l->fd = fd;
    printf("hmi: %s -> %s\n", link_path, l->slave);
    fflush(stdout);
    return 0;
}

void hmi_link_close(struct hmi_link *l, const char *link_path)
{
    if (l->fd >= 0)
    {
	close(l->fd);
	l->fd = -1;
    }

    if (link_path != NULL)
	unlink(link_path);
}

/*
 * Split one NUL-stripped line in place into cmd + args.
 *
 * Whitespace separates fields, EXCEPT inside double quotes. mod-ui wraps every
 * text field it sends in quotes (normalize_for_hw() in mod/__init__.py) and
 * plugin labels routinely contain spaces -- "TUBE SCREAMER" is two tokens to a
 * naive splitter, which shifts var_type, value, max and min each one place
 * left. That misparse is quiet: the numbers still parse, they are just the
 * wrong numbers, and the pad lights the wrong colour for no visible reason.
 *
 * Quotes are stripped here so callers never see them. There is no escaping to
 * handle: normalize_for_hw() deletes any quote character inside the string
 * before sending, so the first quote after an opening one always closes it.
 */
static void parse_line(char *line, struct hmi_msg *m)
{
    memset(m, 0, sizeof(*m));

    char *p = line;

    for (;;)
    {
	while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
	    p++;

	if (*p == '\0')
	    break;

	char *tok;

	if (*p == '"')
	{
	    tok = ++p;

	    while (*p != '\0' && *p != '"')
		p++;
	}
	else
	{
	    tok = p;

	    while (*p != '\0' && *p != ' ' && *p != '\t' &&
		   *p != '\r' && *p != '\n')
		p++;
	}

	if (*p != '\0')
	    *p++ = '\0';

	if (m->cmd == NULL)
	{
	    m->cmd = tok;
	    continue;
	}

	if (m->argc >= HMI_MAX_ARGS)
	    break;

	m->argv[m->argc++] = tok;
    }
}

int hmi_link_read(struct hmi_link *l,
		  void (*cb)(struct hmi_msg *m, void *user), void *user)
{
    char buf[512];

    for (;;)
    {
	ssize_t n = read(l->fd, buf, sizeof(buf));

	if (n < 0)
	{
	    if (errno == EAGAIN || errno == EWOULDBLOCK)
		return 0;
	    if (errno == EINTR)
		continue;
	    /*
	     * EIO on a pty master means no process has the slave open. That is
	     * the normal state before mod-ui starts and between its restarts,
	     * not an error -- poll() reports the master readable while the
	     * slave is closed, so this fires in a tight loop if treated as
	     * fatal. Stay open and wait.
	     */
	    if (errno == EIO)
		return 0;

	    perror("hmi: read");
	    return -1;
	}

	if (n == 0)
	    return 0;

	for (ssize_t i = 0; i < n; i++)
	{
	    if (buf[i] == '\0')
	    {
		l->rx[l->rxlen] = '\0';

		if (l->rxlen > 0)
		{
		    struct hmi_msg m;
		    parse_line(l->rx, &m);
		    if (m.cmd != NULL)
			cb(&m, user);
		}

		l->rxlen = 0;
		continue;
	    }

	    if (l->rxlen < (int) sizeof(l->rx) - 1)
	    {
		l->rx[l->rxlen++] = buf[i];
	    }
	    else if (l->rxlen == (int) sizeof(l->rx) - 1)
	    {
		/* Overlong line: keep truncating rather than desync the
		 * framing, and complain once per line. */
		fprintf(stderr, "hmi: line longer than %d bytes, truncating\n",
			(int) sizeof(l->rx) - 1);
		l->rxlen++;
	    }
	}
    }
}

int hmi_link_send(struct hmi_link *l, const char *fmt, ...)
{
    char buf[HMI_MAX_LINE];
    va_list ap;

    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    if (n < 0)
	return -1;
    if (n >= (int) sizeof(buf))
	n = sizeof(buf) - 1;

    /* The terminating NUL is part of the frame, so write n + 1. */
    size_t total = (size_t) n + 1;
    size_t off = 0;

    while (off < total)
    {
	ssize_t w = write(l->fd, buf + off, total - off);

	if (w < 0)
	{
	    if (errno == EINTR)
		continue;
	    /* Nobody has the slave open, or the buffer is full and mod-ui is
	     * not draining. Dropping is right: state is resent on the next
	     * addressing change, and blocking here would stall the pad. */
	    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EIO)
		return -1;

	    perror("hmi: write");
	    return -1;
	}

	off += (size_t) w;
    }

    return 0;
}

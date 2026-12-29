/*
 * Copyright 2026 - Robert Amstadt
 *
 * LICENSE:
 * This header file is part of padd, which is licensed under LGPL-2.1 or later.
 *
 * The serial link padd presents to mod-ui, and the framing of the MOD HMI
 * protocol that runs over it.
 */

#ifndef HMI_LINK_H
#define HMI_LINK_H

/* Longest line either side sends. mod-ui's control_add carries a label and a
 * scale-point option list; 1 KiB is far past anything observed. */
#define HMI_MAX_LINE	1024

/* Commands are "cmd arg arg ...". mod-ui's widest is control_add at 9 args. */
#define HMI_MAX_ARGS	32

struct hmi_link {
    int   fd;			/* pty master; poll this for readability */
    char  rx[HMI_MAX_LINE];	/* partial line accumulator */
    int   rxlen;
    char  slave[128];		/* /dev/pts/N, for logging */
};

struct hmi_msg {
    char *cmd;
    char *argv[HMI_MAX_ARGS];
    int   argc;			/* arguments only; does not count cmd */
};

/*
 * Allocate a pty and point link_path (e.g. /dev/ttyHMI0) at its slave.
 * Returns 0 on success, -1 on failure (already logged).
 */
int hmi_link_open(struct hmi_link *l, const char *link_path);

void hmi_link_close(struct hmi_link *l, const char *link_path);

/*
 * Read whatever is available and invoke cb() once per complete message.
 * Returns 0 normally, -1 if the link died and padd should give up on it.
 */
int hmi_link_read(struct hmi_link *l,
		  void (*cb)(struct hmi_msg *m, void *user), void *user);

/* Send one NUL-terminated command. Returns 0 or -1. */
int hmi_link_send(struct hmi_link *l, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));

#endif /* HMI_LINK_H */

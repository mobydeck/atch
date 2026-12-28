/*
    atch - Attach and detach terminal sessions, with persistent history.
    Copyright (C) 2026 Arthur and the atch contributors

    Based on dtach, modified since February 2026:
    dtach - A simple program that emulates the detach feature of screen.
    Copyright (C) 2001, 2004-2016 Ned T. Crigler

    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <https://www.gnu.org/licenses/>.
*/
#ifndef atch_h
#define atch_h

#if defined(__has_attribute)
#if __has_attribute(unused)
#define ATTRIBUTE_UNUSED __attribute__((__unused__))
#else
#define ATTRIBUTE_UNUSED
#endif
#elif defined(__GNUC__) || defined(__clang__)
#define ATTRIBUTE_UNUSED __attribute__((__unused__))
#else
#define ATTRIBUTE_UNUSED
#endif

#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#ifdef HAVE_PTY_H
#include <pty.h>
#endif

#ifdef HAVE_UTIL_H
#include <util.h>
#endif

#ifdef HAVE_LIBUTIL_H
#include <libutil.h>
#endif

#ifdef HAVE_STROPTS_H
#include <stropts.h>
#endif

#ifdef HAVE_UNISTD_H
#include <unistd.h>
#endif

#ifdef HAVE_SYS_IOCTL_H
#include <sys/ioctl.h>
#endif

#ifdef HAVE_SYS_RESOURCE_H
#include <sys/resource.h>
#endif

#include <pwd.h>
#include <termios.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <dirent.h>

#ifndef S_ISREG
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#endif

#ifndef S_ISSOCK
#define S_ISSOCK(m) (((m) & S_IFMT) == S_IFSOCK)
#endif

extern char *progname, *sockname;
extern int detach_char, no_suspend, redraw_method, clear_method, no_ansiterm, quiet;
extern size_t log_max_size;
/* Lines of history to replay on attach, -1 for all. */
extern int replay_lines;
extern struct termios orig_term;
extern int dont_have_tty;
extern time_t session_start;
void format_age(time_t secs, char *buf, size_t size);
void session_age(char *buf, size_t size);
const char *session_shortname(void);

enum
{
	MSG_PUSH	= 0,
	MSG_ATTACH	= 1,	/* buf: an int, lines to replay + 1; 0 for all */
	MSG_DETACH	= 2,
	MSG_WINCH	= 3,
	MSG_REDRAW	= 4,
	MSG_KILL	= 5,	/* len: the signal; buf: an int, our process group */
	MSG_RENAME	= 6,	/* the name in pieces, then an empty one */
};

enum
{
	REDRAW_UNSPEC	= 0,
	REDRAW_NONE	= 1,
	REDRAW_CTRL_L	= 2,
	REDRAW_WINCH	= 3,
};

enum
{
	CLEAR_UNSPEC	= 0,
	CLEAR_NONE	= 1,
	CLEAR_MOVE	= 2,
	CLEAR_SCROLLBACK = 3,
};

/* The client to master protocol. */
struct packet
{
	unsigned char type;
	unsigned char len;
	union
	{
		unsigned char buf[sizeof(struct winsize)];
		struct winsize ws;
	} u;
};
_Static_assert(sizeof(((struct packet *)0)->u.buf) <= 255,
	"packet buffer must fit in uint8_t length");
/* Running sessions have to understand newer clients, and the reverse. */
_Static_assert(sizeof(struct packet) == 10, "packet size must not change");

/*
** The master sends a simple stream of text to the attaching clients, without
** any protocol. This might change back to the packet based protocol in the
** future. In the meantime, however, we minimize the amount of data sent back
** and forth between the client and the master. BUFSIZE is the size of the
** buffer used for the text stream.
*/
#define BUFSIZE 4096

/* Computed at startup from progname so the binary can be renamed freely. */
extern const char *session_envvar;
#define SESSION_ENVVAR session_envvar

void write_buf_or_fail(int fd, const void *buf, size_t count);
void write_packet_or_fail(int fd, const struct packet *pkt);

/* Terminal state tracking, see term.c */
#define TERM_KBD_MAX 8
#define TERM_SEQ_MAX 256
/* Room for a held sequence plus the longest restore or reset string. */
#define TERM_EXTRA 1024

struct term_kbd {
	unsigned char depth;
	unsigned char flags[TERM_KBD_MAX + 1];
};

/* All zero means default settings. */
struct term_state {
	unsigned modes;		/* bit set: modes[] entry is not at its default */
	unsigned char keypad;
	unsigned char modkeys;	/* xterm's modifyOtherKeys */
	unsigned char cursor;	/* cursor style */
	struct term_kbd kbd[2];	/* main and alternate screen */
};

/* Start with all zeros. */
struct term_parser {
	struct term_state st;
	int state;
	unsigned char seq[TERM_SEQ_MAX];	/* the sequence being read */
	size_t len;
	unsigned char over;	/* it did not fit in seq */
	unsigned char sent;	/* it is being copied out as it arrives */
	unsigned char drop;	/* it is being left out */
	unsigned char *out;
};

size_t term_feed(struct term_parser *p, const unsigned char *buf, size_t n,
		 unsigned char *out);
size_t term_flush(struct term_parser *p, unsigned char *out);
size_t term_skip(struct term_parser *p, const unsigned char *buf, size_t n);
void term_scan(struct term_parser *p, int fd, off_t n);
size_t term_restore(const struct term_parser *p, unsigned char *out);
size_t term_reset(struct term_parser *p, unsigned char *out);

void get_session_dir(char *buf, size_t size);
int socket_with_chdir(char *path, int (*fn)(char *));

int replay_session_log(int saved_errno);
int check_attach_ancestry(int noerror);
off_t find_tail_start(int fd, off_t size, int nlines);
void resolve_session(const char *path, int innermost, char *out, size_t size);
int rename_main(const char *newname);
int attach_main(int noerror);
int master_main(char **argv, int waitattach, int dontfork);
int push_main(void);
int rm_main(int all);
int list_main(int show_all);
int kill_main(int force);

char const * clear_csi_data(void);

#ifdef sun
#define BROKEN_MASTER
#endif
#endif

/*
    atch - Attach and detach terminal sessions, with persistent history.
    Copyright (C) 2026 Arthur and the atch contributors

    Based on dtach, modified since February 2026:
    dtach - A simple program that emulates the detach feature of screen.
    Copyright (C) 2004-2016 Ned T. Crigler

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
#include "atch.h"

/* The pty struct - The pty information is stored here. */
struct pty {
	/* File descriptor of the pty */
	int fd;
#ifdef BROKEN_MASTER
	/* File descriptor of the slave side of the pty. For broken systems. */
	int slave;
#endif
	/* Process id of the child. */
	pid_t pid;
	/* The terminal parameters of the pty. Old and new for comparision
	 ** purposes. */
	struct termios term;
	/* The current window size of the pty. */
	struct winsize ws;
};

/* A connected client */
struct client {
	/* The next client in the linked list. */
	struct client *next;
	/* The previous client in the linked list. */
	struct client **pprev;
	/* File descriptor of the client. */
	int fd;
	/* Whether or not the client is attached. */
	int attached;
	/* Scrollback being replayed: a copy, and how much of it was sent. */
	unsigned char *replay;
	size_t replay_pos;
	size_t replay_len;
};

/* The list of connected clients. */
static struct client *clients;
/* The pseudo-terminal created for the child process. */
static struct pty the_pty;

/* Persistent session log */
static int log_fd = -1;
static size_t log_size;
static time_t master_start_time;
size_t log_max_size = LOG_MAX_SIZE;

/* Scrollback ring buffer */
static unsigned char scrollback_buf[SCROLLBACK_SIZE];
static size_t scrollback_head;	/* physical index of the oldest byte */
static size_t scrollback_len;	/* number of valid bytes, 0..SCROLLBACK_SIZE */
/* Follows the output that is no longer in the ring, so that a replay can start
** with the terminal modes it had set. */
static struct term_parser scrollback_past;

/* Append to the log. Logging ends for good if that fails. */
static void write_log(const void *buf, size_t len)
{
	if (log_fd < 0)
		return;
	if (write(log_fd, buf, len) < 0) {
		close(log_fd);
		log_fd = -1;
		return;
	}
	log_size += len;
}

/*
** If the log has outgrown its cap, drop the oldest output. Leaves some room
** so that this is not needed again on the next write. The log then starts by
** restoring the terminal modes that were set in the dropped part.
*/
static void trim_log(void)
{
	size_t keep = log_max_size - log_max_size / 4, n;
	struct term_parser past = { 0 };
	unsigned char modes[TERM_EXTRA];
	unsigned char *buf;
	ssize_t len;
	off_t size;

	if (log_fd < 0)
		return;
	/* 'atch clear' may have truncated it. */
	size = lseek(log_fd, 0, SEEK_END);
	log_size = size > 0 ? (size_t)size : 0;
	if (log_size <= log_max_size)
		return;

	buf = malloc(keep ? keep : 1);
	if (!buf)
		return;
	len = pread(log_fd, buf, keep, size - (off_t)keep);
	if (len >= 0) {
		term_scan(&past, log_fd, size - (off_t)keep);
		n = term_skip(&past, buf, (size_t)len);
		if (ftruncate(log_fd, 0) == 0) {
			log_size = 0;
			write_log(modes, term_restore(&past, modes));
			write_log(buf + n, (size_t)len - n);
		}
	}
	free(buf);
}

/* A program that crashed, or was killed along with its session, leaves modes
** set. Have the log undo them, so they do not affect what follows. */
static void log_reset_modes(void)
{
	struct term_parser past = { 0 };
	unsigned char modes[TERM_EXTRA];

	if (log_fd < 0)
		return;
	term_scan(&past, log_fd, lseek(log_fd, 0, SEEK_END));
	write_log(modes, term_reset(&past, modes));
}

/*
** Open (or create) the session log, trimming it if it is over its cap.
** Returns the fd, ready for appending.
*/
static int open_log(const char *path)
{
	int fd;

	/* O_NOFOLLOW: refuse to open if the log path is a symlink. Combined
	** with the session-dir uid/mode check, this stops an attacker who
	** controls the session directory from redirecting the log into an
	** arbitrary file via a pre-placed symlink. */
	/* O_APPEND: 'atch clear' truncates the file behind our back; without it
	** the next write would land at the old offset, after a run of NULs. */
	fd = open(path, O_RDWR | O_CREAT | O_APPEND | O_NOFOLLOW, 0600);
	if (fd < 0)
		return -1;

	log_fd = fd;
	trim_log();
	log_reset_modes();
	return log_fd;
}

/* Write the pty-child PID to <sockname>.ppid for ancestry verification. */
static void write_session_ppid(pid_t pid)
{
	char ppid_path[600];
	int fd;
	char buf[32];
	int len;

	snprintf(ppid_path, sizeof(ppid_path), "%s.ppid", sockname);
	fd = open(ppid_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0)
		return;
	len = snprintf(buf, sizeof(buf), "%d\n", (int)pid);
	write(fd, buf, (size_t)len);
	close(fd);
}

/* Write end marker to log, close it, and unlink the socket. */
static void cleanup_session(void)
{
	char ppid_path[600];

	/* Don't let a signal restart the cleanup halfway through. */
	signal(SIGINT, SIG_IGN);
	signal(SIGTERM, SIG_IGN);

	if (log_fd >= 0) {
		time_t age = time(NULL) - master_start_time;
		char agebuf[32];
		char marker[160];

		format_age(age, agebuf, sizeof(agebuf));
		snprintf(marker, sizeof(marker),
			 "\r\n[%s: session '%s' ended after %s]\r\n", progname,
			 session_shortname(), agebuf);
		log_reset_modes();
		write_log(marker, strlen(marker));
		if (log_fd >= 0)
			close(log_fd);
		log_fd = -1;
	}
	unlink(sockname);
	snprintf(ppid_path, sizeof(ppid_path), "%s.ppid", sockname);
	unlink(ppid_path);
}

/* Signal */
static RETSIGTYPE master_die(int sig)
{
	/* Well, the child died. */
	if (sig == SIGCHLD) {
#ifdef BROKEN_MASTER
		/* Damn you Solaris! */
		close(the_pty.fd);
#endif
		return;
	}
	/* Not exit(): the signal may have interrupted an exit() in progress,
	 ** and calling it twice is undefined (musl aborts, skipping cleanup). */
	cleanup_session();
	_exit(1);
}

/* Sets a file descriptor to non-blocking mode. */
static int setnonblocking(int fd)
{
	int flags;

#if defined(O_NONBLOCK)
	flags = fcntl(fd, F_GETFL);
	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
		return -1;
	return 0;
#elif defined(FIONBIO)
	flags = 1;
	if (ioctl(fd, FIONBIO, &flags) < 0)
		return -1;
	return 0;
#else
#warning Do not know how to set non-blocking mode.
	return 0;
#endif
}

/* Initialize the pty structure. */
static int init_pty(char **argv, int statusfd)
{
	/* Use the original terminal's settings. We don't have to set the
	 ** window size here, because the attacher will send it in a packet. */
	the_pty.term = orig_term;
	memset(&the_pty.ws, 0, sizeof(struct winsize));

	/* Create the pty process */
	if (!dont_have_tty)
		the_pty.pid = forkpty(&the_pty.fd, NULL, &the_pty.term, NULL);
	else
		the_pty.pid = forkpty(&the_pty.fd, NULL, NULL, NULL);
	if (the_pty.pid < 0)
		return -1;
	else if (the_pty.pid == 0) {
		/* Child.. Execute the program. */
		/* SESSION_ENVVAR holds the colon-separated ancestry chain,
		 ** outermost first, ending with the current session's socket.
		 ** A single (non-nested) session has no colon. */
		{
			const char *prev = getenv(SESSION_ENVVAR);
			if (prev && *prev) {
				size_t len =
				    strlen(prev) + 1 + strlen(sockname) + 1;
				char *chain = malloc(len);
				if (chain) {
					snprintf(chain, len, "%s:%s", prev,
						 sockname);
					setenv(SESSION_ENVVAR, chain, 1);
					free(chain);
				}
			} else {
				setenv(SESSION_ENVVAR, sockname, 1);
			}
		}
		execvp(*argv, argv);

		/* Report the error to statusfd if we can, or stdout if we
		 ** can't. */
		if (statusfd != -1)
			dup2(statusfd, 1);
		else
			printf("%s", clear_csi_data());

		printf("%s: could not execute %s: %s\r\n", progname,
		       *argv, strerror(errno));
		fflush(stdout);
		_exit(127);
	}
	/* Parent.. Finish up and return */
#ifdef BROKEN_MASTER
	{
		char *buf;

		buf = ptsname(the_pty.fd);
		the_pty.slave = open(buf, O_RDWR | O_NOCTTY);
	}
#endif
	return 0;
}

/* Send a signal to the slave side of a pseudo-terminal. */
static void killpty(struct pty *pty, int sig)
{
	pid_t pgrp = -1;

#ifdef TIOCSIGNAL
	if (ioctl(pty->fd, TIOCSIGNAL, sig) >= 0)
		return;
#endif
#ifdef TIOCSIG
	if (ioctl(pty->fd, TIOCSIG, sig) >= 0)
		return;
#endif
#ifdef TIOCGPGRP
#ifdef BROKEN_MASTER
	if (ioctl(pty->slave, TIOCGPGRP, &pgrp) >= 0 && pgrp != -1 &&
	    kill(-pgrp, sig) >= 0)
		return;
#endif
	if (ioctl(pty->fd, TIOCGPGRP, &pgrp) >= 0 && pgrp != -1 &&
	    kill(-pgrp, sig) >= 0)
		return;
#endif

	/* Fallback using the child's pid. */
	kill(-pty->pid, sig);
}

/* Signal the whole session: the foreground job as well as the session's own
** process. They are in different process groups when a shell is running a
** job, and killing only the job would leave the session alive. */
static void kill_session(struct pty *pty, int sig)
{
	pid_t pgrp = tcgetpgrp(pty->fd);

	killpty(pty, sig);
	if (pgrp != pty->pid)
		kill(-pty->pid, sig);
}

/* Creates a new unix domain socket. */
static int create_socket(char *name)
{
	int s;
	struct sockaddr_un sockun;
	mode_t omask;

	if (strlen(name) > sizeof(sockun.sun_path) - 1)
		return socket_with_chdir(name, create_socket);

	/*
	** Use umask(0177) during bind so the kernel creates the socket file
	** with mode 0600 directly (0777 & ~0177 = 0600).  This ensures
	** S_IXUSR is never set on the socket file at any point during
	** creation, eliminating the TOCTOU window between bind(2) and the
	** subsequent chmod(2) that would otherwise let `atch list` briefly
	** see a newly-started session as [attached].
	*/
	omask = umask(0177);
	s = socket(PF_UNIX, SOCK_STREAM, 0);
	if (s < 0) {
		umask(omask);
		return -1;
	}
	sockun.sun_family = AF_UNIX;
	memcpy(sockun.sun_path, name, strlen(name) + 1);
	if (bind(s, (struct sockaddr *)&sockun, sizeof(sockun)) < 0) {
		umask(omask);
		close(s);
		return -1;
	}
	umask(omask);		/* umask always succeeds, errno is untouched. */
	if (listen(s, 128) < 0) {
		close(s);
		return -1;
	}
	if (setnonblocking(s) < 0) {
		close(s);
		return -1;
	}
	/* chmod it to enforce 0600 regardless of platform quirks */
	if (chmod(name, 0600) < 0) {
		close(s);
		return -1;
	}
	return s;
}

/* Update the modes on the socket. */
static void update_socket_modes(int exec)
{
	struct stat st;
	mode_t newmode;

	if (stat(sockname, &st) < 0)
		return;

	if (exec)
		newmode = st.st_mode | S_IXUSR;
	else
		newmode = st.st_mode & ~S_IXUSR;

	if (st.st_mode != newmode)
		chmod(sockname, newmode);
}

/* Append len bytes from buf to the scrollback ring buffer.
** If the buffer is full, the oldest bytes are overwritten. */
static void scrollback_append(const unsigned char *buf, size_t len)
{
	size_t i;

	for (i = 0; i < len; i++) {
		size_t wp =
		    (scrollback_head + scrollback_len) & (SCROLLBACK_SIZE - 1);
		if (scrollback_len < SCROLLBACK_SIZE) {
			scrollback_len++;
		} else {
			term_feed(&scrollback_past, &scrollback_buf[wp], 1,
				  NULL);
			scrollback_head =
			    (scrollback_head + 1) & (SCROLLBACK_SIZE - 1);
		}
		scrollback_buf[wp] = buf[i];
	}
}

/* Close the connection to a client and forget about it. */
static void drop_client(struct client *p)
{
	close(p->fd);
	if (p->next)
		p->next->pprev = p->pprev;
	*(p->pprev) = p->next;
	free(p->replay);
	free(p);
}

/* Drain pending scrollback data to client p's non-blocking socket.
** Sets p->attached = 1 when replay is complete. */
static void replay_drain(struct client *p)
{
	while (p->replay_pos < p->replay_len) {
		ssize_t n;

		n = write(p->fd, p->replay + p->replay_pos,
			  p->replay_len - p->replay_pos);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN)
				return;
			/* Write error: remove this client */
			drop_client(p);
			return;
		}
		p->replay_pos += (size_t)n;
	}
	free(p->replay);
	p->replay = NULL;
	p->replay_pos = p->replay_len = 0;
	p->attached = 1;
}

/* Begin scrollback replay to client p.
** Called from the MSG_ATTACH handler in client_activity. */
static void replay_start(struct client *p)
{
	struct term_parser past = scrollback_past, filter = { 0 };
	unsigned char modes[TERM_EXTRA], *ring, *out;
	size_t first = SCROLLBACK_SIZE - scrollback_head, n, skip;

	free(p->replay);
	p->replay = NULL;
	p->replay_pos = p->replay_len = 0;

	ring = malloc(SCROLLBACK_SIZE);
	/* modes, ring and a final flush */
	out = malloc(SCROLLBACK_SIZE + 3 * TERM_EXTRA);
	if (ring && out) {
		if (first > scrollback_len)
			first = scrollback_len;
		memcpy(ring, scrollback_buf + scrollback_head, first);
		memcpy(ring + first, scrollback_buf, scrollback_len - first);

		skip = term_skip(&past, ring, scrollback_len);
		n = term_feed(&filter, modes, term_restore(&past, modes), out);
		n += term_feed(&filter, ring + skip, scrollback_len - skip,
			       out + n);
		n += term_flush(&filter, out + n);
		p->replay = out;
		p->replay_len = n;
		out = NULL;
	}
	free(ring);
	free(out);
	replay_drain(p);
}

/* Process activity on the pty - Input and terminal changes are sent out to
** the attached clients. If the pty goes away, we die. */
static void pty_activity(int s)
{
	unsigned char buf[BUFSIZE];
	ssize_t len;
	struct client *p, *next;
	fd_set readfds, writefds;
	int highest_fd, nclients;

	/* Read the pty activity */
	len = read(the_pty.fd, buf, sizeof(buf));

	/* Error -> die */
	if (len <= 0) {
		int status;

		if (wait(&status) >= 0) {
			if (WIFEXITED(status))
				exit(WEXITSTATUS(status));
		}
		exit(1);
	}
	scrollback_append(buf, (size_t)len);
	write_log(buf, (size_t)len);
	if (log_size > log_max_size)
		trim_log();
#ifdef BROKEN_MASTER
	/* Get the current terminal settings. */
	if (tcgetattr(the_pty.slave, &the_pty.term) < 0)
		exit(1);
#else
	/* Get the current terminal settings. */
	if (tcgetattr(the_pty.fd, &the_pty.term) < 0)
		exit(1);
#endif

 top:
	/*
	 ** Wait until at least one client is writable. Also wait on the control
	 ** socket in case a new client tries to connect.
	 */
	FD_ZERO(&readfds);
	FD_ZERO(&writefds);
	FD_SET(s, &readfds);
	highest_fd = s;
	for (p = clients, nclients = 0; p; p = p->next) {
		if (!p->attached)
			continue;
		FD_SET(p->fd, &writefds);
		if (p->fd > highest_fd)
			highest_fd = p->fd;
		nclients++;
	}
	if (nclients == 0)
		return;
	if (select(highest_fd + 1, &readfds, &writefds, NULL, NULL) < 0)
		return;

	/* Send the data out to the clients. */
	for (p = clients, nclients = 0; p; p = next) {
		ssize_t written;

		next = p->next;
		if (!FD_ISSET(p->fd, &writefds))
			continue;

		written = 0;
		while (written < len) {
			ssize_t n = write(p->fd, buf + written, len - written);

			if (n > 0) {
				written += n;
				continue;
			} else if (n < 0 && errno == EINTR)
				continue;
			break;
		}
		if (written == len) {
			nclients++;
		} else if (errno != EAGAIN) {
			/* Write error: drop this client */
			drop_client(p);
		}
	}

	/* Try again if nothing happened. */
	if (!FD_ISSET(s, &readfds) && nclients == 0)
		goto top;
}

/* Process activity on the control socket */
static void control_activity(int s)
{
	int fd;
	struct client *p;

	/* Accept the new client and link it in. */
	fd = accept(s, NULL, NULL);
	if (fd < 0)
		return;
	else if (fd >= FD_SETSIZE || setnonblocking(fd) < 0) {
		/* select() cannot handle descriptors past FD_SETSIZE. */
		close(fd);
		return;
	}

	/* Link it in. */
	p = malloc(sizeof(struct client));
	if (!p) {
		close(fd);
		return;
	}
	p->fd = fd;
	p->attached = 0;
	p->replay = NULL;
	p->replay_pos = p->replay_len = 0;
	p->pprev = &clients;
	p->next = *(p->pprev);
	if (p->next)
		p->next->pprev = &p->next;
	*(p->pprev) = p;
}

/* Process activity from a client. */
static void client_activity(struct client *p)
{
	ssize_t len;
	struct packet pkt;

	/* Read the activity. */
	len = read(p->fd, &pkt, sizeof(struct packet));
	if (len < 0 && (errno == EAGAIN || errno == EINTR))
		return;

	/* Close the client on an error. */
	if (len != sizeof(struct packet)) {
		drop_client(p);
		return;
	}

	/* Push out data to the program. */
	if (pkt.type == MSG_PUSH) {
		if (pkt.len <= sizeof(pkt.u.buf))
			write_buf_or_fail(the_pty.fd, pkt.u.buf, pkt.len);
	}

	/* Attach or detach from the program. */
	else if (pkt.type == MSG_ATTACH) {
		if (pkt.len)
			p->attached = 1;	/* client loaded log; skip ring */
		else
			replay_start(p);
	} else if (pkt.type == MSG_DETACH)
		p->attached = 0;

	/* Window size change request, without a forced redraw. */
	else if (pkt.type == MSG_WINCH) {
		the_pty.ws = pkt.u.ws;
		ioctl(the_pty.fd, TIOCSWINSZ, &the_pty.ws);
	}

	/* Force a redraw using a particular method. */
	else if (pkt.type == MSG_REDRAW) {
		int method = pkt.len;

		/* If the client didn't specify a particular method, use
		 ** whatever we had on startup. */
		if (method == REDRAW_UNSPEC)
			method = redraw_method;
		if (method == REDRAW_NONE)
			return;

		/* Set the window size. */
		the_pty.ws = pkt.u.ws;
		ioctl(the_pty.fd, TIOCSWINSZ, &the_pty.ws);

		/* Send a ^L character if the terminal is in no-echo and
		 ** character-at-a-time mode. */
		if (method == REDRAW_CTRL_L) {
			char c = '\f';

			if (((the_pty.term.c_lflag & (ECHO | ICANON)) == 0) &&
			    (the_pty.term.c_cc[VMIN] == 1)) {
				write_buf_or_fail(the_pty.fd, &c, 1);
			}
		}
		/* Send a WINCH signal to the program. */
		else if (method == REDRAW_WINCH) {
			killpty(&the_pty, SIGWINCH);
		}
	}

	/* Send a signal to the child process. */
	else if (pkt.type == MSG_KILL) {
		int sig = pkt.len ? (int)(unsigned char)pkt.len : SIGTERM;
		kill_session(&the_pty, sig);
	}
}

/* The master process - It watches over the pty process and the attached */
/* clients. */
static void master_process(int s, char **argv, int waitattach, int statusfd)
{
	struct client *p, *next;
	fd_set readfds;
	fd_set writefds;
	int highest_fd;
	int nullfd;

	int has_attached_client = 0;

	/* Okay, disassociate ourselves from the original terminal, as we
	 ** don't care what happens to it. */
	setsid();

	/* Set a trap to write the end marker and unlink the socket when we die. */
	atexit(cleanup_session);

	/* Our parent sends SIGTERM if the program cannot be executed, so be
	 ** ready to clean up before starting it. (Handlers, unlike SIG_IGN
	 ** below, are not inherited across exec.) */
	signal(SIGINT, master_die);
	signal(SIGTERM, master_die);

	/* Create a pty in which the process is running. */
	signal(SIGCHLD, master_die);
	if (init_pty(argv, statusfd) < 0) {
		if (statusfd != -1)
			dup2(statusfd, 1);
		if (errno == ENOENT)
			printf("%s: Could not find a pty.\n", progname);
		else
			printf("%s: init_pty: %s\n", progname, strerror(errno));
		exit(1);
	}

	/* Record the pty-child PID for ancestry verification in attach_main.
	 * attach_main reads <sockname>.ppid to confirm that a process trying
	 * to attach is genuinely running inside this session before blocking
	 * a re-attach based on a potentially stale ATCH_SESSION value. */
	write_session_ppid(the_pty.pid);

	/* Set up some signals. */
	signal(SIGPIPE, SIG_IGN);
	signal(SIGXFSZ, SIG_IGN);
	signal(SIGHUP, SIG_IGN);
	signal(SIGTTIN, SIG_IGN);
	signal(SIGTTOU, SIG_IGN);

	/* Close statusfd, since we don't need it anymore. */
	if (statusfd != -1)
		close(statusfd);

	/* Make sure stdin/stdout/stderr point to /dev/null. We are now a
	 ** daemon. */
	nullfd = open("/dev/null", O_RDWR);
	dup2(nullfd, 0);
	dup2(nullfd, 1);
	dup2(nullfd, 2);
	if (nullfd > 2)
		close(nullfd);

	/* Loop forever. */
	while (1) {
		int new_has_attached_client = 0;

		/* Re-initialize the file descriptor sets for select. */
		FD_ZERO(&readfds);
		FD_ZERO(&writefds);
		FD_SET(s, &readfds);
		highest_fd = s;

		/*
		 ** When waitattach is set, wait until the client attaches
		 ** before trying to read from the pty.
		 */
		if (waitattach) {
			if (clients && clients->attached)
				waitattach = 0;
		} else {
			FD_SET(the_pty.fd, &readfds);
			if (the_pty.fd > highest_fd)
				highest_fd = the_pty.fd;
		}

		for (p = clients; p; p = p->next) {
			FD_SET(p->fd, &readfds);
			if (p->fd > highest_fd)
				highest_fd = p->fd;

			if (p->attached)
				new_has_attached_client = 1;

			if (p->replay) {
				FD_SET(p->fd, &writefds);
				if (p->fd > highest_fd)
					highest_fd = p->fd;
			}
		}

		/* chmod the socket if necessary. */
		if (has_attached_client != new_has_attached_client) {
			update_socket_modes(new_has_attached_client);
			has_attached_client = new_has_attached_client;
		}

		/* Wait for something to happen. */
		if (select(highest_fd + 1, &readfds, &writefds, NULL, NULL) < 0) {
			if (errno == EINTR || errno == EAGAIN)
				continue;
			exit(1);
		}

		/* New client? */
		if (FD_ISSET(s, &readfds))
			control_activity(s);
		/* Activity on a client? */
		for (p = clients; p; p = next) {
			next = p->next;
			if (FD_ISSET(p->fd, &readfds))
				client_activity(p);
		}
		/* Drain pending scrollback replay for writable clients. */
		for (p = clients; p; p = next) {
			next = p->next;
			if (p->replay && FD_ISSET(p->fd, &writefds))
				replay_drain(p);
		}
		/* pty activity? */
		if (FD_ISSET(the_pty.fd, &readfds))
			pty_activity(s);
	}
}

int master_main(char **argv, int waitattach, int dontfork)
{
	int fd[2] = { -1, -1 };
	int s;
	pid_t pid;

	/* Use a default redraw method if one hasn't been specified yet. */
	if (redraw_method == REDRAW_UNSPEC)
		redraw_method = dont_have_tty ? REDRAW_NONE : REDRAW_WINCH;

	/* Create the unix domain socket. */
	s = create_socket(sockname);
	if (s < 0) {
		if (errno == EADDRINUSE)
			printf("%s: session '%s' is already running\n",
			       progname, session_shortname());
		else
			printf("%s: %s: %s\n", progname, sockname,
			       strerror(errno));
		return 1;
	}

	/* Open the persistent session log (best-effort; ignore failures). */
	if (log_max_size > 0) {
		char log_path[600];

		snprintf(log_path, sizeof(log_path), "%s.log", sockname);
		log_fd = open_log(log_path);
	}
	master_start_time = time(NULL);
#if defined(F_SETFD) && defined(FD_CLOEXEC)
	fcntl(s, F_SETFD, FD_CLOEXEC);

	/* If FD_CLOEXEC works, create a pipe and use it to report any errors
	 ** that occur while trying to execute the program. */
	if (dontfork) {
		fd[1] = dup(2);
		if (fcntl(fd[1], F_SETFD, FD_CLOEXEC) < 0) {
			close(fd[1]);
			fd[1] = -1;
		}
	} else if (pipe(fd) >= 0) {
		if (fcntl(fd[0], F_SETFD, FD_CLOEXEC) < 0 ||
		    fcntl(fd[1], F_SETFD, FD_CLOEXEC) < 0) {
			close(fd[0]);
			close(fd[1]);
			fd[0] = fd[1] = -1;
		}
	}
#endif

	if (dontfork) {
		master_process(s, argv, waitattach, fd[1]);
		return 0;
	}

	/* Fork off so we can daemonize and such */
	pid = fork();
	if (pid < 0) {
		printf("%s: fork: %s\n", progname, strerror(errno));
		cleanup_session();
		return 1;
	} else if (pid == 0) {
		/* Child - this becomes the master */
		if (fd[0] != -1)
			close(fd[0]);
		master_process(s, argv, waitattach, fd[1]);
		return 0;
	}
	/* Parent - just return. */

#if defined(F_SETFD) && defined(FD_CLOEXEC)
	/* Check if an error occurred while trying to execute the program. */
	if (fd[0] != -1) {
		char buf[1024];
		ssize_t len;

		close(fd[1]);
		len = read(fd[0], buf, sizeof(buf));
		if (len > 0) {
			do {
				write_buf_or_fail(2, buf, len);
				len = read(fd[0], buf, sizeof(buf));
			} while (len > 0);

			kill(pid, SIGTERM);
			return 1;
		}
		close(fd[0]);
	}
#endif
	close(s);
	return 0;
}

#if !defined(HAVE_PTY_H) && !defined(HAVE_LIBUTIL_H)
/* openpty: Use /dev/ptmx and Unix98 if we have it. */
int
openpty(int *amaster, int *aslave, char *name, struct termios *termp,
	struct winsize *winp)
{
	int master = -1, slave = -1;
	char *buf;

	master = open("/dev/ptmx", O_RDWR);
	if (master < 0)
		return -1;
	if (grantpt(master) < 0)
		goto fail;
	if (unlockpt(master) < 0)
		goto fail;
	buf = ptsname(master);
	if (!buf)
		goto fail;

	slave = open(buf, O_RDWR | O_NOCTTY);
	if (slave < 0)
		goto fail;

#ifdef I_PUSH
	if (ioctl(slave, I_PUSH, "ptem") < 0)
		goto fail;
	if (ioctl(slave, I_PUSH, "ldterm") < 0)
		goto fail;
#endif

	*amaster = master;
	*aslave = slave;
	if (name)
		strcpy(name, buf);
	if (termp)
		tcsetattr(slave, TCSAFLUSH, termp);
	if (winp)
		ioctl(slave, TIOCSWINSZ, winp);
	return 0;

fail:
	if (master >= 0)
		close(master);
	if (slave >= 0)
		close(slave);
	return -1;
}

pid_t
forkpty(int *amaster, char *name, struct termios *termp, struct winsize *winp)
{
	pid_t pid;
	int master, slave;

	if (openpty(&master, &slave, name, termp, winp) < 0)
		return -1;
	*amaster = master;

	/* Fork off... */
	pid = fork();
	if (pid < 0)
		return -1;
	else if (pid == 0) {
		setsid();
#ifdef TIOCSCTTY
		if (ioctl(slave, TIOCSCTTY, NULL) < 0)
			_exit(1);
#else
		{
			char *buf = ptsname(master);
			int fd = open(buf, O_RDWR);
			close(fd);
		}
#endif
		dup2(slave, 0);
		dup2(slave, 1);
		dup2(slave, 2);

		if (slave > 2)
			close(slave);
		close(master);
		return 0;
	} else {
		close(slave);
		return pid;
	}
}
#endif				/* !HAVE_PTY_H && !HAVE_LIBUTIL_H */

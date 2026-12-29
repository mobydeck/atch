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

#if defined(__APPLE__) || defined(__FreeBSD__)
#include <sys/sysctl.h>
#endif
#ifdef __FreeBSD__
#include <sys/user.h>
#endif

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

/* Data waiting to be written: len bytes, starting at buf + pos. */
struct queue {
	unsigned char *buf;
	size_t pos, len, size;
};

/* Stop reading from the program while every attached client has this much
** output waiting. The program then has to wait for the fastest one. */
#define OUTPUT_HIGH (64 * 1024)
/* A client that falls this far behind another skips ahead. */
#define OUTPUT_MAX (1024 * 1024 + 2 * SCROLLBACK_SIZE)
/* Stop accepting input while this much is waiting for the program. */
#define INPUT_MAX (64 * 1024)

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
	/* Whether it is sending input (see INPUT_MAX). */
	int pushing;
	/* Output it has not taken yet. */
	struct queue out;
	/* The packet being received, and how much of it has arrived. */
	struct packet pkt;
	size_t pkt_len;
	/* The new name for the session, while it is being received. */
	char newname[256];
	size_t newname_len;
};

/* The list of connected clients. */
static struct client *clients;
/* The pseudo-terminal created for the child process. */
static struct pty the_pty;
/* Input the program has not read yet. */
static struct queue pty_input;
/* Set by SIGCHLD, see program_ended(). */
static volatile sig_atomic_t child_changed;
static int program_status;
/* Set when nothing has the terminal open, although the program may be alive. */
static int pty_closed;
/* Set when a client has asked to end the session. */
static int kill_requested;
/* Until when to check if the program needs a SIGHUP, when to send the next one,
** see hang_up(), and the process group of the client that asked. */
static long long hangup_end, hangup_next;
static pid_t killer_pgrp;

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
	fd = open(path, O_RDWR | O_CREAT | O_APPEND | O_NOFOLLOW |
		  O_CLOEXEC, 0600);
	if (fd < 0)
		return -1;

	log_fd = fd;
	trim_log();
	log_reset_modes();
	return log_fd;
}

/* Write the pty-child PID and our path to <sockname>.ppid, see
** read_session_id(). */
static void write_session_ppid(pid_t pid)
{
	char ppid_path[600];
	int fd;
	char buf[700];
	int len;

	snprintf(ppid_path, sizeof(ppid_path), "%s.ppid", sockname);
	fd = open(ppid_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0)
		return;
	len = snprintf(buf, sizeof(buf), "%d\n%s\n", (int)pid, sockname);
	if (len >= (int)sizeof(buf))	/* do without the path */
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
		child_changed = 1;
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

static long long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/* Has the program been told to ignore SIGTERM? Interactive shells do that. */
static int ignores_sigterm(pid_t pid)
{
#if defined(__linux__)
	char line[256];
	unsigned long long ignored = 0;
	FILE *f;

	snprintf(line, sizeof(line), "/proc/%d/status", (int)pid);
	f = fopen(line, "re");
	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f))
		if (sscanf(line, "SigIgn: %llx", &ignored) == 1)
			break;
	fclose(f);
	return (ignored >> (SIGTERM - 1)) & 1;
#elif defined(__APPLE__) || defined(__FreeBSD__)
	int mib[] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, (int)pid };
	struct kinfo_proc info;
	size_t size = sizeof(info);

	if (sysctl(mib, 4, &info, &size, NULL, 0) < 0 || size == 0)
		return 0;
#ifdef __APPLE__
	return (info.kp_proc.p_sigignore & sigmask(SIGTERM)) != 0;
#else
	return sigismember(&info.ki_sigignore, SIGTERM) == 1;
#endif
#else
	(void)pid;
	return 0;
#endif
}

/*
** After SIGTERM: a shell ignores that, but ends on SIGHUP and passes it on to
** its background jobs, as if a terminal window was closed. Others do not get
** one, it could interrupt them while they are cleaning up. For the same reason,
** wait until the shell's foreground job is gone (unless that is 'atch kill').
** Repeat it: bash can miss a signal that arrives just before it waits for input.
*/
static void hang_up(void)
{
	long long now = now_ms();
	pid_t pgrp;

	if (now >= hangup_end) {
		hangup_end = 0;
		return;
	}
	if (now < hangup_next)
		return;
	pgrp = tcgetpgrp(the_pty.fd);
	if ((pgrp == the_pty.pid || (pgrp > 0 && pgrp == killer_pgrp)) &&
	    ignores_sigterm(the_pty.pid)) {
		kill(the_pty.pid, SIGHUP);
		hangup_next = now + 1000;
	}
}

/* Has the program ended? Background jobs may still be using the terminal. */
static int program_ended(void)
{
	static int ended;

	/* SIGCHLD is also sent when it is suspended. */
	if (child_changed && !ended) {
		child_changed = 0;
		ended = waitpid(the_pty.pid, &program_status, WNOHANG) ==
		    the_pty.pid;
	}
	return ended;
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
	/* chmod it to enforce 0600 regardless of platform quirks */
	if (listen(s, 128) < 0 || setnonblocking(s) < 0 ||
	    chmod(name, 0600) < 0) {
		int saved_errno = errno;

		close(s);
		unlink(name);
		errno = saved_errno;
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

static int queue_add(struct queue *q, const unsigned char *buf, size_t len)
{
	if (!len)
		return 0;
	if (q->pos && q->pos + q->len + len > q->size) {
		memmove(q->buf, q->buf + q->pos, q->len);
		q->pos = 0;
	}
	if (q->pos + q->len + len > q->size) {
		size_t size = 2 * (q->len + len);
		unsigned char *p = realloc(q->buf, size);

		if (!p)
			return -1;
		q->buf = p;
		q->size = size;
	}
	memcpy(q->buf + q->pos + q->len, buf, len);
	q->len += len;
	return 0;
}

static void queue_clear(struct queue *q)
{
	free(q->buf);
	memset(q, 0, sizeof(*q));
}

/* Write as much as fd takes without blocking. Returns -1 on error. */
static int queue_write(struct queue *q, int fd)
{
	while (q->len > 0) {
		ssize_t n = write(fd, q->buf + q->pos, q->len);

		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && errno == EAGAIN)
			return 0;
		if (n <= 0)
			return -1;
		q->pos += (size_t)n;
		q->len -= (size_t)n;
	}
	queue_clear(q);
	return 0;
}

/* Close the connection to a client and forget about it. */
static void drop_client(struct client *p)
{
	close(p->fd);
	if (p->next)
		p->next->pprev = p->pprev;
	*(p->pprev) = p->next;
	queue_clear(&p->out);
	free(p);
}

/* Queue the scrollback for client p, or only its last 'lines' lines if that
** is not negative. */
static int queue_replay(struct client *p, int lines)
{
	struct term_parser past = scrollback_past, filter = { 0 };
	unsigned char modes[TERM_EXTRA], *ring, *out;
	size_t first = SCROLLBACK_SIZE - scrollback_head, n, skip = 0;
	int ret = -1;

	ring = malloc(SCROLLBACK_SIZE);
	/* modes, ring and a final flush */
	out = malloc(SCROLLBACK_SIZE + 3 * TERM_EXTRA);
	if (ring && out) {
		if (first > scrollback_len)
			first = scrollback_len;
		memcpy(ring, scrollback_buf + scrollback_head, first);
		memcpy(ring + first, scrollback_buf, scrollback_len - first);

		if (lines >= 0) {
			for (skip = scrollback_len; skip > 0; skip--)
				if (ring[skip - 1] == '\n' && lines-- == 0)
					break;
			term_feed(&past, ring, skip, NULL);
		}
		skip += term_skip(&past, ring + skip, scrollback_len - skip);
		n = term_feed(&filter, modes, term_restore(&past, modes), out);
		n += term_feed(&filter, ring + skip, scrollback_len - skip,
			       out + n);
		n += term_flush(&filter, out + n);
		ret = queue_add(&p->out, out, n);
	}
	free(ring);
	free(out);
	return ret;
}

/* Send output that is already in the scrollback to client p. */
static int send_output(struct client *p, const unsigned char *buf, size_t len)
{
	if (p->out.len + len <= OUTPUT_MAX)
		return queue_add(&p->out, buf, len);

	/* Too far behind: cancel the sequence it may be in the middle of, and
	 ** continue with the most recent output. */
	queue_clear(&p->out);
	if (queue_add(&p->out, (const unsigned char *)"\030", 1) < 0)
		return -1;
	return queue_replay(p, -1);
}

/* The program has ended. Give clients a chance to receive the last of its
** output, as long as they are still taking some. */
static void drain_clients(void)
{
	struct client *p, *next;
	struct timeval tv;
	fd_set writefds;
	int highest_fd, n;

	for (;;) {
		FD_ZERO(&writefds);
		highest_fd = -1;
		for (p = clients; p; p = p->next) {
			if (!p->out.len)
				continue;
			FD_SET(p->fd, &writefds);
			if (p->fd > highest_fd)
				highest_fd = p->fd;
		}
		if (highest_fd < 0)
			return;
		tv.tv_sec = kill_requested ? 0 : 5;
		tv.tv_usec = kill_requested ? 500000 : 0;
		n = select(highest_fd + 1, NULL, &writefds, NULL, &tv);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return;
		for (p = clients; p; p = next) {
			next = p->next;
			if (FD_ISSET(p->fd, &writefds) &&
			    queue_write(&p->out, p->fd) < 0)
				drop_client(p);
		}
	}
}

/* Is there a reason to leave the program's output in the pty for now? */
static int output_blocked(void)
{
	struct client *p;
	int blocked = 0;

	if (program_ended())
		return 0;
	for (p = clients; p; p = p->next) {
		if (!p->attached)
			continue;
		if (p->out.len < OUTPUT_HIGH)
			return 0;
		blocked = 1;
	}
	return blocked;
}

/* The program has ended, and so do we. */
static void end_session(void)
{
	drain_clients();
	exit(WIFEXITED(program_status) ? WEXITSTATUS(program_status) : 1);
}

/* Process activity on the pty - Input and terminal changes are sent out to
** the attached clients. Returns 0 if there was nothing to read. */
static int pty_activity(void)
{
	unsigned char buf[BUFSIZE];
	ssize_t len;
	struct client *p, *next;

	/* Read the pty activity */
	len = read(the_pty.fd, buf, sizeof(buf));
	if (len < 0 && (errno == EAGAIN || errno == EINTR))
		return 0;
	if (len <= 0) {
		pty_closed = 1;
		return 0;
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

	/* Send the data out to the clients. */
	for (p = clients; p; p = next) {
		next = p->next;
		if (p->attached && (send_output(p, buf, (size_t)len) < 0 ||
				    queue_write(&p->out, p->fd) < 0))
			drop_client(p);
	}
	return 1;
}

/* We were asked to end the session and the program is gone. Read what it has
** left behind, but do not wait for background jobs. */
static void end_killed_session(void)
{
	int i;

	for (i = 0; i < 256; i++) {
		struct timeval tv = { 0, 20000 };
		fd_set readfds;

		FD_ZERO(&readfds);
		FD_SET(the_pty.fd, &readfds);
		if (select(the_pty.fd + 1, &readfds, NULL, NULL, &tv) <= 0 ||
		    !pty_activity())
			break;
	}
	end_session();
}

/* Send input to the program, without waiting for it to be read. */
static void send_input(const unsigned char *buf, size_t len)
{
	if (queue_add(&pty_input, buf, len) < 0 ||
	    queue_write(&pty_input, the_pty.fd) < 0)
		queue_clear(&pty_input);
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
	p = calloc(1, sizeof(struct client));
	if (!p) {
		close(fd);
		return;
	}
	p->fd = fd;
	p->pprev = &clients;
	p->next = *(p->pprev);
	if (p->next)
		p->next->pprev = &p->next;
	*(p->pprev) = p;
}

/* Give the session a new name, unless that is taken. */
static void rename_session(const char *newname)
{
	static const char *suffix[] = { ".log", ".ppid", "" };
	const char *slash = strrchr(sockname, '/');
	int dirlen = slash ? (int)(slash - sockname) + 1 : 0;
	char *path, from[620], to[620];
	struct stat st;
	sigset_t block, old;
	int i;

	if (!*newname || strpbrk(newname, "/:\n") ||
	    dirlen + strlen(newname) >= 600 || strlen(sockname) >= 600)
		return;
	path = malloc((size_t)dirlen + strlen(newname) + 1);
	if (!path)
		return;
	sprintf(path, "%.*s%s", dirlen, sockname, newname);
	snprintf(to, sizeof(to), "%s.log", path);
	if (lstat(path, &st) == 0 || lstat(to, &st) == 0) {
		free(path);
		return;
	}

	/* cleanup_session() needs to know the right name. The socket goes
	 ** last, that is what the client is waiting for. */
	sigemptyset(&block);
	sigaddset(&block, SIGINT);
	sigaddset(&block, SIGTERM);
	sigprocmask(SIG_BLOCK, &block, &old);
	for (i = 0; i < 3; i++) {
		snprintf(from, sizeof(from), "%s%s", sockname, suffix[i]);
		snprintf(to, sizeof(to), "%s%s", path, suffix[i]);
		if (rename(from, to) < 0 && !*suffix[i])
			break;
	}
	if (i == 3) {
		sockname = path;
	} else {		/* put the others back */
		while (i-- > 0) {
			snprintf(from, sizeof(from), "%s%s", path, suffix[i]);
			snprintf(to, sizeof(to), "%s%s", sockname, suffix[i]);
			rename(from, to);
		}
		free(path);
	}
	sigprocmask(SIG_SETMASK, &old, NULL);
}

/* Process activity from a client. */
static void client_activity(struct client *p)
{
	ssize_t len;
	struct packet pkt;
	int lines;

	/* Read the activity. */
	len = read(p->fd, (char *)&p->pkt + p->pkt_len,
		   sizeof(struct packet) - p->pkt_len);
	if (len < 0 && (errno == EAGAIN || errno == EINTR))
		return;

	/* Close the client on an error. */
	if (len <= 0) {
		drop_client(p);
		return;
	}

	/* A packet can arrive in pieces. */
	p->pkt_len += (size_t)len;
	if (p->pkt_len < sizeof(struct packet))
		return;
	pkt = p->pkt;
	p->pkt_len = 0;
	p->pushing = pkt.type == MSG_PUSH;

	/* Push out data to the program. */
	if (pkt.type == MSG_PUSH) {
		if (pkt.len <= sizeof(pkt.u.buf))
			send_input(pkt.u.buf, pkt.len);
	}

	/* Attach or detach from the program. */
	else if (pkt.type == MSG_ATTACH) {
		p->attached = 1;
		/* Skip the replay if the client has loaded the log. Without
		 ** logging, all it can have found is that of an older session. */
		memcpy(&lines, pkt.u.buf, sizeof(lines));
		if ((!pkt.len || log_fd < 0) &&
		    (queue_replay(p, lines - 1) < 0 || queue_write(&p->out, p->fd) < 0))
			drop_client(p);
	} else if (pkt.type == MSG_DETACH) {
		p->attached = 0;
		queue_clear(&p->out);
	}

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
				send_input((unsigned char *)&c, 1);
			}
		}
		/* Send a WINCH signal to the program. */
		else if (method == REDRAW_WINCH) {
			killpty(&the_pty, SIGWINCH);
		}
	}

	/* Rename the session. */
	else if (pkt.type == MSG_RENAME) {
		if (pkt.len > sizeof(pkt.u.buf) ||
		    p->newname_len + pkt.len >= sizeof(p->newname))
			return;
		memcpy(p->newname + p->newname_len, pkt.u.buf, pkt.len);
		p->newname_len += pkt.len;
		p->newname[p->newname_len] = '\0';
		if (!pkt.len) {
			rename_session(p->newname);
			p->newname_len = 0;
		}
	}

	/* Send a signal to the child process. */
	else if (pkt.type == MSG_KILL) {
		int sig = pkt.len ? (int)(unsigned char)pkt.len : SIGTERM;
		int pgrp;

		memcpy(&pgrp, pkt.u.buf, sizeof(pgrp));
		killer_pgrp = pgrp;
		kill_requested = 1;
		/* The client gives up after 5 seconds. */
		hangup_end = sig == SIGTERM ? now_ms() + 5000 : 0;
		hangup_next = 0;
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
	sigset_t block, unblocked;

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

	setnonblocking(the_pty.fd);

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

	/* Only while waiting, so that we do not miss it. */
	sigemptyset(&block);
	sigaddset(&block, SIGCHLD);
	sigprocmask(SIG_BLOCK, &block, &unblocked);
	sigdelset(&unblocked, SIGCHLD);

	/* Loop forever. */
	while (1) {
		int new_has_attached_client = 0;
		struct timespec tv = { 1, 0 };
		int n;

		if (program_ended()) {
			if (kill_requested)
				end_killed_session();
			if (pty_closed)
				end_session();
		} else if (hangup_end) {
			hang_up();
			tv.tv_sec = 0;
			tv.tv_nsec = 50 * 1000000;
		}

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
		} else if (!pty_closed && !output_blocked()) {
			FD_SET(the_pty.fd, &readfds);
		}
		if (pty_input.len)
			FD_SET(the_pty.fd, &writefds);
		if (the_pty.fd > highest_fd)
			highest_fd = the_pty.fd;

		for (p = clients; p; p = p->next) {
			/* The program is not reading: leave further input
			 ** where it is, but keep listening to others. */
			if (!p->pushing || pty_input.len < INPUT_MAX)
				FD_SET(p->fd, &readfds);
			if (p->out.len)
				FD_SET(p->fd, &writefds);
			if (p->fd > highest_fd)
				highest_fd = p->fd;

			if (p->attached)
				new_has_attached_client = 1;
		}

		/* chmod the socket if necessary. */
		if (has_attached_client != new_has_attached_client) {
			update_socket_modes(new_has_attached_client);
			has_attached_client = new_has_attached_client;
		}

		/* Wait for something to happen. The program can open the
		 ** terminal again, so check for that now and then. */
		n = pselect(highest_fd + 1, &readfds, &writefds, NULL,
			    pty_closed || hangup_end ? &tv : NULL, &unblocked);
		if (n < 0) {
			if (errno == EINTR || errno == EAGAIN)
				continue;
			exit(1);
		}
		if (n == 0)
			pty_closed = 0;

		/* New client? */
		if (FD_ISSET(s, &readfds))
			control_activity(s);
		/* Activity on a client? */
		for (p = clients; p; p = next) {
			next = p->next;
			if (FD_ISSET(p->fd, &readfds))
				client_activity(p);
		}
		/* Send pending output to writable clients. */
		for (p = clients; p; p = next) {
			next = p->next;
			if (FD_ISSET(p->fd, &writefds) &&
			    queue_write(&p->out, p->fd) < 0)
				drop_client(p);
		}
		/* Send pending input to the program. */
		if (FD_ISSET(the_pty.fd, &writefds) &&
		    queue_write(&pty_input, the_pty.fd) < 0)
			queue_clear(&pty_input);
		/* pty activity? */
		if (FD_ISSET(the_pty.fd, &readfds))
			pty_activity();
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

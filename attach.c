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

#ifndef VDISABLE
#ifdef _POSIX_VDISABLE
#define VDISABLE _POSIX_VDISABLE
#else
#define VDISABLE 0377
#endif
#endif

/* ── ancestry helpers ────────────────────────────────────────────────────── */

/*
** Return the parent PID of 'pid'.
** Returns 0 on failure (pid not found or permission denied).
** Portable across Linux (/proc), macOS (libproc) and FreeBSD (sysctl, since
** /proc is usually not mounted there).
*/
#ifdef __APPLE__
#include <libproc.h>
static pid_t get_parent_pid(pid_t pid)
{
	struct proc_bsdinfo info;

	if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0,
			 &info, sizeof(info)) <= 0)
		return 0;
	return (pid_t)info.pbi_ppid;
}
#elif defined(__FreeBSD__)
#include <sys/sysctl.h>
#include <sys/user.h>
static pid_t get_parent_pid(pid_t pid)
{
	int mib[] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, (int)pid };
	struct kinfo_proc info;
	size_t size = sizeof(info);

	if (sysctl(mib, 4, &info, &size, NULL, 0) < 0 || size == 0)
		return 0;
	return info.ki_ppid;
}
#else
static pid_t get_parent_pid(pid_t pid)
{
	char path[64];
	FILE *f;
	pid_t ppid = 0;
	char line[256];

	snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
	f = fopen(path, "r");
	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, "PPid: %d", &ppid) == 1)
			break;
	}
	fclose(f);
	return ppid;
}
#endif

/*
** Return 1 if 'ancestor_pid' is equal to, or an ancestor of, 'child_pid'.
** Walks the process tree upward; gives up after 1024 steps to avoid loops.
*/
static int is_ancestor(pid_t ancestor_pid, pid_t child_pid)
{
	pid_t p = child_pid;
	int steps = 0;

	while (p > 1 && steps < 1024) {
		if (p == ancestor_pid)
			return 1;
		p = get_parent_pid(p);
		steps++;
	}
	/* Also check the final value (handles the p == ancestor_pid == 1 edge) */
	return (p == ancestor_pid);
}

/*
** Read '<sockpath>.ppid', which the master writes when it starts the program:
** the PID of the program and the path the session had at that time. The latter
** is how the session's own environment refers to it, even once it is renamed.
** Returns 0 if there is no such file.
*/
static pid_t read_session_id(const char *sockpath, char *origin, size_t size)
{
	char ppid_path[620];
	FILE *f;
	long pid = 0;

	snprintf(origin, size, "%s", sockpath);
	snprintf(ppid_path, sizeof(ppid_path), "%s.ppid", sockpath);
	f = fopen(ppid_path, "r");
	if (!f)
		return 0;
	if (fscanf(f, "%ld", &pid) != 1)
		pid = 0;
	else if (fgetc(f) == '\n') {
		char line[600];

		if (fgets(line, sizeof(line), f)) {
			line[strcspn(line, "\n")] = '\0';
			snprintf(origin, size, "%s", line);
		}
	}
	fclose(f);
	return (pid > 0) ? (pid_t)pid : 0;
}

/*
** Find the session whose program is 'pid', or if that is 0, one that was
** started as 'path'. With 'innermost', it also has to be a session that we are
** running in. Looks in the directory of 'path'. Returns 1 if found.
*/
static int find_session(const char *path, pid_t pid, int innermost, char *out,
			size_t size)
{
	const char *slash = strrchr(path, '/');
	int dirlen = slash ? (int)(slash - path) : 0;
	char dir[600], candidate[600], origin[600];
	struct dirent *ent;
	size_t len;
	int found = 0;
	pid_t p;
	DIR *d;

	snprintf(dir, sizeof(dir), "%.*s", dirlen, path);
	d = opendir(slash ? (dirlen ? dir : "/") : ".");
	if (!d)
		return 0;
	while (!found && (ent = readdir(d)) != NULL) {
		len = strlen(ent->d_name);
		if (len <= 5 || strcmp(ent->d_name + len - 5, ".ppid") != 0)
			continue;
		if (snprintf(candidate, sizeof(candidate), "%s%s%.*s", dir,
			     slash ? "/" : "", (int)len - 5, ent->d_name) >=
		    (int)sizeof(candidate))
			continue;
		p = read_session_id(candidate, origin, sizeof(origin));
		if (!p || (pid ? p != pid : strcmp(origin, path) != 0))
			continue;
		if (innermost && !is_ancestor(p, getpid()))
			continue;
		snprintf(out, size, "%s", candidate);
		found = 1;
	}
	closedir(d);
	return found;
}

/*
** Copy the current path of the session that SESSION_ENVVAR calls 'path' to
** 'out'. It differs if the session was renamed. 'innermost' says that it is
** the last one in the list, which is the only one that can be verified.
*/
void resolve_session(const char *path, int innermost, char *out, size_t size)
{
	char origin[600];
	pid_t pid = read_session_id(path, origin, sizeof(origin));

	if (!(pid && strcmp(origin, path) == 0 &&
	      (!innermost || is_ancestor(pid, getpid()))) &&
	    find_session(path, 0, innermost, out, size))
		return;
	snprintf(out, size, "%s", path);
}

/*
** Return 1 if the current process is genuinely running inside the session
** whose socket path is 'sockpath'. If there is no .ppid file or the PID in it
** is not an ancestor, the ATCH_SESSION variable is considered stale and the
** guard is skipped.
*/
static int session_is_ancestor(const char *sockpath)
{
	char origin[600];
	pid_t pid = read_session_id(sockpath, origin, sizeof(origin));

	return pid && is_ancestor(pid, getpid());
}

/* ─────────────────────────────────────────────────────────────────────────── */

/*
** The current terminal settings. After coming back from a suspend, we
** restore this.
*/
static struct termios cur_term;
/* 1 if the window size changed */
static volatile sig_atomic_t win_changed;
/* Non-zero if a fatal signal was received; stores the signal number. */
static volatile sig_atomic_t die_signal;
/* Socket creation time, used to compute session age in messages. */
time_t session_start;

/* What we have sent to the user's terminal. */
static struct term_parser term;
/* The program of the session we are attached to. */
static pid_t session_pid;

/* Undo the modes the session has set on the user's terminal. */
static void leave_modes(void)
{
	unsigned char buf[TERM_EXTRA];
	size_t n = term_reset(&term, buf);

	if (!no_ansiterm)
		fwrite(buf, 1, n, stdout);
	fflush(stdout);
}

char const *clear_csi_data(void)
{
	if (no_ansiterm || clear_method == CLEAR_NONE ||
	    (clear_method == CLEAR_UNSPEC && dont_have_tty))
		return "\r\n";
	/* CLEAR_MOVE, or CLEAR_UNSPEC with a real tty: move to bottom */
	return "\033[999H\r\n";
}

/* Tell the user how the attachment ended, on a terminal in its usual state. */
static void session_message(const char *what)
{
	char age[32], path[600];

	/* It may have been renamed. */
	if (session_pid && read_session_id(sockname, path, sizeof(path)) !=
	    session_pid && find_session(sockname, session_pid, 0, path,
					sizeof(path)))
		sockname = strdup(path);

	session_age(age, sizeof(age));
	leave_modes();
	printf("%s[%s: session '%s' %s after %s]\r\n", clear_csi_data(),
	       progname, session_shortname(), what, age);
}

/* Exit promptly once the main thread notices a fatal signal.
 * If terminal output itself is wedged, skip stdio entirely. */
static void exit_for_deferred_signal(int can_print)
{
	int sig = die_signal;
	char what[64];

	if (!sig)
		return;
	if (!can_print) {
		tcsetattr(0, TCSANOW, &orig_term);
		_exit(1);
	}
	if (sig == SIGHUP || sig == SIGINT) {
		session_message("detached");
	} else {
		snprintf(what, sizeof(what), "got signal %d - exiting", sig);
		session_message(what);
	}
	exit(1);
}

/* Write all of buf to fd, retrying on short writes and EINTR.
** Returns 0 on success, -1 on failure (errno is set). */
static int write_all(int fd, const void *buf, size_t count)
{
	while (count != 0) {
		ssize_t ret = write(fd, buf, count);

		if (ret > 0) {
			buf = (const char *)buf + ret;
			count -= ret;
		} else if (ret < 0 && errno == EINTR) {
			if (die_signal)
				return -1;
			continue;
		} else {
			/* ret == 0 (no progress) or ret < 0 (real error) */
			if (ret == 0)
				errno = EIO;
			return -1;
		}
	}
	return 0;
}

/* Write buf to fd handling partial writes. Exit on failure. */
void write_buf_or_fail(int fd, const void *buf, size_t count)
{
	if (write_all(fd, buf, count) < 0) {
		exit_for_deferred_signal(fd != 1);
		if (session_start)
			session_message("write failed");
		else
			printf("%s[%s: write failed]\r\n",
			       clear_csi_data(), progname);
		exit(1);
	}
}

/* Write pkt to fd. Exit on failure. */
void write_packet_or_fail(int fd, const struct packet *pkt)
{
	write_buf_or_fail(fd, pkt, sizeof(struct packet));
}

/* Restores the original terminal settings. */
static void restore_term(void)
{
	leave_modes();
	tcsetattr(0, TCSADRAIN, &orig_term);
	if (!no_ansiterm) {
		printf("\033[0m\033[?25h");
	}
	fflush(stdout);
	if (no_ansiterm)
		(void)system("tput init 2>/dev/null");
}

/* Connects to a unix domain socket */
static int connect_socket(char *name)
{
	int s;
	struct sockaddr_un sockun;

	if (strlen(name) > sizeof(sockun.sun_path) - 1)
		return socket_with_chdir(name, connect_socket);

	s = socket(PF_UNIX, SOCK_STREAM, 0);
	if (s < 0)
		return -1;
	sockun.sun_family = AF_UNIX;
	memcpy(sockun.sun_path, name, strlen(name) + 1);
	if (connect(s, (struct sockaddr *)&sockun, sizeof(sockun)) < 0) {
		close(s);

		/* ECONNREFUSED is also returned for regular files, so make
		 ** sure we are trying to connect to a socket. */
		if (errno == ECONNREFUSED) {
			struct stat st;

			if (stat(name, &st) < 0)
				return -1;
			else if (!S_ISSOCK(st.st_mode))
				errno = ENOTSOCK;
		}
		return -1;
	}
	return s;
}

void format_age(time_t secs, char *buf, size_t size)
{
	int d = (int)(secs / 86400);
	int h = (int)((secs % 86400) / 3600);
	int m = (int)((secs % 3600) / 60);
	int s = (int)(secs % 60);

	if (d > 0)
		snprintf(buf, size, "%dd %dh %dm %ds", d, h, m, s);
	else if (h > 0)
		snprintf(buf, size, "%dh %dm %ds", h, m, s);
	else if (m > 0)
		snprintf(buf, size, "%dm %ds", m, s);
	else
		snprintf(buf, size, "%ds", s);
}

void session_age(char *buf, size_t size)
{
	time_t now = time(NULL);
	format_age(now > session_start ? now - session_start : 0, buf, size);
}

/* Signal -- only set a flag; all non-trivial work happens in the main loop. */
static RETSIGTYPE die(int sig)
{
	die_signal = sig;
}

/* Window size change -- only set a flag. */
static RETSIGTYPE win_change(ATTRIBUTE_UNUSED int sig)
{
	win_changed = 1;
}

/* Half-close the connection and discard output until the master hangs up, so
** that it has processed everything we sent (notably MSG_DETACH, which clears
** the [attached] mark) by the time we exit. Gives up after one second. */
static void wait_for_hangup(int s)
{
	unsigned char buf[BUFSIZE];
	struct timeval tv;
	fd_set readfds;
	time_t start = time(NULL);

	shutdown(s, SHUT_WR);
	while (time(NULL) - start <= 1) {
		FD_ZERO(&readfds);
		FD_SET(s, &readfds);
		tv.tv_sec = 1;
		tv.tv_usec = 0;
		if (select(s + 1, &readfds, NULL, NULL, &tv) <= 0 ||
		    read(s, buf, sizeof(buf)) <= 0)
			return;
	}
}

/* Read "number:number;number:..." up to the final byte of a key report. */
static int parse_key(const unsigned char *buf, size_t len, int v[3][3],
		     int *fields)
{
	int f = 0, sub = 0;
	size_t i;

	memset(v, 0, 9 * sizeof(int));
	if (len < 4 || buf[0] != '\033' || buf[1] != '[')
		return 0;
	for (i = 2; i < len; i++) {
		if (buf[i] >= '0' && buf[i] <= '9') {
			if (f < 3 && sub < 3 && v[f][sub] < 10000000)
				v[f][sub] = v[f][sub] * 10 + buf[i] - '0';
		} else if (buf[i] == ':') {
			sub++;
		} else if (buf[i] == ';') {
			f++;
			sub = 0;
		} else {
			*fields = f + 1;
			return buf[i];
		}
	}
	return 0;
}

/* Does the input start with this key? Programs can switch the terminal to
** protocols that report Ctrl-\ as ESC [ 92 ; 5 u (kitty) or
** ESC [ 27 ; 5 ; 92 ~ (xterm) instead of as a control character. */
static int is_key(const unsigned char *buf, size_t len, int key)
{
	int v[3][3], fields, final, code, shifted, mods, want;

	if (key < 0)
		return 0;
	if (buf[0] == key)
		return 1;
	if (key > 127)
		return 0;

	final = parse_key(buf, len, v, &fields);
	if (final == 'u') {
		code = v[0][0];
		shifted = v[0][1];
		mods = v[1][0];
		if (v[1][1] == 3)	/* key released */
			return 0;
	} else if (final == '~' && fields == 3 && v[0][0] == 27) {
		code = v[2][0];
		shifted = 0;
		mods = v[1][0];
	} else
		return 0;

	/* 1 + shift 1, alt 2, ctrl 4, ...; ignore caps lock and num lock */
	mods = (mods ? mods - 1 : 0) & ~(64 | 128);
	if (key >= 32)
		return mods == 0 && code == key;
	want = key + 64;
	if (want >= 'A' && want <= 'Z')
		return mods == 4 && (code == want || code == want + 32);
	/* Shift may be needed to type the character at all. */
	return (mods & ~1) == 4 && (code == want || shifted == want);
}

/* Read from the keyboard. Terminals send a key report in one go, but it can
** arrive in pieces; wait a moment for the rest of one. */
static ssize_t read_kbd(unsigned char *buf, size_t size)
{
	ssize_t len = read(0, buf, size), n, i;
	struct timeval tv;
	fd_set readfds;

	while (len >= 2 && len < 32 && buf[0] == '\033' && buf[1] == '[') {
		for (i = 2; i < len; i++)
			if (buf[i] < '0' || buf[i] > ';')
				return len;
		FD_ZERO(&readfds);
		FD_SET(0, &readfds);
		tv.tv_sec = 0;
		tv.tv_usec = 50000;
		if (select(1, &readfds, NULL, NULL, &tv) <= 0)
			break;
		n = read(0, buf + len, size - (size_t)len);
		if (n <= 0)
			break;
		len += n;
	}
	return len;
}

/* Handles input from the keyboard. */
static void process_kbd(int s, const unsigned char *buf, size_t len)
{
	struct packet packet, *pkt = &packet;
	int lines = replay_lines + 1;
	size_t n;

	memset(pkt, 0, sizeof(*pkt));

	/* Suspend? */
	if (!no_suspend && is_key(buf, len, cur_term.c_cc[VSUSP])) {
		/* Tell the master that we are suspending. */
		pkt->type = MSG_DETACH;
		write_packet_or_fail(s, pkt);

		/* And suspend... */
		leave_modes();
		tcsetattr(0, TCSADRAIN, &orig_term);
		printf("%s", clear_csi_data());
		fflush(stdout);
		kill(getpid(), SIGTSTP);
		tcsetattr(0, TCSADRAIN, &cur_term);

		/* Tell the master that we are returning. */
		pkt->type = MSG_ATTACH;
		pkt->len = 0;	/* normal ring replay on resume */
		memcpy(pkt->u.buf, &lines, sizeof(lines));
		write_packet_or_fail(s, pkt);

		/* We would like a redraw, too. */
		pkt->type = MSG_REDRAW;
		pkt->len = redraw_method;
		ioctl(0, TIOCGWINSZ, &pkt->u.ws);
		write_packet_or_fail(s, pkt);
		return;
	}
	/* Detach char? */
	else if (is_key(buf, len, detach_char)) {
		/* First, so that releasing the key is not reported. */
		leave_modes();
		/* Tell the master we are detaching so it clears S_IXUSR on
		 * the socket immediately, before this process exits.
		 * Without this, the master only learns about the detach when
		 * it receives EOF on close(), which can race with a concurrent
		 * `atch list` reading the stale S_IXUSR bit. */
		pkt->type = MSG_DETACH;
		write_packet_or_fail(s, pkt);
		wait_for_hangup(s);
		session_message("detached");
		exit(0);
	}
	/* Just in case something pukes out. */
	else if (buf[0] == '\f')
		win_changed = 1;

	/* Push it out */
	pkt->type = MSG_PUSH;
	for (; len > 0; buf += n, len -= n) {
		n = len < sizeof(pkt->u.buf) ? len : sizeof(pkt->u.buf);
		memset(pkt->u.buf, 0, sizeof(pkt->u.buf));
		memcpy(pkt->u.buf, buf, n);
		pkt->len = n;
		write_packet_or_fail(s, pkt);
	}
}

/* Reset the terminal if asked to with -R. Called before anything is replayed,
** once the attach can no longer be refused. */
static void clear_terminal(void)
{
	static int done;

	if (done || no_ansiterm ||
	    (clear_method != CLEAR_MOVE && clear_method != CLEAR_SCROLLBACK))
		return;
	done = 1;
	write_all(1, "\033c", 2);
	if (clear_method == CLEAR_SCROLLBACK)
		write_all(1, "\033[3J", 4);
}

/* Set to 1 once we have replayed the on-disk log, so attach_main
** knows not to replay it a second time. */
static int log_already_replayed;

/* Replay sockname+".log" to stdout, if it exists.
** saved_errno is from the failed connect: ECONNREFUSED means the session was
** killed/crashed (socket still on disk), ENOENT means clean exit (socket was
** unlinked; end marker is already in the log).
** Pass 0 when replaying for a running session (no end message printed).
** Returns 1 if a log was found and replayed, 0 if no log exists. */
int replay_session_log(int saved_errno)
{
	char log_path[600];
	int logfd;
	const char *name;

	snprintf(log_path, sizeof(log_path), "%s.log", sockname);
	logfd = open(log_path, O_RDONLY);
	if (logfd < 0)
		return 0;

	clear_terminal();
	{
		unsigned char rbuf[BUFSIZE], out[2 * TERM_EXTRA + BUFSIZE];
		struct term_parser past = { 0 };
		off_t start = 0;
		ssize_t n;

		if (replay_lines >= 0) {
			start = find_tail_start(logfd, lseek(logfd, 0, SEEK_END),
						replay_lines);
			term_scan(&past, logfd, start);
			n = pread(logfd, rbuf, sizeof(rbuf), start);
			if (n > 0)
				start += (off_t)term_skip(&past, rbuf, (size_t)n);
			write_all(1, out, term_feed(&term, rbuf,
						    term_restore(&past, rbuf),
						    out));
		}
		lseek(logfd, start, SEEK_SET);
		while ((n = read(logfd, rbuf, sizeof(rbuf))) > 0)
			if (write_all(1, out, term_feed(&term, rbuf, (size_t)n,
							out)) < 0)
				break;
		write_all(1, out, term_flush(&term, out));
		close(logfd);
	}
	/* The program that set these modes is gone. */
	if (saved_errno)
		leave_modes();

	/* Socket still on disk = killed/crashed; clean exit already wrote its
	 * end marker into the log, so no extra message needed. */
	if (saved_errno == ECONNREFUSED) {
		name = session_shortname();
		printf("%s[%s: session '%s' ended unexpectedly]\r\n",
		       clear_csi_data(), progname, name);
	}
	log_already_replayed = 1;
	return 1;
}

/*
** Check whether attaching to 'sockname' would loop back into a session we are
** already running inside (directly, or indirectly as in A -> B -> A).
**
** SESSION_ENVVAR holds the chain of enclosing sessions, innermost last. It can
** leak out of a session (e.g. a terminal emulator launched from inside one),
** so it is only trusted if we really descend from the innermost session's
** shell. Only that link can be checked by PID: a detached session's master is
** reparented to init, which cuts the process tree between nested sessions.
**
** Returns 1 (with errno set to EDEADLK) if the attach must be refused, 0 if it
** may proceed. Called before require_tty() so that the correct diagnostic is
** shown even when there is no terminal available.
*/
int check_attach_ancestry(int noerror)
{
	const char *chain = getenv(SESSION_ENVVAR);
	const char *innermost, *p;
	char current[600], origin[600];
	size_t len;
	int same;

	if (!chain || !*chain)
		return 0;

	innermost = strrchr(chain, ':');
	innermost = innermost ? innermost + 1 : chain;
	resolve_session(innermost, 1, current, sizeof(current));
	if (!session_is_ancestor(current))
		return 0;

	read_session_id(sockname, origin, sizeof(origin));
	len = strlen(origin);
	for (p = chain; p; p = strchr(p, ':') ? strchr(p, ':') + 1 : NULL) {
		if (p == innermost)
			same = strcmp(current, sockname) == 0;
		else
			same = strcspn(p, ":") == len &&
			    strncmp(p, origin, len) == 0;
		if (!same)
			continue;
		if (!noerror)
			printf("%s: cannot attach to session '%s'"
			       " from within itself\n",
			       progname, session_shortname());
		errno = EDEADLK;
		return 1;
	}
	return 0;
}

int attach_main(int noerror)
{
	struct packet pkt;
	unsigned char buf[BUFSIZE];
	fd_set readfds;
	int lines = replay_lines + 1;
	int s;

	/* Refuse to attach to any session in our ancestry chain (catches both
	 * direct self-attach and indirect loops like A -> B -> A).
	 * SESSION_ENVVAR is the colon-separated chain, so scanning it covers
	 * all ancestors.
	 *
	 * The check is performed via check_attach_ancestry(), which is also
	 * called early in the command handlers (before require_tty) so the
	 * correct error is shown even without a terminal. */
	if (check_attach_ancestry(noerror))
		return 1;

	/* Attempt to open the socket. Don't display an error if noerror is
	 ** set. */
	s = connect_socket(sockname);
	if (s < 0) {
		int saved_errno = errno;
		const char *name = session_shortname();

		if (!noerror) {
			/* Strict attach: just print the error, never
			 * replay the log.  Use 'tail' to view logs. */
			if (saved_errno == ENOENT)
				printf
				    ("%s: session '%s' does not exist\n",
				     progname, name);
			else if (saved_errno == ECONNREFUSED)
				printf
				    ("%s: session '%s' is not running\n",
				     progname, name);
			else if (saved_errno == ENOTSOCK)
				printf
				    ("%s: '%s' is not a valid session\n",
				     progname, name);
			else
				printf("%s: %s: %s\n", progname,
				       sockname, strerror(saved_errno));
		}
		return 1;
	}

	clear_terminal();

	{
		char origin[600];

		session_pid = read_session_id(sockname, origin, sizeof(origin));
	}

	/* Replay the on-disk log so the user sees full session history.
	 ** Skip if already replayed by the error path (exited-session case). */
	int skip_ring = 0;
	if (!log_already_replayed && replay_session_log(0))
		skip_ring = 1;

	/* Record session start time from the socket file's ctime. */
	{
		struct stat st;
		session_start =
		    (stat(sockname, &st) == 0) ? st.st_mtime : time(NULL);
	}

	/* The current terminal settings are equal to the original terminal
	 ** settings at this point. */
	cur_term = orig_term;

	/* Set a trap to restore the terminal when we die. */
	atexit(restore_term);

	/* Set some signals using sigaction to avoid SA_RESTART ambiguity. */
	{
		struct sigaction sa_ign, sa_die, sa_winch;

		memset(&sa_ign, 0, sizeof(sa_ign));
		sa_ign.sa_handler = SIG_IGN;
		sigemptyset(&sa_ign.sa_mask);
		sigaction(SIGPIPE, &sa_ign, NULL);
		sigaction(SIGXFSZ, &sa_ign, NULL);

		memset(&sa_die, 0, sizeof(sa_die));
		sa_die.sa_handler = die;
		sigemptyset(&sa_die.sa_mask);
		/* No SA_RESTART: let select() return EINTR so the loop
		 * notices die_signal promptly. */
		sigaction(SIGHUP, &sa_die, NULL);
		sigaction(SIGTERM, &sa_die, NULL);
		sigaction(SIGINT, &sa_die, NULL);
		sigaction(SIGQUIT, &sa_die, NULL);

		memset(&sa_winch, 0, sizeof(sa_winch));
		sa_winch.sa_handler = win_change;
		sigemptyset(&sa_winch.sa_mask);
		sa_winch.sa_flags = SA_RESTART;  /* benign — don't interrupt I/O */
		sigaction(SIGWINCH, &sa_winch, NULL);
	}

	/* Set raw mode. */
	cur_term.c_iflag &=
	    ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL);
	cur_term.c_iflag &= ~(IXON | IXOFF | IMAXBEL);
	cur_term.c_oflag &= ~(OPOST);
	cur_term.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
	cur_term.c_cflag &= ~(CSIZE | PARENB);
	cur_term.c_cflag |= CS8;
	cur_term.c_cc[VLNEXT] = VDISABLE;
	cur_term.c_cc[VMIN] = 1;
	cur_term.c_cc[VTIME] = 0;
	tcsetattr(0, TCSADRAIN, &cur_term);

	/* Separate the session from what is above it, unless the terminal was
	 ** cleared. When log replay was done for a running session
	 ** (skip_ring=1), skip the separator: the log ends at the exact pty
	 ** cursor position, so the prompt is already visible and correctly
	 ** placed. */
	if (!quiet && !skip_ring && (no_ansiterm ||
	    (clear_method != CLEAR_MOVE && clear_method != CLEAR_SCROLLBACK)))
		write_buf_or_fail(1, "\r\n", 2);

	/* Tell the master that we want to attach.
	 ** pkt.len=1 means the client already loaded the log; master skips
	 ** the in-memory ring replay to avoid showing history twice. */
	memset(&pkt, 0, sizeof(struct packet));
	pkt.type = MSG_ATTACH;
	pkt.len = skip_ring;
	memcpy(pkt.u.buf, &lines, sizeof(lines));
	write_packet_or_fail(s, &pkt);

	/* We would like a redraw, too. */
	pkt.type = MSG_REDRAW;
	pkt.len = redraw_method;
	ioctl(0, TIOCGWINSZ, &pkt.u.ws);
	write_packet_or_fail(s, &pkt);

	/* Wait for things to happen */
	while (1) {
		int n;

		exit_for_deferred_signal(1);

		FD_ZERO(&readfds);
		FD_SET(0, &readfds);
		FD_SET(s, &readfds);
		n = select(s + 1, &readfds, NULL, NULL, NULL);

		/* Check for deferred fatal signal. */
		exit_for_deferred_signal(1);

		if (n < 0 && errno != EINTR && errno != EAGAIN) {
			session_message("select failed");
			exit(1);
		}

		/* Pty activity */
		if (n > 0 && FD_ISSET(s, &readfds)) {
			ssize_t len = read(s, buf, sizeof(buf));

			if (len == 0) {
				if (!quiet)
					session_message("exited");
				exit(0);
			} else if (len < 0) {
				if (errno == EINTR)
					continue;
				session_message("read error");
				exit(1);
			}
			/* Send the data to the terminal. */
			term_feed(&term, buf, (size_t)len, NULL);
			write_buf_or_fail(1, buf, len);
			n--;
		}
		/* stdin activity */
		if (n > 0 && FD_ISSET(0, &readfds)) {
			ssize_t len;

			len = read_kbd(buf, sizeof(buf));

			if (len < 0 && errno == EINTR)
				continue;
			if (len <= 0)
				exit(1);

			process_kbd(s, buf, (size_t)len);
			n--;
		}

		/* Window size changed? */
		if (win_changed) {
			win_changed = 0;

			pkt.type = MSG_WINCH;
			ioctl(0, TIOCGWINSZ, &pkt.u.ws);
			write_packet_or_fail(s, &pkt);
		}
	}
	return 0;
}

int push_main()
{
	struct packet pkt;
	int s;

	/* Attempt to open the socket. */
	s = connect_socket(sockname);
	if (s < 0) {
		printf("%s: %s: %s\n", progname, sockname, strerror(errno));
		return 1;
	}

	/* Set some signals. */
	signal(SIGPIPE, SIG_IGN);

	/* Push the contents of standard input to the socket. */
	pkt.type = MSG_PUSH;
	for (;;) {
		ssize_t len;

		memset(pkt.u.buf, 0, sizeof(pkt.u.buf));
		len = read(0, pkt.u.buf, sizeof(pkt.u.buf));

		if (len == 0)
			return 0;
		else if (len < 0) {
			printf("%s: %s: %s\n", progname, sockname,
			       strerror(errno));
			return 1;
		}

		pkt.len = len;
		if (write_all(s, &pkt, sizeof(struct packet)) < 0) {
			printf("%s: %s: %s\n", progname, sockname,
			       strerror(errno));
			return 1;
		}
	}
}

static int send_kill(int sig)
{
	struct packet pkt;
	int s, pgrp = (int)getpgrp();
	ssize_t ret;

	s = connect_socket(sockname);
	if (s < 0)
		return -1;
	memset(&pkt, 0, sizeof(pkt));
	pkt.type = MSG_KILL;
	pkt.len = (unsigned char)sig;
	memcpy(pkt.u.buf, &pgrp, sizeof(pgrp));
	ret = write_all(s, &pkt, sizeof(pkt));
	close(s);
	return ret;
}

static int session_gone(void)
{
	struct stat st;
	return stat(sockname, &st) < 0 && errno == ENOENT;
}

int kill_main(int force)
{
	const char *name = session_shortname();
	int i;

	signal(SIGPIPE, SIG_IGN);
	/* When run from inside the session being killed, the session's SIGTERM
	 ** reaches us too. Survive it so we can still escalate to SIGKILL. */
	signal(SIGTERM, SIG_IGN);
	signal(SIGHUP, SIG_IGN);

	if (force) {
		/* Skip the grace period — send SIGKILL immediately. */
		if (send_kill(SIGKILL) < 0) {
			if (errno == ENOENT)
				printf("%s: session '%s' does not exist\n",
				       progname, name);
			else if (errno == ECONNREFUSED)
				printf("%s: session '%s' is not running\n",
				       progname, name);
			else
				printf("%s: %s: %s\n", progname, sockname,
				       strerror(errno));
			return 1;
		}
		for (i = 0; i < 20; i++) {
			usleep(100000);
			if (session_gone()) {
				if (!quiet)
					printf("%s: session '%s' killed\n",
					       progname, name);
				return 0;
			}
		}
		printf("%s: session '%s' did not stop\n", progname, name);
		return 1;
	}

	if (send_kill(SIGTERM) < 0) {
		if (errno == ENOENT)
			printf("%s: session '%s' does not exist\n",
			       progname, name);
		else if (errno == ECONNREFUSED)
			printf("%s: session '%s' is not running\n",
			       progname, name);
		else
			printf("%s: %s: %s\n", progname, sockname,
			       strerror(errno));
		return 1;
	}

	/* Wait up to 5 seconds for graceful exit. */
	for (i = 0; i < 50; i++) {
		usleep(100000);
		if (session_gone()) {
			if (!quiet)
				printf("%s: session '%s' stopped\n",
				       progname, name);
			return 0;
		}
	}

	/* Still alive — escalate to SIGKILL. */
	send_kill(SIGKILL);

	for (i = 0; i < 20; i++) {
		usleep(100000);
		if (session_gone()) {
			if (!quiet)
				printf("%s: session '%s' killed\n",
				       progname, name);
			return 0;
		}
	}

	printf("%s: session '%s' did not stop\n", progname, name);
	return 1;
}

/* Does a session, running or not, use this path? */
static int session_exists(const char *path)
{
	char log_path[620];
	struct stat st;

	snprintf(log_path, sizeof(log_path), "%s.log", path);
	return lstat(path, &st) == 0 || lstat(log_path, &st) == 0;
}

/* Rename the session 'sockname', in the same directory. */
int rename_main(const char *newname)
{
	const char *name = session_shortname();
	char path[600], from[620], to[620];
	size_t len = strlen(newname), n, i;
	struct packet pkt;
	int s;

	if (!len || len > 200 || strpbrk(newname, "/:\n")) {
		printf("%s: Invalid session name '%s'.\n", progname, newname);
		return 1;
	}
	n = (size_t)(name - sockname);
	if (n + len >= sizeof(path)) {
		printf("%s: %s: %s\n", progname, newname,
		       strerror(ENAMETOOLONG));
		return 1;
	}
	snprintf(path, sizeof(path), "%.*s%s", (int)n, sockname, newname);
	if (!session_exists(sockname)) {
		printf("%s: session '%s' does not exist\n", progname, name);
		return 1;
	}
	if (session_exists(path)) {
		printf("%s: session '%s' already exists\n", progname, newname);
		return 1;
	}

	s = connect_socket(sockname);
	if (s < 0 && errno != ENOENT && errno != ECONNREFUSED) {
		printf("%s: %s: %s\n", progname, sockname, strerror(errno));
		return 1;
	}
	if (s >= 0) {
		/* Running: its master has to do it. */
		signal(SIGPIPE, SIG_IGN);
		for (i = 0;; i += n) {
			n = len - i < sizeof(pkt.u.buf) ? len - i :
			    sizeof(pkt.u.buf);
			memset(&pkt, 0, sizeof(pkt));
			pkt.type = MSG_RENAME;
			pkt.len = (unsigned char)n;
			memcpy(pkt.u.buf, newname + i, n);
			if (write_all(s, &pkt, sizeof(pkt)) < 0 || !n)
				break;
		}
		for (i = 0; i < 200 && access(path, F_OK) != 0; i++)
			usleep(10000);
		close(s);
		if (access(path, F_OK) != 0) {
			printf("%s: session '%s' could not be renamed "
			       "(sessions started before version 0.7 do not "
			       "support it)\n", progname, name);
			return 1;
		}
	} else {
		static const char *suffix[] = { "", ".log", ".ppid" };

		for (i = 0; i < 3; i++) {
			snprintf(from, sizeof(from), "%s%s", sockname, suffix[i]);
			snprintf(to, sizeof(to), "%s%s", path, suffix[i]);
			if (rename(from, to) < 0 && errno != ENOENT) {
				printf("%s: %s: %s\n", progname, from,
				       strerror(errno));
				return 1;
			}
		}
	}
	if (!quiet)
		printf("%s: session '%s' renamed to '%s'\n", progname, name,
		       newname);
	return 0;
}

/* Remove the PID file a crashed master left next to its socket. */
static void unlink_session_ppid(const char *sockpath)
{
	char ppid_path[800];

	snprintf(ppid_path, sizeof(ppid_path), "%s.ppid", sockpath);
	unlink(ppid_path);
}

int rm_main(int all)
{
	char log_path[600];

	if (!all) {
		const char *name = session_shortname();
		int s;

		snprintf(log_path, sizeof(log_path), "%s.log", sockname);

		s = connect_socket(sockname);
		if (s >= 0) {
			close(s);
			printf("%s: session '%s' is running"
			       " (use '%s kill %s' first)\n",
			       progname, name, progname, name);
			return 1;
		}

		if (errno == ECONNREFUSED) {
			unlink(sockname);
			unlink(log_path);
			unlink_session_ppid(sockname);
			if (!quiet)
				printf("%s: session '%s' removed\n",
				       progname, name);
			return 0;
		}

		if (errno == ENOENT) {
			struct stat st;

			if (stat(log_path, &st) == 0) {
				unlink(log_path);
				if (!quiet)
					printf("%s: session '%s' removed\n",
					       progname, name);
				return 0;
			}
			printf("%s: session '%s' does not exist\n",
			       progname, name);
			return 1;
		}

		printf("%s: %s: %s\n", progname, sockname, strerror(errno));
		return 1;
	}

	/* Remove all stale + exited sessions. */
	{
		char dir[512];
		char path[768];
		char log_full[800];
		DIR *d;
		struct dirent *ent;
		int count = 0;

		get_session_dir(dir, sizeof(dir));

		/* Pass 1: stale sockets (ECONNREFUSED). */
		d = opendir(dir);
		if (d) {
			while ((ent = readdir(d)) != NULL) {
				struct stat st;
				int s;

				if (ent->d_name[0] == '.')
					continue;
				snprintf(path, sizeof(path), "%s/%s",
					 dir, ent->d_name);
				if (stat(path, &st) < 0 ||
				    !S_ISSOCK(st.st_mode))
					continue;
				s = connect_socket(path);
				if (s >= 0) {
					close(s);
					continue;
				}
				if (errno != ECONNREFUSED)
					continue;
				snprintf(log_full, sizeof(log_full),
					 "%s/%s.log", dir, ent->d_name);
				unlink(path);
				unlink(log_full);
				unlink_session_ppid(path);
				if (!quiet)
					printf("%s: removed %s\n",
					       progname, ent->d_name);
				count++;
			}
			closedir(d);
		}

		/* Pass 2: exited sessions (log only, no socket). */
		d = opendir(dir);
		if (d) {
			while ((ent = readdir(d)) != NULL) {
				size_t nlen = strlen(ent->d_name);

				if (nlen <= 4 ||
				    strcmp(ent->d_name + nlen - 4,
					   ".log") != 0)
					continue;
				snprintf(path, sizeof(path), "%s/%.*s",
					 dir, (int)(nlen - 4), ent->d_name);
				if (access(path, F_OK) == 0)
					continue;
				snprintf(log_full, sizeof(log_full),
					 "%s/%s", dir, ent->d_name);
				unlink(log_full);
				if (!quiet)
					printf("%s: removed %.*s\n",
					       progname, (int)(nlen - 4),
					       ent->d_name);
				count++;
			}
			closedir(d);
		}

		if (!quiet) {
			if (count == 0)
				printf("%s: nothing to remove\n", progname);
			else
				printf("%s: %d session(s) removed\n",
				       progname, count);
		}
		return 0;
	}
}

int list_main(int show_all)
{
	char dir[512];
	char path[768];		/* sizeof(dir) + '/' + NAME_MAX */
	DIR *d;
	struct dirent *ent;
	time_t now = time(NULL);
	int count = 0;

	get_session_dir(dir, sizeof(dir));

	d = opendir(dir);
	if (!d) {
		if (errno == ENOENT)
			goto empty;
		printf("%s: %s: %s\n", progname, dir, strerror(errno));
		return 1;
	}

	while ((ent = readdir(d)) != NULL) {
		struct stat st;
		char age[32];
		int s;

		if (ent->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "%s/%s", dir, ent->d_name);
		if (stat(path, &st) < 0 || !S_ISSOCK(st.st_mode))
			continue;

		format_age(now > st.st_mtime ? now - st.st_mtime : 0,
			   age, sizeof(age));

		s = connect_socket(path);
		if (s >= 0) {
			int attached = st.st_mode & S_IXUSR;
			close(s);
			if (attached)
				printf("%-24s since %s ago [attached]\n",
				       ent->d_name, age);
			else
				printf("%-24s since %s ago\n",
				       ent->d_name, age);
			count++;
		} else if (errno == ECONNREFUSED) {
			printf("%-24s since %s ago [stale]\n", ent->d_name,
			       age);
			count++;
		}
	}

	closedir(d);

	/* Second pass: show exited sessions (log files without a socket). */
	if (show_all) {
		d = opendir(dir);
		if (d) {
			while ((ent = readdir(d)) != NULL) {
				struct stat lst;
				char age[32];
				size_t nlen = strlen(ent->d_name);

				if (nlen <= 4 ||
				    strcmp(ent->d_name + nlen - 4, ".log") != 0)
					continue;

				/* Build socket path (name without .log). */
				snprintf(path, sizeof(path), "%s/%.*s",
					 dir, (int)(nlen - 4), ent->d_name);

				/* Skip if the socket still exists (already listed). */
				if (access(path, F_OK) == 0)
					continue;

				/* Stat the log file for its mtime. */
				snprintf(path, sizeof(path), "%s/%s",
					 dir, ent->d_name);
				if (stat(path, &lst) < 0)
					continue;

				format_age(now > lst.st_mtime ?
					   now - lst.st_mtime : 0,
					   age, sizeof(age));
				printf("%-24.*s since %s ago [exited]\n",
				       (int)(nlen - 4), ent->d_name, age);
				count++;
			}
			closedir(d);
		}
	}

 empty:
	if (count == 0 && !quiet)
		printf("(no sessions)\n");
	return 0;
}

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

/* Env-var name string, computed from progname at startup. */
const char *session_envvar;

/* Build "NAME_SESSION" from the basename of progname.
** Non-alphanumeric characters are replaced with '_'.
** Uses static storage — called once before any fork. */
static void init_envvar_names(void)
{
	static char envname[128];
	const char *base = strrchr(progname, '/');
	const char *p;
	char *d;
	size_t max;

	base = base ? base + 1 : progname;

	d = envname;
	max = sizeof(envname) - sizeof("_SESSION");
	for (p = base; *p && (size_t)(d - envname) < max; p++)
		*d++ = (*p >= 'a' && *p <= 'z') ? (char)(*p - 'a' + 'A') :
		    ((*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9')) ?
		    *p : '_';
	strcpy(d, "_SESSION");
	session_envvar = envname;
}

/* Returns the basename of the current session socket path. */
const char *session_shortname(void)
{
	const char *p = strrchr(sockname, '/');
	return p ? p + 1 : sockname;
}

/* Returns the directory where session sockets are stored. */
void get_session_dir(char *buf, size_t size)
{
	const char *home = getenv("HOME");
	const char *base = strrchr(progname, '/');
	const char *dir;
	char envname[140];
	struct passwd *pw;
	size_t len;

	/* NAME_SESSION_DIR overrides the default. */
	snprintf(envname, sizeof(envname), "%s_DIR", session_envvar);
	dir = getenv(envname);
	if (dir && *dir) {
		len = strlen(dir);
		while (len > 1 && dir[len - 1] == '/')
			len--;
		/* A colon would not work in the list of enclosing sessions. */
		if (*dir != '/' || len == 1 || len >= size ||
		    strchr(dir, ':')) {
			printf("%s: %s must be an absolute path without "
			       "colons, shorter than %d characters\n",
			       progname, envname, (int)size);
			exit(1);
		}
		memcpy(buf, dir, len);
		buf[len] = '\0';
		return;
	}

	base = base ? base + 1 : progname;

	/* If $HOME is unset or empty, try the passwd database. */
	if (!home || !*home) {
		pw = getpwuid(getuid());
		if (pw && pw->pw_dir && *pw->pw_dir)
			home = pw->pw_dir;
	}

	/* Use $HOME only if it is set and not the root directory. */
	if (home && *home && strcmp(home, "/") != 0)
		snprintf(buf, size, "%s/.cache/%s", home, base);
	else
		snprintf(buf, size, "/tmp/.%s-%d", base, (int)getuid());
}

/*
** Long-path helper for Unix socket operations: saves cwd, chdirs into the
** directory part of path, calls fn(basename), then restores cwd.
** Used by connect_socket and create_socket to handle paths > sun_path limit.
*/
int socket_with_chdir(char *path, int (*fn)(char *))
{
	char *slash = strrchr(path, '/');
	int dirfd, s;

	if (!slash) {
		errno = ENAMETOOLONG;
		return -1;
	}
	dirfd = open(".", O_RDONLY);
	if (dirfd < 0)
		return -1;
	*slash = '\0';
	s = chdir(path) >= 0 ? fn(slash + 1) : -1;
	*slash = '/';
	/* Always restore cwd, regardless of socket operation result */
	{
		int saved_errno = errno;
		if (fchdir(dirfd) < 0) {
			if (s >= 0) close(s);
			close(dirfd);
			return -1;
		}
		close(dirfd);
		errno = saved_errno;
	}
	return s;
}

/* argv[0] from the program */
char *progname;
/* The name of the passed in socket. */
char *sockname;
/* The character used for detaching. Defaults to '^\' */
int detach_char = '\\' - 64;
/* 1 if we should not interpret the suspend character. */
int no_suspend;
/* The default redraw method. REDRAW_UNSPEC = auto: winch if tty, none otherwise. */
int redraw_method = REDRAW_UNSPEC;
/* Clear method. CLEAR_UNSPEC = auto: move if tty, none otherwise. */
int clear_method = CLEAR_UNSPEC;
int quiet = 0;
/* 1 if we should not send ansi sequences to the terminal */
int no_ansiterm = 0;

/*
** The original terminal settings. Shared between the master and attach
** processes. The master uses it to initialize the pty, and the attacher uses
** it to restore the original settings.
*/
struct termios orig_term;
int dont_have_tty;

/* Parse a size string: bare number, or number with k/K (×1024) or m/M (×1048576).
** Writes result to *out. Returns 0 on success, 1 on error. */
static int parse_size(const char *s, size_t *out)
{
	char *end;
	unsigned long v, unit = 1;

	if (!s || *s < '0' || *s > '9')
		return 1;
	errno = 0;
	v = strtoul(s, &end, 10);
	if (*end == 'k' || *end == 'K') {
		unit = 1024;
		end++;
	} else if (*end == 'm' || *end == 'M') {
		unit = 1024 * 1024;
		end++;
	}
	if (*end != '\0' || errno || v > LONG_MAX / unit)
		return 1;
	*out = (size_t)(v * unit);
	return 0;
}

/* Parse a number of lines. Returns 0 on success, 1 on error (message already
** printed). */
static int parse_lines(const char *s, int *out)
{
	char *end;
	long v;

	errno = 0;
	v = s ? strtol(s, &end, 10) : -1;
	if (!s) {
		printf("%s: -n requires an argument\n", progname);
	} else if (*s < '0' || *s > '9' || *end || errno || v >= INT_MAX) {
		printf("%s: Invalid number of lines '%s'.\n", progname, s);
	} else {
		*out = (int)v;
		return 0;
	}
	printf("Try '%s --help' for more information.\n", progname);
	return 1;
}

int replay_lines = -1;
/* Whether -n is an option of the current command. */
static int allow_lines;

/*
** Parse option flags from argv/argc. Stops at '--' or a non-option argument.
** Returns 0 on success, 1 on error (message already printed).
*/
static int parse_options(int *argc, char ***argv)
{
	while (*argc >= 1 && ***argv == '-') {
		char *p;

		if (strcmp((*argv)[0], "--") == 0) {
			++(*argv);
			--(*argc);
			break;
		}

		for (p = (*argv)[0] + 1; *p; ++p) {
			if (*p == 'E')
				detach_char = -1;
			else if (*p == 'z')
				no_suspend = 1;
			else if (*p == 'q')
				quiet = 1;
			else if (*p == 't')
				no_ansiterm = 1;
			else if (*p == 'e') {
				++(*argv);
				--(*argc);
				if (*argc < 1) {
					printf("%s: No escape character "
					       "specified.\n", progname);
					printf("Try '%s --help' for more "
					       "information.\n", progname);
					return 1;
				}
				if ((*argv)[0][0] == '^' && (*argv)[0][1]) {
					if ((*argv)[0][1] == '?')
						detach_char = '\177';
					else
						detach_char =
						    (*argv)[0][1] & 037;
				} else
					detach_char =
					    (unsigned char)(*argv)[0][0];
				break;
			} else if (*p == 'r') {
				++(*argv);
				--(*argc);
				if (*argc < 1) {
					printf("%s: No redraw method "
					       "specified.\n", progname);
					printf("Try '%s --help' for more "
					       "information.\n", progname);
					return 1;
				}
				if (strcmp((*argv)[0], "none") == 0)
					redraw_method = REDRAW_NONE;
				else if (strcmp((*argv)[0], "ctrl_l") == 0)
					redraw_method = REDRAW_CTRL_L;
				else if (strcmp((*argv)[0], "winch") == 0)
					redraw_method = REDRAW_WINCH;
				else {
					printf("%s: Invalid redraw method "
					       "specified.\n", progname);
					printf("Try '%s --help' for more "
					       "information.\n", progname);
					return 1;
				}
				break;
			} else if (*p == 'R') {
				++(*argv);
				--(*argc);
				if (*argc < 1) {
					printf("%s: No clear method "
					       "specified.\n", progname);
					printf("Try '%s --help' for more "
					       "information.\n", progname);
					return 1;
				}
				if (strcmp((*argv)[0], "none") == 0)
					clear_method = CLEAR_NONE;
				else if (strcmp((*argv)[0], "move") == 0)
					clear_method = CLEAR_MOVE;
				else if (strcmp((*argv)[0], "scrollback") == 0)
					clear_method = CLEAR_SCROLLBACK;
				else {
					printf("%s: Invalid clear method "
					       "specified.\n", progname);
					printf("Try '%s --help' for more "
					       "information.\n", progname);
					return 1;
				}
				break;
			} else if (*p == 'C') {
				++(*argv);
				--(*argc);
				if (*argc < 1) {
					printf("%s: No log size "
					       "specified.\n", progname);
					printf("Try '%s --help' for more "
					       "information.\n", progname);
					return 1;
				}
				if (parse_size((*argv)[0], &log_max_size)) {
					printf("%s: Invalid log size "
					       "'%s'.\n", progname, (*argv)[0]);
					printf("Try '%s --help' for more "
					       "information.\n", progname);
					return 1;
				}
				break;
			} else if (*p == 'n' && allow_lines) {
				if (!p[1]) {
					++(*argv);
					--(*argc);
				}
				if (parse_lines(p[1] ? p + 1 : *argc < 1 ? NULL :
						(*argv)[0], &replay_lines))
					return 1;
				break;
			} else {
				printf("%s: Invalid option '-%c'\n",
				       progname, *p);
				printf("Try '%s --help' for more "
				       "information.\n", progname);
				return 1;
			}
		}
		++(*argv);
		--(*argc);
	}
	return 0;
}

/* lstat the socket path and unlink only if it really is a unix socket owned
** by the current user. Without this check, a race between connect() failing
** with ECONNREFUSED and the unlink lets an attacker who controls the session
** directory swap in a symlink and have us delete an arbitrary file. */
static void safe_unlink_socket(const char *path)
{
	struct stat st;

	if (lstat(path, &st) < 0)
		return;
	if (!S_ISSOCK(st.st_mode))
		return;
	if (st.st_uid != getuid())
		return;
	unlink(path);
}

/* Verify dir is a real directory owned by us with mode 0700. Refuse if not:
** an attacker who pre-creates /tmp/.atch-<uid>/ (or any session dir) with
** weaker modes or as a symlink could trick us into writing sockets and logs
** under their control. lstat ensures we don't follow a symlink. */
static int ensure_safe_dir(const char *path)
{
	struct stat st;

	if (lstat(path, &st) < 0) {
		printf("%s: %s: %s\n", progname, path, strerror(errno));
		return 1;
	}
	if (!S_ISDIR(st.st_mode)) {
		printf("%s: %s: not a directory\n", progname, path);
		return 1;
	}
	if (st.st_uid != getuid()) {
		printf("%s: %s: refusing to use directory not owned by uid %d\n",
		       progname, path, (int)getuid());
		return 1;
	}
	if ((st.st_mode & 077) != 0) {
		printf("%s: %s: refusing to use directory with mode %04o "
		       "(must be 0700)\n",
		       progname, path, (unsigned)(st.st_mode & 07777));
		return 1;
	}
	return 0;
}

/* Expand a bare session name to its full socket path in-place. */
static void expand_sockname(void)
{
	char dir[512];
	size_t fulllen;
	char *full;
	char *slash;

	if (strchr(sockname, '/') != NULL)
		return;

	get_session_dir(dir, sizeof(dir));
	for (slash = strchr(dir + 1, '/'); slash; slash = strchr(slash + 1, '/')) {
		*slash = '\0';
		mkdir(dir, 0700);
		*slash = '/';
	}
	mkdir(dir, 0700);
	if (ensure_safe_dir(dir))
		exit(1);
	fulllen = strlen(dir) + 1 + strlen(sockname);
	full = malloc(fulllen + 1);
	if (!full) {
		printf("%s: out of memory\n", progname);
		exit(1);
	}
	snprintf(full, fulllen + 1, "%s/%s", dir, sockname);
	sockname = full;
}

/* Return argv unchanged if argc > 0; otherwise return a {shell, NULL} argv. */
static char **use_shell_if_no_cmd(int argc, char **argv)
{
	static char *shell_argv[2];
	const char *shell;
	struct passwd *pw;

	if (argc > 0)
		return argv;
	shell = getenv("SHELL");
	if (!shell || !*shell) {
		pw = getpwuid(getuid());
		if (pw && pw->pw_shell && *pw->pw_shell)
			shell = pw->pw_shell;
	}
	if (!shell || !*shell)
		shell = "/bin/sh";
	shell_argv[0] = (char *)shell;
	shell_argv[1] = NULL;
	return shell_argv;
}

/* Snapshot terminal settings; sets dont_have_tty if not a tty. */
static void save_term(void)
{
	if (tcgetattr(0, &orig_term) < 0) {
		memset(&orig_term, 0, sizeof(struct termios));
		dont_have_tty = 1;
	}
}

/* Print error and return 1 if no tty is available. */
static int require_tty(void)
{
	if (dont_have_tty) {
		printf("%s: attaching to a session requires a terminal.\n",
		       progname);
		return 1;
	}
	return 0;
}

/* Consume first arg as session name, expand it, advance argc/argv. */
static int consume_session(int *argc, char ***argv)
{
	if (*argc < 1) {
		printf("%s: No session was specified.\n", progname);
		printf("Try '%s --help' for more information.\n", progname);
		return 1;
	}
	sockname = **argv;
	++(*argv);
	--(*argc);
	expand_sockname();
	return 0;
}

/* True if arg matches any of the given names (NULL slots are ignored). */
static int is_cmd(const char *arg, const char *a, const char *b, const char *c)
{
	return strcmp(arg, a) == 0 ||
	    (b && strcmp(arg, b) == 0) || (c && strcmp(arg, c) == 0);
}

/* atch list [-a] */
static int cmd_list(int argc, char **argv)
{
	int show_all = 0;

	while (argc >= 1 && strcmp(argv[0], "-a") == 0) {
		show_all = 1;
		argc--;
		argv++;
	}
	return list_main(show_all);
}

/* atch current
** SESSION_ENVVAR holds the colon-separated ancestry chain, outermost first.
** A single (non-nested) session has no colon. */
static int cmd_current(void)
{
	const char *chain = getenv(SESSION_ENVVAR);
	char *copy, *seg, *colon;
	char path[600];
	const char *name;
	int first;

	if (!chain || !*chain)
		return 1;

	copy = strdup(chain);
	if (!copy)
		return 1;

	first = 1;
	seg = copy;
	for (;;) {
		colon = strchr(seg, ':');
		if (colon)
			*colon = '\0';
		/* It may have been renamed. */
		resolve_session(seg, !colon, path, sizeof(path));
		name = strrchr(path, '/');
		if (!first)
			printf(" > ");
		printf("%s", name ? name + 1 : path);
		first = 0;
		if (!colon)
			break;
		seg = colon + 1;
	}
	printf("\n");
	free(copy);
	return 0;
}

/* atch attach <session> — strict attach, fail if missing */
static int cmd_attach(int argc, char **argv)
{
	allow_lines = 1;
	if (parse_options(&argc, &argv))
		return 1;
	if (consume_session(&argc, &argv))
		return 1;
	if (parse_options(&argc, &argv))
		return 1;
	if (argc > 0) {
		printf("%s: Invalid number of arguments.\n", progname);
		printf("Try '%s --help' for more information.\n", progname);
		return 1;
	}
	/* Check ancestry before TTY so the correct error is shown first. */
	if (check_attach_ancestry(0))
		return 1;
	save_term();
	if (require_tty())
		return 1;
	return attach_main(0);
}

/* atch new <session> [cmd...] — create session and attach */
static int cmd_new(int argc, char **argv)
{
	allow_lines = 1;
	if (parse_options(&argc, &argv))
		return 1;
	if (consume_session(&argc, &argv))
		return 1;
	if (parse_options(&argc, &argv))
		return 1;
	argv = use_shell_if_no_cmd(argc, argv);
	save_term();
	if (require_tty())
		return 1;
	if (master_main(argv, 1, 0) != 0)
		return 1;
	if (!quiet)
		printf("%s: session '%s' created\n", progname,
		       session_shortname());
	return attach_main(0);
}

/* atch start <session> [cmd...] — create detached */
static int cmd_start(int argc, char **argv)
{
	if (parse_options(&argc, &argv))
		return 1;
	if (consume_session(&argc, &argv))
		return 1;
	if (parse_options(&argc, &argv))
		return 1;
	argv = use_shell_if_no_cmd(argc, argv);
	save_term();
	if (master_main(argv, 0, 0) != 0)
		return 1;
	if (!quiet)
		printf("%s: session '%s' started\n", progname,
		       session_shortname());
	return 0;
}

/* atch run <session> [cmd...] — create, master stays in foreground */
static int cmd_run(int argc, char **argv)
{
	if (parse_options(&argc, &argv))
		return 1;
	if (consume_session(&argc, &argv))
		return 1;
	if (parse_options(&argc, &argv))
		return 1;
	argv = use_shell_if_no_cmd(argc, argv);
	save_term();
	return master_main(argv, 0, 1);
}

/* atch push <session> — pipe stdin into session */
static int cmd_push(int argc, char **argv)
{
	if (consume_session(&argc, &argv))
		return 1;
	if (argc > 0) {
		printf("%s: Invalid number of arguments.\n", progname);
		printf("Try '%s --help' for more information.\n", progname);
		return 1;
	}
	return push_main();
}

/* atch kill <session> — stop session */
static int cmd_kill(int argc, char **argv)
{
	int force = 0;

	/* Accept -f / --force before or after the session name. */
	while (argc >= 1 && (strcmp(argv[0], "-f") == 0 ||
			     strcmp(argv[0], "--force") == 0)) {
		force = 1;
		argc--;
		argv++;
	}
	if (consume_session(&argc, &argv))
		return 1;
	while (argc >= 1 && (strcmp(argv[0], "-f") == 0 ||
			     strcmp(argv[0], "--force") == 0)) {
		force = 1;
		argc--;
		argv++;
	}
	if (argc > 0) {
		printf("%s: Invalid number of arguments.\n", progname);
		printf("Try '%s --help' for more information.\n", progname);
		return 1;
	}
	return kill_main(force);
}

/* Use the session we are running in. */
static int current_session(void)
{
	const char *chain = getenv(SESSION_ENVVAR);
	const char *last;
	char path[600];

	if (!chain || !*chain) {
		printf("%s: No session was specified.\n", progname);
		printf("Try '%s --help' for more information.\n", progname);
		return 1;
	}
	last = strrchr(chain, ':');
	resolve_session(last ? last + 1 : chain, 1, path, sizeof(path));
	sockname = strdup(path);
	return !sockname;
}

/* atch rename [<session>] <new name> */
static int cmd_rename(int argc, char **argv)
{
	if (argc == 2) {
		if (consume_session(&argc, &argv))
			return 1;
	} else if (argc == 1) {
		if (current_session())
			return 1;
	} else {
		printf("%s: Invalid number of arguments.\n", progname);
		printf("Try '%s --help' for more information.\n", progname);
		return 1;
	}
	return rename_main(argv[0]);
}

/* atch clear <session> — truncate the on-disk session log */
static int cmd_clear(int argc, char **argv)
{
	struct term_parser past = { 0 };
	unsigned char modes[TERM_EXTRA];
	char log_path[600];
	struct stat st;
	size_t n;
	int fd;

	if (argc > 0) {
		if (consume_session(&argc, &argv))
			return 1;
	} else if (current_session())
		return 1;
	if (argc > 0) {
		printf("%s: Invalid number of arguments.\n", progname);
		printf("Try '%s --help' for more information.\n", progname);
		return 1;
	}
	snprintf(log_path, sizeof(log_path), "%s.log", sockname);
	/* O_NOFOLLOW: refuse to truncate via a symlink. Without it, anyone
	** who can plant a symlink at <sockname>.log can redirect this truncate
	** onto an arbitrary user-writable file. */
	fd = open(log_path, O_RDWR | O_APPEND | O_NOFOLLOW);
	if (fd >= 0) {
		/* A running program will not set its terminal modes again, so
		 ** the log has to keep those. */
		if (stat(sockname, &st) == 0)
			term_scan(&past, fd, lseek(fd, 0, SEEK_END));
		n = term_restore(&past, modes);
		if (ftruncate(fd, 0) < 0 ||
		    (n && write(fd, modes, n) != (ssize_t)n)) {
			printf("%s: %s: %s\n", progname, log_path,
			       strerror(errno));
			close(fd);
			return 1;
		}
		close(fd);
		if (!quiet)
			printf("%s: session '%s' log cleared\n",
			       progname, session_shortname());
	} else if (errno != ENOENT) {
		printf("%s: %s: %s\n", progname, log_path, strerror(errno));
		return 1;
	}
	return 0;
}

/* Scan log fd backward and return the byte offset to seek to before
** printing the last nlines lines of output. */
off_t find_tail_start(int fd, off_t size, int nlines)
{
	char buf[BUFSIZE];
	int count = 0;
	off_t pos = size;

	while (pos > 0 && count <= nlines) {
		off_t chunk = pos > (off_t)sizeof(buf) ? (off_t)sizeof(buf) : pos;
		ssize_t n;
		ssize_t i;

		pos -= chunk;
		lseek(fd, pos, SEEK_SET);
		n = read(fd, buf, (size_t)chunk);
		if (n <= 0)
			break;
		for (i = n - 1; i >= 0; i--) {
			if (buf[i] == '\n') {
				if (++count > nlines)
					return pos + i + 1;
			}
		}
	}
	return 0;
}

/* Print log contents, without queries if a terminal would answer them.
** Returns -1 if stdout can no longer be written. */
static int print_log(struct term_parser *term, const unsigned char *buf,
		     size_t n)
{
	unsigned char out[BUFSIZE + TERM_EXTRA];

	if (term) {
		n = term_feed(term, buf, n, out);
		buf = out;
	}
	return n && write(1, buf, n) < 0 ? -1 : 0;
}

/* The last bytes follow_log printed, used to find our place in the log. */
struct log_mark {
	unsigned char buf[512];
	size_t len;
};

static void mark_append(struct log_mark *m, const unsigned char *data, size_t n)
{
	size_t keep;

	if (n > sizeof(m->buf)) {
		data += n - sizeof(m->buf);
		n = sizeof(m->buf);
	}
	keep = sizeof(m->buf) - n;
	if (keep > m->len)
		keep = m->len;
	memmove(m->buf, m->buf + m->len - keep, keep);
	memcpy(m->buf + keep, data, n);
	m->len = keep + n;
}

/* Return the offset just past the last occurrence of m in the log, or -1. */
static off_t mark_find(int fd, const struct log_mark *m)
{
	off_t size = lseek(fd, 0, SEEK_END), found = -1;
	unsigned char *data;
	ssize_t n;

	if (size <= 0 || !(data = malloc((size_t)size)))
		return -1;
	n = pread(fd, data, (size_t)size, 0);
	for (n -= (ssize_t)m->len; n >= 0 && found < 0; n--)
		if (memcmp(data + n, m->buf, m->len) == 0)
			found = (off_t)n + (off_t)m->len;
	free(data);
	return found;
}

/* Print log output as it arrives, starting at fd's current offset.
** Rotation and 'atch clear' rewrite the file in place, so before each read
** check that the bytes we last printed are still where we left them, and find
** them again if not. Returns when stdout can no longer be written. */
static void follow_log(int fd, struct term_parser *term)
{
	struct log_mark mark = { .len = 0 };
	unsigned char buf[BUFSIZE];
	off_t pos = lseek(fd, 0, SEEK_CUR);
	int misses = 0;
	ssize_t n;

	n = pos < (off_t)sizeof(mark.buf) ? pos : (off_t)sizeof(mark.buf);
	n = pread(fd, mark.buf, (size_t)n, pos - n);
	mark.len = n > 0 ? (size_t)n : 0;

	for (;;) {
		usleep(250000);
		n = pread(fd, buf, mark.len, pos - (off_t)mark.len);
		if (n != (ssize_t)mark.len || memcmp(buf, mark.buf, mark.len)) {
			off_t found = mark_find(fd, &mark);

			/* We may have caught a rotation half done: look twice
			 ** before deciding our place in the log is gone. */
			if (found < 0 && ++misses < 2)
				continue;
			if (found < 0)
				mark.len = 0;
			pos = found < 0 ? 0 : found;
		}
		misses = 0;
		while ((n = pread(fd, buf, sizeof(buf), pos)) > 0) {
			if (print_log(term, buf, (size_t)n) < 0)
				return;
			mark_append(&mark, buf, (size_t)n);
			pos += n;
		}
	}
}

/* Parse the options of log and tail. */
static int log_options(int *argc, char ***argv, int *follow, int *nlines)
{
	while (*argc >= 1 && (*argv)[0][0] == '-' && (*argv)[0][1]) {
		const char *arg = (*argv)[0];

		++(*argv);
		--(*argc);
		if (strcmp(arg, "-f") == 0) {
			*follow = 1;
		} else if (strcmp(arg, "-n") == 0) {
			if (parse_lines(*argc < 1 ? NULL : (*argv)[0], nlines))
				return 1;
			++(*argv);
			--(*argc);
		} else if (strncmp(arg, "-n", 2) == 0) {
			if (parse_lines(arg + 2, nlines))
				return 1;
		} else {
			printf("%s: Invalid option '%s'\n", progname, arg);
			printf("Try '%s --help' for more information.\n",
			       progname);
			return 1;
		}
	}
	return 0;
}

/* atch log [-f] [-n N] <session> — print the session log
** atch tail [-f] [-n N] <session> — print its last N lines (default 10)
** nlines is -1 for the whole log. */
static int cmd_log(int argc, char **argv, int nlines)
{
	struct term_parser parser = { 0 }, *term = isatty(1) ? &parser : NULL;
	int follow = 0;
	char log_path[600];
	unsigned char rbuf[BUFSIZE];
	off_t size, start;
	ssize_t n;
	int fd;

	if (log_options(&argc, &argv, &follow, &nlines))
		return 1;
	if (consume_session(&argc, &argv))
		return 1;
	if (log_options(&argc, &argv, &follow, &nlines))
		return 1;
	if (argc > 0) {
		printf("%s: Invalid number of arguments.\n", progname);
		printf("Try '%s --help' for more information.\n", progname);
		return 1;
	}

	snprintf(log_path, sizeof(log_path), "%s.log", sockname);
	fd = open(log_path, O_RDONLY);
	if (fd < 0) {
		if (errno == ENOENT)
			printf("%s: no log for session '%s'\n", progname,
			       session_shortname());
		else
			printf("%s: %s: %s\n", progname, log_path,
			       strerror(errno));
		return 1;
	}

	size = lseek(fd, 0, SEEK_END);
	if (size > 0) {
		start = nlines < 0 ? 0 : find_tail_start(fd, size, nlines);
		lseek(fd, start, SEEK_SET);
		while ((n = read(fd, rbuf, sizeof(rbuf))) > 0)
			if (print_log(term, rbuf, (size_t)n) < 0)
				break;
	}

	if (follow)
		follow_log(fd, term);
	else if (term) {
		n = (ssize_t)term_reset(term, rbuf);
		write(1, rbuf, (size_t)n);
	}

	close(fd);
	return 0;
}

static int cmd_rm(int argc, char **argv)
{
	int all = 0;

	if (argc >= 1 && strcmp(argv[0], "-a") == 0) {
		all = 1;
		argc--;
		argv++;
	}

	if (all) {
		if (argc > 0) {
			printf("%s: Invalid number of arguments.\n", progname);
			printf("Try '%s --help' for more information.\n",
			       progname);
			return 1;
		}
		return rm_main(1);
	}

	if (consume_session(&argc, &argv))
		return 1;
	if (argc > 0) {
		printf("%s: Invalid number of arguments.\n", progname);
		printf("Try '%s --help' for more information.\n", progname);
		return 1;
	}
	return rm_main(0);
}

/* Default: atch <session> [cmd...] — attach-or-create */
static int cmd_open(char *session, int argc, char **argv)
{
	sockname = session;
	expand_sockname();
	allow_lines = 1;
	if (parse_options(&argc, &argv))
		return 1;
	argv = use_shell_if_no_cmd(argc, argv);
	save_term();
	if (require_tty())
		return 1;
	if (attach_main(1) != 0) {
		if (errno == ECONNREFUSED || errno == ENOENT) {
			int saved_errno = errno;

			replay_session_log(saved_errno);
			if (saved_errno == ECONNREFUSED)
				safe_unlink_socket(sockname);
			if (master_main(argv, 1, 0) != 0)
				return 1;
			if (!quiet)
				printf("%s: session '%s' created\n", progname,
				       session_shortname());
		}
		return attach_main(0);
	}
	return 0;
}

static void usage(void)
{
	printf(PACKAGE_NAME " - version %s, compiled on %s at %s.\n"
	       "Usage:\n"
	       "  " PACKAGE_NAME " [<session> [command...]]"
	       "\t\tAttach to session or create it\n"
	       "  " PACKAGE_NAME " <command> [options] ...\n"
	       "\n"
	       "Commands:\n"
	       "  attach  <session>"
	       "\t\t\tStrict attach (fail if session missing)\n"
	       "  new     <session> [command...]"
	       "\tCreate session and attach\n"
	       "  start   <session> [command...]"
	       "\tCreate session, detached\n"
	       "  run     <session> [command...]"
	       "\tCreate session, master in foreground\n"
	       "  push    <session>"
	       "\t\t\tPipe stdin into session\n"
	       "  kill    [-f] <session>"
	       "\t\tStop session (SIGTERM then SIGKILL)\n"
	       "    -f, --force\t\t\tSkip grace period, send SIGKILL immediately\n"
	       "  clear   [<session>]"
	       "\t\t\tTruncate the session log\n"
	       "  log     [-f] [-n N] <session>"
	       "\tPrint the session log\n"
	       "  tail    [-f] [-n N] <session>"
	       "\tPrint last N lines of session log\n"
	       "    -f\t\t\t\tFollow log output\n"
	       "    -n <lines>\t\t\tLast lines only (default for tail: 10)\n"
	       "  list    [-a]\t\t\t\tList sessions (-a includes exited)\n"
	       "  rm      [-a] [<session>]"
	       "\t\tRemove stale/exited session(s)\n"
	       "    -a\t\t\t\tRemove all stale and exited sessions\n"
	       "  rename  [<session>] <name>"
	       "\t\tRename a session (default: the current one)\n"
	       "  current\t\t\t\tPrint current session name\n"
	       "\n"
	       "Options:\n"
	       "  -e <char>\tSet detach character (default: ^\\)\n"
	       "  -E\t\tDisable detach character\n"
	       "  -r <method>\tRedraw method: none | ctrl_l | winch\n"
	       "  -R <method>\tClear method:  none | move | scrollback\n"
	       "  -z\t\tDisable suspend key\n"
	       "  -q\t\tSuppress messages\n"
	       "  -t\t\tDisable VT100 assumptions\n"
	       "  -C <size>\tLog cap: 0=disable, e.g. 128k, 4m (default 1m)\n"
	       "  -n <lines>\tWhen attaching, after the command or session name:\n"
	       "\t\treplay only the last lines of the history\n"
	       "\nURL: " PACKAGE_URL "\n\n",
	       PACKAGE_VERSION, __DATE__, __TIME__);
	exit(0);
}

int main(int argc, char **argv)
{
	const char *cmd;

	progname = argv[0];
	init_envvar_names();
	++argv;
	--argc;

	if (argc < 1)
		usage();

	/* --help / --version / -h */
	if (strcmp(*argv, "--help") == 0 || strcmp(*argv, "-h") == 0 ||
	    strcmp(*argv, "?") == 0)
		usage();
	if (strcmp(*argv, "--version") == 0) {
		printf(PACKAGE_NAME " - version %s, compiled on %s at %s.\n",
		       PACKAGE_VERSION, __DATE__, __TIME__);
		return 0;
	}

	/*
	 ** Pre-pass: consume any global options (-q, -e, -E, -r, -R, -z, -t)
	 ** that appear before the subcommand or legacy mode letter.  We stop
	 ** (without error) as soon as we see a flag that is not a known global
	 ** option, so legacy mode letters like -a/-n still reach the dispatcher
	 ** below unchanged.
	 */
	while (argc >= 1 && argv[0][0] == '-' && argv[0][1] != '\0' &&
	       argv[0][1] != '-') {
		char c = argv[0][1];

		if (c != 'e' && c != 'E' && c != 'r' && c != 'R' &&
		    c != 'z' && c != 'q' && c != 't' && c != 'C')
			break;
		if (parse_options(&argc, &argv))
			return 1;
	}
	if (argc < 1)
		usage();

	/*
	 ** Legacy backward-compat: flag-based syntax (-a, -c, -n, -N, etc.).
	 ** Detected when the first argument is a single-dash flag.
	 */
	if (argc >= 1 && argv[0][0] == '-' && argv[0][1] != '\0' &&
	    argv[0][1] != '-') {
		int mode = (*argv)[1];

		if (mode == '?' || mode == 'h')
			usage();
		if ((*argv)[2] && strchr("aAcnNpkli", mode)) {
			/* More options follow, as in "-nq". */
			++*argv;
			**argv = '-';
			if (parse_options(&argc, &argv))
				return 1;
		} else {
			++argv;
			--argc;
		}
		if (mode == 'l')
			return cmd_list(argc, argv);
		if (mode == 'i')
			return cmd_current();
		if (mode != 'a' && mode != 'A' && mode != 'c' &&
		    mode != 'n' && mode != 'N' && mode != 'p' && mode != 'k') {
			printf("%s: Invalid mode '-%c'\n", progname, mode);
			printf("Try '%s --help' for more information.\n",
			       progname);
			return 1;
		}

		if (argc < 1) {
			printf("%s: No session was specified.\n", progname);
			printf("Try '%s --help' for more information.\n",
			       progname);
			return 1;
		}
		sockname = *argv;
		++argv;
		--argc;
		expand_sockname();

		if (mode == 'p') {
			if (argc > 0) {
				printf("%s: Invalid number of arguments.\n",
				       progname);
				printf("Try '%s --help' for more "
				       "information.\n", progname);
				return 1;
			}
			return push_main();
		}
		if (mode == 'k') {
			if (argc > 0) {
				printf("%s: Invalid number of arguments.\n",
				       progname);
				printf("Try '%s --help' for more "
				       "information.\n", progname);
				return 1;
			}
			return kill_main(0);
		}

		allow_lines = mode == 'a' || mode == 'A' || mode == 'c';
		if (parse_options(&argc, &argv))
			return 1;
		if (mode != 'a')
			argv = use_shell_if_no_cmd(argc, argv);
		/* Check ancestry before TTY so the correct error fires first. */
		if (mode == 'a' || mode == 'A' || mode == 'c') {
			if (check_attach_ancestry(0))
				return 1;
		}
		save_term();
		if (dont_have_tty && mode != 'n' && mode != 'N') {
			printf("%s: attaching to a session requires a "
			       "terminal.\n", progname);
			return 1;
		}

		if (mode == 'a') {
			if (argc > 0) {
				printf("%s: Invalid number of arguments.\n",
				       progname);
				printf("Try '%s --help' for more "
				       "information.\n", progname);
				return 1;
			}
			return attach_main(0);
		}
		if (mode == 'n')
			return master_main(argv, 0, 0);
		if (mode == 'N')
			return master_main(argv, 0, 1);
		if (mode == 'c') {
			if (master_main(argv, 1, 0) != 0)
				return 1;
			return attach_main(0);
		}
		/* mode == 'A' */
		if (attach_main(1) != 0) {
			if (errno == ECONNREFUSED || errno == ENOENT) {
				int saved_errno = errno;

				replay_session_log(saved_errno);
				if (saved_errno == ECONNREFUSED)
					safe_unlink_socket(sockname);
				if (master_main(argv, 1, 0) != 0)
					return 1;
			}
			return attach_main(0);
		}
		return 0;
	}

	/* New command-based dispatch */
	cmd = *argv;
	++argv;
	--argc;

	if (is_cmd(cmd, "list", "l", "ls"))
		return cmd_list(argc, argv);
	if (is_cmd(cmd, "current", NULL, NULL))
		return cmd_current();
	if (is_cmd(cmd, "attach", "a", NULL))
		return cmd_attach(argc, argv);
	if (is_cmd(cmd, "new", "n", NULL))
		return cmd_new(argc, argv);
	if (is_cmd(cmd, "start", "s", NULL))
		return cmd_start(argc, argv);
	if (is_cmd(cmd, "run", NULL, NULL))
		return cmd_run(argc, argv);
	if (is_cmd(cmd, "push", "p", NULL))
		return cmd_push(argc, argv);
	if (is_cmd(cmd, "kill", "k", NULL))
		return cmd_kill(argc, argv);
	if (is_cmd(cmd, "clear", NULL, NULL))
		return cmd_clear(argc, argv);
	if (is_cmd(cmd, "tail", NULL, NULL))
		return cmd_log(argc, argv, 10);
	if (is_cmd(cmd, "log", NULL, NULL))
		return cmd_log(argc, argv, -1);
	if (is_cmd(cmd, "rename", NULL, NULL))
		return cmd_rename(argc, argv);
	if (is_cmd(cmd, "rm", NULL, NULL))
		return cmd_rm(argc, argv);

	/* Smart default: treat first arg as session name → attach-or-create */
	return cmd_open((char *)cmd, argc, argv);
}

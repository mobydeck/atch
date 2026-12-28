/* Unit tests for term.c. Prints one TAP line per test, without a plan.
** Build: cc -I. -o test_term tests/test_term.c */
#include "../term.c"

static int failed;

static void check(const char *name, int ok)
{
	printf("%s - %s\n", ok ? "ok" : "not ok", name);
	failed |= !ok;
}

static size_t filter(const char *in, size_t len, size_t chunk, char *out)
{
	struct term_parser p = { 0 };
	unsigned char *o = (unsigned char *)out;
	size_t i, n = 0;

	for (i = 0; i < len; i += chunk)
		n += term_feed(&p, (const unsigned char *)in + i,
			       len - i < chunk ? len - i : chunk, o + n);
	n += term_flush(&p, o + n);
	return n;
}

/* The modes that in leaves set, as an escape sequence. */
static const char *restored(const char *in)
{
	static char out[TERM_EXTRA];
	struct term_parser p = { 0 };

	term_feed(&p, (const unsigned char *)in, strlen(in), NULL);
	out[term_restore(&p, (unsigned char *)out)] = '\0';
	return out;
}

static int undone(const char *in, const char *want)
{
	char out[TERM_EXTRA];
	struct term_parser p = { 0 };
	size_t n;

	term_feed(&p, (const unsigned char *)in, strlen(in), NULL);
	n = term_reset(&p, (unsigned char *)out);
	return n == strlen(want) && memcmp(out, want, n) == 0 &&
	    term_reset(&p, (unsigned char *)out) == 0;
}

static const char *queries[] = {
	"\033[c", "\033[0c", "\033[>c", "\033[>0c", "\033[=c", "\033Z", "\005",
	"\033[5n", "\033[6n", "\033[?6n", "\033[?996n", "\033[?2026$p",
	"\033[4$p", "\033[>q", "\033[>0q", "\033[?u", "\033[14t", "\033[18t",
	"\033[21t", "\033[x", "\033[?1;1;0S", "\033[?4m", "\033[1$w",
	"\033]10;?\a", "\033]11;?\033\\", "\033]4;1;?\a", "\033]52;c;?\a",
	"\033]21;foreground=?\a", "\033]1337;ReportCellSize\a",
	"\033P$qm\033\\", "\033P+q544e\033\\", "\033_Gi=1,a=q;AAAA\033\\",
};

static const char *others[] = {
	"plain text\r\n", "caf\303\251 \342\224\200", "\033[1;31m", "\033[H",
	"\033[2J", "\033[38:2::1:2:3m", "\033[4:3m", "\033[8;24;80t",
	"\033[22;0t", "\033[>4;2m", "\033[>4n", "\033[!p", "\033[2 q",
	"\033[?1049h", "\033[?1000;1006h", "\033[?25l", "\033[>1u", "\033[<u",
	"\033[=5;1u", "\033(B", "\0337", "\033=", "\033]0;what?\a",
	"\033]2;a;?\033\\", "\033]11;#000000\a", "\033]8;;http://x/?\a",
	"\033]133;A\a", "\033Pq#0~~\033\\", "\033_Ga=T,f=100;AAAA\033\\",
	"\033[3S", "\033[2;5r", "\033[?1;2c",
};
#define N(a) (sizeof(a) / sizeof((a)[0]))

static size_t random_stream(char *buf, size_t size)
{
	static const char *more[] = {
		"\033[?1049l", "\033[?1002h", "\033[?1000;1006l", "\033[?25h",
		"\033[?2004h", "\033[?2004l", "\033[?1h", "\033[?7l", "\033>",
		"\033[>7u", "\033[>u", "\033[<9u", "\033[=2;2u", "\033[=1;3u",
		"\033c", "\033[?47h", "\033[?1047l", "\033[?2048h",
		"\033[?2048l", "\033[>4m", "\033[ q", "\033]0;cut\033[1m",
		"\033[12\030", "\033\033[A", "\033",
	};
	size_t n = 0;

	while (n + 700 < size) {
		int r = rand() % 100;
		const char *s;

		if (r < 2) {		/* longer than the parser holds */
			n += (size_t)snprintf(buf + n, 600, "\033P%s%0*d\033\\",
					     r ? "q" : "+q",
					     200 + rand() % 200, 0);
			continue;
		}
		s = r < 30 ? queries[rand() % N(queries)] :
		    r < 70 ? others[rand() % N(others)] :
		    more[rand() % N(more)];
		strcpy(buf + n, s);
		n += strlen(s);
	}
	return n;
}

int main(void)
{
	static char in[8192], a[16384], b[16384];
	struct term_parser past, whole, cut;
	static const struct term_kbd no_flags;
	size_t i, n, m, len, skip;
	int ok, round;

	ok = 1;
	for (i = 0; i < N(queries); i++) {
		n = (size_t)snprintf(in, sizeof(in), "<%s>", queries[i]);
		if (filter(in, n, n, a) != 2 || memcmp(a, "<>", 2)) {
			printf("# kept: ESC%s\n", queries[i] + 1);
			ok = 0;
		}
	}
	check("term: queries are left out of a replay", ok);

	ok = 1;
	for (i = 0; i < N(others); i++) {
		n = strlen(others[i]);
		if (filter(others[i], n, n, a) != n || memcmp(a, others[i], n)) {
			printf("# changed: ESC%s\n", others[i] + 1);
			ok = 0;
		}
	}
	check("term: everything else is replayed unchanged", ok);

	n = filter("ab\033[?10", 7, 7, a);
	check("term: an unfinished sequence is not lost",
	      n == 7 && !memcmp(a, "ab\033[?10", 7));
	n = filter("\033[?2048h\033[?2048l\033[?2048hx", 25, 25, a);
	check("term: resize reports are turned on once, at the end",
	      n == 17 && !memcmp(a, "\033[?2048lx\033[?2048h", 17));

	check("term: modes are restored",
	      !strcmp(restored("\033[?1049;1000;1002h\033[?1006h\033[?25l"),
		      "\033[?1049h\033[?1000h\033[?1002h\033[?1006h\033[?25l"));
	check("term: modes that were turned off are not",
	      !strcmp(restored("\033[?1049h\033[?25l\033[?25h\033[?1049l"), ""));
	check("term: keyboard protocol is kept for each screen",
	      !strcmp(restored("\033[>1u\033[?1049h\033[>5u\033[>7u\033[<u"),
		      "\033[>1u\033[?1049h\033[>5u"));
	check("term: a full reset clears everything",
	      !strcmp(restored("\033[>1u\033[?1000h\033[4 q\033=\033c"), ""));
	check("term: modes are undone",
	      undone("\033[>1u\033[?1049h\033[>5u\033[?1003h\033[?25l\033="
		     "\033[>4;2m\033[6 q",
		     "\033[<1u\033[?1049l\033[<1u\033[?1003l\033[?25h\033>"
		     "\033[>4m\033[0 q"));

	/* Random recordings: the size of the pieces must not matter, and a
	 ** recording cut short must restore the same state as the whole. */
	srand(1);
	for (ok = 1, round = 0; ok && round < 300; round++) {
		len = random_stream(in, sizeof(in));
		n = filter(in, len, len, a);
		m = filter(in, len, 1 + (size_t)rand() % 9, b);
		ok = n == m && !memcmp(a, b, n);
	}
	check("term: the same result however the output is split", ok);

	for (ok = 1, round = 0; ok && round < 3000; round++) {
		if (round % 10 == 0)
			len = random_stream(in, 1500);
		i = (size_t)rand() % (len + 1);
		memset(&past, 0, sizeof(past));
		memset(&whole, 0, sizeof(whole));
		memset(&cut, 0, sizeof(cut));
		term_feed(&whole, (unsigned char *)in, len, NULL);
		term_feed(&past, (unsigned char *)in, i, NULL);
		/* Keyboard flags left behind on the hidden screen are lost. */
		if (!(past.st.modes & ALT_SCREEN) &&
		    memcmp(&past.st.kbd[1], &no_flags, sizeof(no_flags)))
			continue;
		skip = i + term_skip(&past, (unsigned char *)in + i, len - i);
		n = term_restore(&past, (unsigned char *)a);
		ok = n < TERM_EXTRA;
		term_feed(&cut, (unsigned char *)a, n, NULL);
		term_feed(&cut, (unsigned char *)in + skip, len - skip, NULL);
		n = term_restore(&whole, (unsigned char *)a);
		m = term_restore(&cut, (unsigned char *)b);
		ok = ok && n == m && !memcmp(a, b, n);
		if (!ok) {
			printf("# round %d, cut at %zu of %zu\n# whole:", round, i, len);
			for (skip = 0; skip < n; skip++)
				printf(a[skip] < 32 ? "^" : "%c", a[skip]);
			printf("\n# cut:  ");
			for (skip = 0; skip < m; skip++)
				printf(b[skip] < 32 ? "^" : "%c", b[skip]);
			printf("\n");
		}
	}
	check("term: a trimmed recording restores the same modes", ok);
	return failed;
}

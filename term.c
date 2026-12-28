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

/*
** Just enough of a terminal parser to replay recorded output safely:
**
** - Queries ("what color is your background?") are left out of a replay. The
**   program that asked is long past waiting, so the terminal's answers would
**   show up as typed input.
** - Modes (mouse, alternate screen, keyboard protocol, ...) are tracked, so
**   they can be restored when the output that set them is no longer recorded,
**   and undone when the terminal is handed back to the user's shell.
**
** Live output is never modified.
*/

enum { GROUND, ESCAPE, CSI, STRING, STRING_ESC };

/* The DEC private modes worth tracking, and whether they are on by default. */
static const struct {
	unsigned short num;
	unsigned char on;
} modes[] = {
	{ 47, 0 }, { 1047, 0 }, { 1049, 0 },	/* alternate screen */
	{ 1, 0 },	/* application cursor keys */
	{ 7, 1 },	/* autowrap */
	{ 9, 0 }, { 1000, 0 }, { 1001, 0 }, { 1002, 0 }, { 1003, 0 },	/* mouse */
	{ 1005, 0 }, { 1006, 0 }, { 1015, 0 }, { 1016, 0 },	/* mouse encoding */
	{ 1004, 0 },	/* focus events */
	{ 25, 1 },	/* cursor visible */
	{ 66, 0 },	/* application keypad */
	{ 2004, 0 },	/* bracketed paste */
	{ 2031, 0 },	/* color scheme updates */
	{ 2048, 0 },	/* in-band resize notifications */
};
#define NMODES (sizeof(modes) / sizeof(modes[0]))
#define ALT_SCREEN 7u		/* the first three */

static unsigned mode_bit(int num)
{
	size_t i;

	for (i = 0; i < NMODES; i++)
		if (modes[i].num == num)
			return 1u << i;
	return 0;
}

/* A parsed control sequence: ESC [ prefix params intermediate final */
struct csi {
	unsigned char prefix, inter, final;
	int nparams;
	int param[16];		/* -1 if left out */
};

/* Returns 0 if seq is not a complete control sequence. */
static int parse_csi(const unsigned char *seq, size_t len, struct csi *c)
{
	size_t i = 2;
	int sub = 0;

	memset(c, 0, sizeof(*c));
	if (len < 3 || seq[1] != '[')
		return 0;
	c->final = seq[len - 1];
	if (c->final < 0x40 || c->final > 0x7e)
		return 0;
	if (seq[i] >= '<' && seq[i] <= '?')
		c->prefix = seq[i++];
	c->param[0] = -1;
	c->nparams = 1;
	for (; i < len - 1; i++) {
		int *p = &c->param[c->nparams - 1];

		if (seq[i] == ';') {
			if (c->nparams == 16)
				break;
			c->param[c->nparams++] = -1;
			sub = 0;
		} else if (seq[i] == ':') {
			sub = 1;
		} else if (seq[i] >= '0' && seq[i] <= '9') {
			if (!sub && *p < 100000)
				*p = (*p < 0 ? 0 : *p * 10) + seq[i] - '0';
		} else if (seq[i] >= 0x20 && seq[i] <= 0x2f) {
			c->inter = seq[i];
		}
	}
	return 1;
}

/* OSC number ; ... ? */
static int is_osc_query(const char *body, size_t len)
{
	size_t i = 0, start;
	int num = 0;

	while (i < len && i < 5 && body[i] >= '0' && body[i] <= '9')
		num = num * 10 + body[i++] - '0';
	if (i == 0 || i >= len || body[i] != ';')
		return 0;
	if (num == 1337)
		return len - i > 6 && memcmp(body + i, ";Report", 7) == 0;
	if (num != 4 && num != 5 && !(num >= 10 && num <= 19) && num != 21 &&
	    num != 50 && num != 52)
		return 0;
	for (start = ++i; i <= len; i++) {
		if (i < len && body[i] != ';')
			continue;
		if (i > start && body[i - 1] == '?' &&
		    (i - start == 1 || (num == 21 && body[i - 2] == '=')))
			return 1;
		start = i + 1;
	}
	return 0;
}

/* Does the held sequence make the terminal send something back? */
static int is_query(const struct term_parser *p)
{
	const unsigned char *s = p->seq;
	const char *body = (const char *)s + 2;
	size_t len = p->len, i;
	struct csi c;

	if (len < 2)
		return 0;
	if (parse_csi(s, len, &c)) {
		switch (c.final) {
		case 'c':	/* device attributes */
			return !c.inter && c.prefix != '?';
		case 'n':	/* status, cursor position */
			return !c.inter && (!c.prefix || c.prefix == '?');
		case 'p':	/* mode state */
			return c.inter == '$';
		case 'q':	/* terminal version */
			return !c.inter && c.prefix == '>';
		case 'u':	/* keyboard protocol, terminal state */
			return (!c.inter && c.prefix == '?') ||
			    c.inter == '$' || c.inter == '&';
		case 't':	/* window size, position, title */
			return !c.inter && !c.prefix && (c.param[0] == 11 ||
			    (c.param[0] >= 13 && c.param[0] <= 21));
		case 'x':	/* terminal parameters */
			return !c.inter && !c.prefix;
		case 'y':	/* checksum */
			return c.inter == '*';
		case 'w':	/* presentation state */
			return c.inter == '$';
		case 'R':	/* color stack */
			return c.inter == '#';
		case 'm':	/* key modifier options */
		case 'S':	/* graphics attributes */
			return !c.inter && c.prefix == '?';
		case 'h':	/* answers at once; term_flush() turns it on */
			return !c.inter && c.prefix == '?' &&
			    c.nparams == 1 && c.param[0] == 2048;
		}
		return 0;
	}
	if (s[1] == 'Z')	/* identify */
		return len == 2;

	/* A string: leave out the terminator, if it is there. */
	len -= 2;
	if (len > 0 && body[len - 1] == '\a')
		len--;
	else if (len > 1 && body[len - 2] == '\033')
		len -= 2;
	switch (s[1]) {
	case 'P':		/* settings, terminfo */
		return len >= 2 && (body[0] == '$' || body[0] == '+') &&
		    body[1] == 'q';
	case '_':		/* kitty graphics */
		if (len == 0 || body[0] != 'G')
			return 0;
		for (i = 1; i + 3 <= len && body[i - 1] != ';'; i++)
			if ((i == 1 || body[i - 1] == ',') &&
			    memcmp(body + i, "a=q", 3) == 0)
				return 1;
		return 0;
	case ']':
		return is_osc_query(body, len);
	}
	return 0;
}

static void set_mode(struct term_state *st, int num, int on)
{
	unsigned bit = mode_bit(num);
	size_t i;

	if (!bit)
		return;
	if (bit & ALT_SCREEN)
		st->modes &= ~ALT_SCREEN;
	for (i = 0; !(bit >> i & 1); i++) ;
	if (on != modes[i].on)
		st->modes |= bit;
	else
		st->modes &= ~bit;
}

/* The kitty keyboard protocol: a stack of flags for each screen. */
static void apply_kbd(struct term_state *st, const struct csi *c)
{
	struct term_kbd *k = &st->kbd[(st->modes & ALT_SCREEN) != 0];
	int n = c->param[0], how = c->nparams > 1 ? c->param[1] : 1;

	if (c->prefix == '>') {
		if (k->depth == TERM_KBD_MAX)
			memmove(k->flags, k->flags + 1, TERM_KBD_MAX);
		else
			k->depth++;
		k->flags[k->depth] = n > 0 ? n : 0;
	} else if (c->prefix == '<') {
		n = n > 0 ? n : 1;
		if (n > k->depth)
			memset(k, 0, sizeof(*k));
		else
			k->depth -= n;
	} else if (c->prefix == '=') {
		n = n > 0 ? n : 0;
		if (how == 2)
			k->flags[k->depth] |= n;
		else if (how == 3)
			k->flags[k->depth] &= ~n;
		else
			k->flags[k->depth] = n;
	}
}

/* Update the state from the complete sequence in p->seq. */
static void apply(struct term_parser *p)
{
	struct term_state *st = &p->st;
	struct csi c;
	int i;

	if (p->len == 2 && p->seq[1] == 'c')
		memset(st, 0, sizeof(*st));
	else if (p->len == 2 && (p->seq[1] == '=' || p->seq[1] == '>'))
		st->keypad = p->seq[1] == '=';
	if (!parse_csi(p->seq, p->len, &c))
		return;

	if (c.prefix == '?' && !c.inter && (c.final == 'h' || c.final == 'l')) {
		for (i = 0; i < c.nparams; i++)
			set_mode(st, c.param[i], c.final == 'h');
	} else if (c.final == 'p' && c.inter == '!') {	/* soft reset */
		set_mode(st, 1, 0);
		set_mode(st, 25, 1);
		set_mode(st, 66, 0);
		st->keypad = 0;
	} else if (c.final == 'u' && !c.inter) {
		apply_kbd(st, &c);
	} else if (c.final == 'm' && c.prefix == '>') {
		if (c.param[0] < 0 || c.param[0] == 4)
			st->modkeys = c.nparams > 1 && c.param[1] > 0 ?
			    c.param[1] : 0;
	} else if (c.final == 'n' && c.prefix == '>') {
		if (c.param[0] == 4)
			st->modkeys = 0;
	} else if (c.final == 'q' && c.inter == ' ') {
		st->cursor = c.param[0] > 0 ? c.param[0] : 0;
	}
}

static void emit(struct term_parser *p, const unsigned char *s, size_t n)
{
	if (p->out) {
		memcpy(p->out, s, n);
		p->out += n;
	}
}

/* Add a byte to the current sequence. Sequences are held back until we know
** what they are; one that does not fit (an image, say) is judged by its start. */
static void hold(struct term_parser *p, unsigned char c)
{
	if (p->len < sizeof(p->seq)) {
		p->seq[p->len++] = c;
	} else if (!p->over) {
		p->over = 1;
		if (!p->sent && is_query(p))
			p->drop = 1;
		else if (!p->sent) {
			emit(p, p->seq, p->len);
			p->sent = 1;
		}
	}
	if (p->sent)
		emit(p, &c, 1);
}

static void start(struct term_parser *p)
{
	p->state = ESCAPE;
	p->len = 0;
	p->over = p->sent = p->drop = 0;
	hold(p, '\033');
}

static void finish(struct term_parser *p)
{
	if (!p->sent && !p->drop && !is_query(p))
		emit(p, p->seq, p->len);
	if (!p->over)
		apply(p);
	p->state = GROUND;
	p->len = 0;
	p->over = p->sent = p->drop = 0;
}

static void feed_byte(struct term_parser *p, unsigned char c)
{
	int cancel = c == 0x18 || c == 0x1a;

	if (p->state == STRING_ESC) {
		int sent = p->sent;

		if (c == '\\') {
			hold(p, c);
			finish(p);
			return;
		}
		/* Not the terminator: the ESC cut the string short and
		 ** starts a new sequence. */
		if (!p->over)
			p->len--;
		finish(p);
		start(p);
		p->sent = sent;
	}

	switch (p->state) {
	case GROUND:
		if (c == '\033')
			start(p);
		else if (c != 0x05)	/* a request for the answerback */
			emit(p, &c, 1);
		break;
	case ESCAPE:
	case CSI:
		if (c == '\033') {
			finish(p);
			start(p);
			break;
		}
		hold(p, c);
		if (cancel || c >= 0x80)
			finish(p);
		else if (c < 0x20)
			break;
		else if (p->state == CSI) {
			if (c >= 0x40 && c <= 0x7e)
				finish(p);
		} else if (p->len == 2 && c == '[')
			p->state = CSI;
		else if (p->len == 2 && strchr("]P_^X", c))
			p->state = STRING;
		else if (c >= 0x30)
			finish(p);
		break;
	case STRING:
		hold(p, c);
		if (cancel || (c == '\a' && p->seq[1] == ']'))
			finish(p);
		else if (c == '\033')
			p->state = STRING_ESC;
		break;
	}
}

/* Follow n bytes of terminal output. If out is not NULL, copy them there
** without the queries and return the number of bytes copied; out must have
** room for n + TERM_EXTRA bytes. */
size_t term_feed(struct term_parser *p, const unsigned char *buf, size_t n,
		 unsigned char *out)
{
	size_t i;

	p->out = out;
	for (i = 0; i < n; i++)
		feed_byte(p, buf[i]);
	n = out ? (size_t)(p->out - out) : 0;
	p->out = NULL;
	return n;
}

/* End of a filtered replay: copy out what is still held back. If the recording
** stops in the middle of a sequence, live output continues it. */
size_t term_flush(struct term_parser *p, unsigned char *out)
{
	static const char resize[] = "\033[?2048h";
	size_t n;

	p->out = out;
	if (p->st.modes & mode_bit(2048))
		emit(p, (const unsigned char *)resize, sizeof(resize) - 1);
	if (p->state != GROUND && !p->sent && !p->drop) {
		emit(p, p->seq, p->len);
		p->sent = 1;
	}
	n = (size_t)(p->out - out);
	p->out = NULL;
	return n;
}

/* p has followed the output before buf, which is about to be thrown away.
** Return how much of buf to throw away too, because it only makes sense
** together with it: the rest of a character or of a long sequence. */
size_t term_skip(struct term_parser *p, const unsigned char *buf, size_t n)
{
	struct term_parser saved = *p;
	size_t i = 0;

	if (p->state == GROUND) {
		while (i < n && i < 3 && (buf[i] & 0xc0) == 0x80)
			i++;
		return i;
	}
	while (i < n && p->over)
		feed_byte(p, buf[i++]);
	if (p->over) {		/* no end in sight; don't lose everything */
		*p = saved;
		return 0;
	}
	return i;
}

/* Follow the first n bytes of a file. */
void term_scan(struct term_parser *p, int fd, off_t n)
{
	unsigned char buf[BUFSIZE];
	off_t pos = 0;
	ssize_t len;

	while (pos < n) {
		len = pread(fd, buf, n - pos < (off_t)sizeof(buf) ?
			    (size_t)(n - pos) : sizeof(buf), pos);
		if (len <= 0)
			break;
		term_feed(p, buf, (size_t)len, NULL);
		pos += len;
	}
}

static size_t put(unsigned char *out, size_t n, const char *fmt, int arg)
{
	return n + (size_t)snprintf((char *)out + n, TERM_EXTRA - n, fmt, arg);
}

static size_t put_modes(const struct term_state *st, unsigned which, int restore,
			unsigned char *out, size_t n)
{
	size_t i;

	for (i = 0; i < NMODES; i++)
		if (st->modes & which & 1u << i)
			n = put(out, n, modes[i].on != restore ?
				"\033[?%dh" : "\033[?%dl", modes[i].num);
	return n;
}

/* Write to out what brings a terminal with default settings to where p is, and
** return the length (less than TERM_EXTRA). Includes an unfinished sequence. */
size_t term_restore(const struct term_parser *p, unsigned char *out)
{
	const struct term_state *st = &p->st;
	size_t n = 0;
	int alt, i;

	for (alt = 0; alt <= ((st->modes & ALT_SCREEN) != 0); alt++) {
		if (alt)
			n = put_modes(st, ALT_SCREEN, 1, out, n);
		if (st->kbd[alt].flags[0])
			n = put(out, n, "\033[=%d;1u", st->kbd[alt].flags[0]);
		for (i = 1; i <= st->kbd[alt].depth; i++)
			n = put(out, n, "\033[>%du", st->kbd[alt].flags[i]);
	}
	n = put_modes(st, ~ALT_SCREEN, 1, out, n);
	if (st->keypad)
		n = put(out, n, "\033=", 0);
	if (st->modkeys)
		n = put(out, n, "\033[>4;%dm", st->modkeys);
	if (st->cursor)
		n = put(out, n, "\033[%d q", st->cursor);
	if (p->state != GROUND && !p->over) {
		memcpy(out + n, p->seq, p->len);
		n += p->len;
	}
	return n;
}

/* Write to out what brings the terminal back to its default settings, and
** return the length (less than TERM_EXTRA). */
size_t term_reset(struct term_parser *p, unsigned char *out)
{
	struct term_state *st = &p->st;
	size_t n = 0;
	int alt;

	for (alt = (st->modes & ALT_SCREEN) != 0; alt >= 0; alt--) {
		if (st->kbd[alt].depth)
			n = put(out, n, "\033[<%du", st->kbd[alt].depth);
		if (st->kbd[alt].flags[0])
			n = put(out, n, "\033[=0;1u", 0);
		if (alt)
			n = put_modes(st, ALT_SCREEN, 0, out, n);
	}
	n = put_modes(st, ~ALT_SCREEN, 0, out, n);
	if (st->keypad)
		n = put(out, n, "\033>", 0);
	if (st->modkeys)
		n = put(out, n, "\033[>4m", 0);
	if (st->cursor)
		n = put(out, n, "\033[0 q", 0);
	memset(st, 0, sizeof(*st));
	return n;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * IRC host[:port] [nickname] [PLAIN]: chat, on a 3270. The connection is
 * encrypted unless one says PLAIN.
 *
 * Each channel, and each person who writes to us alone, has a window that
 * keeps its latest lines. Window 1 is for the server. The input line is
 * written only in answer to Enter, so nothing disturbs what one types.
 */
#include <tims/channel.h>
#include <tims/screen.h>

#define WIDTH		(COLUMNS - 1)	/* after the attribute */
#define TOP		1		/* rows of messages */
#define PAGE		19
#define WINDOWS_ROW	20
#define INPUT_ROW	21		/* two rows */
#define INPUT_WIDTH	(2 * COLUMNS - 1)
#define KEYS_ROW	23

#define WINDOWS		12
#define HISTORY		500		/* lines of each */
#define NAME_SIZE	64
#define NICKS		3000		/* that we remember in a channel */
#define NICK_SIZE	32
#define TEXT_SIZE	1024
#define PARAMETERS	16
#define TICK		30		/* seconds */
#define PATIENCE	60

struct window {
	char name[NAME_SIZE];		/* empty if not in use */
	char topic[WIDTH];
	bool channel;
	bool joined;
	bool unread, mentioned;
	unsigned long total;		/* lines ever written */
	unsigned long back;		/* how far it is scrolled */
	bool bright[HISTORY];
	char lines[HISTORY][WIDTH];
	int nicks;
	char nick[NICKS][NICK_SIZE];
};

static struct window windows[WINDOWS];
static struct window *shown = &windows[0];

static char host[128], nick[NICK_SIZE];
static long port;
static bool encrypt = true;
static bool connected, registered, finished, show_names, alarm;
static int quiet;			/* ticks without a word */

static ecb_t keyboard, timer;

static char line[TEXT_SIZE];		/* from the server */
static size_t line_length;

/* ---- Text ------------------------------------------------------------- */

/* On IRC {}|^ are the small letters of []\~. */
static char fold(char c)
{
	return c >= 'A' && c <= '^' ? (char)(c + 32) : c;
}

static bool same(const char *a, const char *b)
{
	for (; *a && fold(*a) == fold(*b); a++, b++)
		;
	return !*a && !*b;
}

static bool is_channel(const char *name)
{
	return name[0] == '#' || name[0] == '&' || name[0] == '+' ||
	       name[0] == '!';
}

static bool in_nick(char c)
{
	return (c >= 'A' && c <= '}') || (c >= '0' && c <= '9') || c == '-';
}

/* Does the text speak to us? */
static bool mentions_us(const char *text)
{
	for (const char *p = text; *p; p++) {
		size_t i = 0;

		if (p > text && in_nick(p[-1]))
			continue;
		while (nick[i] && fold(p[i]) == fold(nick[i]))
			i++;
		if (!nick[i] && !in_nick(p[i]))
			return true;
	}
	return false;
}

/* What to show for a character that is not in Latin-1 */
static const char *substitute(unsigned int c)
{
	switch (c) {
	case 0x2018: case 0x2019: case 0x201a: return "'";
	case 0x201c: case 0x201d: case 0x201e: return "\"";
	case 0x2010: case 0x2011: case 0x2012:
	case 0x2013: case 0x2014: case 0x2212: return "-";
	case 0x2022: return "*";
	case 0x2026: return "...";
	case 0x20ac: return "EUR";
	case 0x2190: return "<-";
	case 0x2192: return "->";
	case 0x200b: case 0x200d: case 0x2060:
	case 0xfe0f: case 0xfeff: return "";
	default: return "?";
	}
}

/* Skip the numbers that say which color. */
static const char *skip_color(const char *p)
{
	for (int part = 0; part < 2; part++) {
		for (int i = 0; i < 2 && *p >= '0' && *p <= '9'; i++)
			p++;
		if (part || *p != ',' || p[1] < '0' || p[1] > '9')
			break;
		p++;
	}
	return p;
}

/* Turn UTF-8 with formatting codes into plain Latin-1. */
static size_t plain(char *to, size_t size, const char *from)
{
	size_t used = 0;

	while (*from && used + 4 < size) {
		unsigned char c = (unsigned char)*from++;
		unsigned int code;
		int more;

		if (c == 3) {
			from = skip_color(from);
			continue;
		}
		if (c == '\t')
			c = ' ';
		if (c < ' ' || c == 0x7f)
			continue;
		if (c < 0x80) {
			to[used++] = (char)c;
			continue;
		}
		more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc2 ? 1 : 0;
		code = c & (0x3f >> more);
		for (int i = 0; i < more; i++)
			if ((from[i] & 0xc0) != 0x80)
				more = 0;	/* not UTF-8 */
			else
				code = code << 6 | (from[i] & 0x3f);
		if (more == 0)
			code = c;	/* then probably Latin-1 */
		from += more;
		if (code >= 0xa0 && code < 0x100)
			to[used++] = (char)code;
		else
			for (const char *s = substitute(code); *s; s++)
				to[used++] = *s;
	}
	to[used] = '\0';
	return used;
}

/* ---- Windows ---------------------------------------------------------- */

static struct window *find_window(const char *name)
{
	for (int i = 1; i < WINDOWS; i++)
		if (windows[i].name[0] && same(windows[i].name, name))
			return &windows[i];
	return NULL;
}

/* Returns the server's window if there are too many. */
static struct window *make_window(const char *name)
{
	struct window *w = find_window(name);

	for (int i = 1; !w && i < WINDOWS; i++)
		if (!windows[i].name[0]) {
			w = &windows[i];
			w->topic[0] = '\0';
			w->total = w->back = 0;
			w->nicks = 0;
			w->channel = is_channel(name);
			w->joined = w->unread = w->mentioned = false;
			format(w->name, sizeof(w->name), "%s", name);
		}
	return w ? w : &windows[0];
}

static void switch_to(struct window *w)
{
	shown = w;
	w->unread = w->mentioned = false;
}

static void step_window(int step)
{
	int i = (int)(shown - windows);

	do
		i = (i + step + WINDOWS) % WINDOWS;
	while (!windows[i].name[0]);
	switch_to(&windows[i]);
}

static void close_window(struct window *w)
{
	if (w == &windows[0])
		return;
	if (w == shown)
		step_window(-1);
	w->name[0] = '\0';
}

static void add_line(struct window *w, const char *text, size_t length,
		     size_t indent, bool bright)
{
	char *to = w->lines[w->total % HISTORY];

	memset(to, ' ', WIDTH);
	memcpy(to + indent, text, length);
	w->bright[w->total % HISTORY] = bright;
	w->total++;
	if (w->back)			/* keep showing the same lines */
		w->back++;
}

/* Add text with the time in front, broken into lines between words. */
static void __attribute__((format(printf, 3, 4)))
add(struct window *w, bool bright, const char *text, ...)
{
	char now[20], raw[TEXT_SIZE + 100], clean[TEXT_SIZE + 100];
	const char *p = clean;
	size_t indent = 0, length, part;
	va_list args;

	va_start(args, text);
	format_list(raw, sizeof(raw), text, args);
	va_end(args);
	format_time(now, clock_now());
	now[16] = '\0';
	format(clean, sizeof(clean), "%s ", now + 11);
	length = 6 + plain(clean + 6, sizeof(clean) - 6, raw);
	do {
		part = length;
		if (part > WIDTH - indent) {
			part = WIDTH - indent;
			while (part > 20 && p[part] != ' ')
				part--;
			if (part == 20)
				part = WIDTH - indent;	/* one long word */
		}
		add_line(w, p, part, indent, bright);
		p += part;
		length -= part;
		while (length > 0 && *p == ' ') {
			p++;
			length--;
		}
		indent = 6;
	} while (length > 0);
	if (w != shown)
		w->unread = true;
}

/* ---- Who is in a channel ---------------------------------------------- */

static int find_nick(const struct window *w, const char *name)
{
	for (int i = 0; i < w->nicks; i++)
		if (same(w->nick[i], name))
			return i;
	return -1;
}

static void add_nick(struct window *w, const char *name)
{
	if (w->nicks < NICKS && find_nick(w, name) < 0)
		format(w->nick[w->nicks++], NICK_SIZE, "%s", name);
}

static bool remove_nick(struct window *w, const char *name)
{
	int i = find_nick(w, name);

	if (i < 0)
		return false;
	w->nicks--;
	memmove(w->nick[i], w->nick[w->nicks], NICK_SIZE);
	return true;
}

/* ---- The screen ------------------------------------------------------- */

static void put_row(struct screen *s, int row, int attribute,
		    const char *text, size_t length)
{
	screen_field(s, row, 0, attribute);
	screen_text(s, text, length < WIDTH ? length : WIDTH, WIDTH, WIDTH);
}

static void put_windows(struct screen *s)
{
	char text[WINDOWS * (NAME_SIZE + 8)] = "";
	size_t used = 0, start = 0;

	for (int i = 0; i < WINDOWS; i++) {
		struct window *w = &windows[i];

		if (!w->name[0])
			continue;
		used += format(text + used, sizeof(text) - used,
			       w == shown ? "[%d %s%s] " : " %d %s%s  ", i + 1,
			       w->name, w->mentioned ? "!!" :
			       w->unread ? "+" : "");
		if (w == shown && used > WIDTH)
			start = used - WIDTH;
	}
	if (shown->back) {		/* do not miss what is new */
		static const char more[] = "  PF8: more below";
		size_t place = WIDTH - (sizeof(more) - 1);

		while (used < sizeof(text) - 1 && used - start < WIDTH)
			text[used++] = ' ';
		memcpy(text + start + place, more, sizeof(more) - 1);
	}
	put_row(s, WINDOWS_ROW, FIELD_BRIGHT, text + start, used - start);
}

enum refresh {
	UPDATE,			/* something came from the network */
	ANSWER,			/* a key, but leave the input line alone */
	NEW_LINE,		/* after Enter */
	EVERYTHING,
};

static long show(enum refresh how)
{
	static const char keys[] = "PF1=Help  PF3=Quit  PF7=Back  "
		"PF8=Forward  PF10=Window left  PF11=Right";
	static struct screen s;
	unsigned long first, have;
	char title[TEXT_SIZE];

	if (how == EVERYTHING || how == NEW_LINE)
		screen_begin(&s);
	else
		screen_update(&s, how == ANSWER, alarm);
	alarm = false;
	format(title, sizeof(title), "%s%s%s", shown->name,
	       shown->topic[0] ? ": " : "", shown->topic);
	put_row(&s, 0, FIELD_BRIGHT, title, strlen(title));

	have = shown->total < HISTORY ? shown->total : HISTORY;
	if (shown->back + PAGE > have)
		shown->back = have > PAGE ? have - PAGE : 0;
	first = shown->total - shown->back;
	first = first > PAGE ? first - PAGE : 0;
	for (unsigned long i = first; i < first + PAGE; i++) {
		int row = TOP + (int)(i - first);

		if (i < shown->total)
			put_row(&s, row, shown->bright[i % HISTORY]
				? FIELD_BRIGHT : FIELD_TEXT,
				shown->lines[i % HISTORY], WIDTH);
		else
			put_row(&s, row, FIELD_TEXT, "", 0);
	}
	put_windows(&s);
	if (how == EVERYTHING || how == NEW_LINE) {
		screen_field(&s, INPUT_ROW, 0, FIELD_INPUT);
		screen_text(&s, "", 0, 0, INPUT_WIDTH);
		put_row(&s, KEYS_ROW, FIELD_TEXT, keys, strlen(keys));
		screen_cursor(&s, INPUT_ROW, 1);
	}
	return screen_show(&s);
}

/* ---- To the server ---------------------------------------------------- */

/* why is NULL if the server has closed the connection. */
static void lost(const char *why)
{
	if (!connected)
		return;
	connected = registered = false;
	channel_close();
	for (int i = 0; i < WINDOWS; i++)
		if (windows[i].name[0])
			add(&windows[i], true,
			    "* Disconnected: %s. /RECONNECT tries again",
			    why ? why : "the server closed the connection");
}

static bool __attribute__((format(printf, 1, 2)))
send(const char *text, ...)
{
	char message[513];
	size_t length;
	va_list args;
	long result;

	if (!connected) {
		add(shown, true, "* Not connected. /RECONNECT tries again");
		return false;
	}
	va_start(args, text);
	length = format_list(message, sizeof(message) - 2, text, args);
	va_end(args);
	if (length > 510)
		length = 510;
	memcpy(message + length, "\r\n", 2);
	result = channel_send(message, length + 2, PATIENCE);
	if (result < 0)
		lost(channel_text());
	return result >= 0;
}

static long connect_to_server(void)
{
	char user[9];
	long result = channel_open(host, (int)port, encrypt, PATIENCE);

	if (result < 0)
		return result;
	connected = true;
	registered = false;
	line_length = 0;
	quiet = 0;
	session_user(user);
	for (char *p = user; *p; p++)
		*p = fold(*p);
	send("NICK %s", nick);
	send("USER %s 0 * :%s", user, nick);
	return 0;
}

/* ---- From the server -------------------------------------------------- */

struct message {
	char *from;			/* a nickname, or a server */
	char *command;
	int count;
	char *parameter[PARAMETERS];	/* the rest are empty */
};

static void parse(char *text, struct message *m)
{
	static char nothing[1];

	m->from = nothing;
	m->count = 0;
	for (int i = 0; i < PARAMETERS; i++)
		m->parameter[i] = nothing;
	if (*text == '@') {			/* tags, which we did not ask for */
		while (*text && *text != ' ')
			text++;
		while (*text == ' ')
			text++;
	}
	if (*text == ':') {
		m->from = ++text;
		while (*text && *text != ' ') {
			if (*text == '!')
				*text = '\0';
			text++;
		}
		if (*text)
			*text++ = '\0';
	}
	while (*text == ' ')
		text++;
	m->command = text;
	for (;;) {
		while (*text && *text != ' ')
			text++;
		while (*text == ' ')
			*text++ = '\0';
		if (!*text || m->count == PARAMETERS)
			return;
		m->parameter[m->count++] = *text == ':' ? text + 1 : text;
		if (*text == ':')
			return;
	}
}

/* All parameters from one on */
static void join(char *to, size_t size, const struct message *m, int first)
{
	size_t used = 0;

	to[0] = '\0';
	for (int i = first; i < m->count && used + 1 < size; i++)
		used += format(to + used, size - used, "%s%s",
			       i > first ? " " : "", m->parameter[i]);
}

/* A request to our program rather than to us */
static void client_request(const char *from, char *text)
{
	size_t length = strlen(text);

	if (length > 0 && text[length - 1] == 1)
		text[length - 1] = '\0';
	add(shown, false, "* %s asks for %s", from, text);
	if (strcmp(text, "VERSION") == 0)
		send("NOTICE %s :\001VERSION TIMS IRC\001", from);
	else if (memcmp(text, "PING ", 5) == 0)
		send("NOTICE %s :\001%s\001", from, text);
}

static void message_text(struct message *m, bool notice)
{
	char *to = m->parameter[0], *text = m->parameter[1];
	bool ours = same(to, nick), action, mention;
	struct window *w;

	while (*to == '@' || *to == '+')	/* only to its operators */
		to++;
	action = memcmp(text, "\001ACTION ", 8) == 0;
	if (action) {
		size_t length = strlen(text += 8);

		if (length > 0 && text[length - 1] == 1)
			text[length - 1] = '\0';
	} else if (text[0] == 1) {
		if (!notice)
			client_request(m->from, text + 1);
		return;
	}
	if (notice) {
		w = find_window(ours ? m->from : to);
		if (!w)
			w = registered && ours ? shown : &windows[0];
		add(w, false, "-%s- %s", m->from, text);
		return;
	}
	w = ours ? make_window(m->from) : find_window(to);
	if (!w)
		w = &windows[0];
	mention = ours || mentions_us(text);
	add(w, mention, action ? "* %s %s" : "<%s> %s", m->from, text);
	if (mention && w != shown)
		w->mentioned = true;
	if (mention)
		alarm = true;
}

static void somebody_joined(struct message *m)
{
	struct window *w;

	if (same(m->from, nick)) {
		w = make_window(m->parameter[0]);
		w->joined = true;
		w->nicks = 0;
		w->topic[0] = '\0';
		switch_to(w);
		add(w, false, "* You are in %s", m->parameter[0]);
		return;
	}
	w = find_window(m->parameter[0]);
	if (w) {
		add_nick(w, m->from);
		add(w, false, "* %s has joined", m->from);
	}
}

static void somebody_left(struct message *m, const char *who, bool kicked)
{
	struct window *w = find_window(m->parameter[0]);
	const char *why = m->parameter[kicked ? 2 : 1];

	if (!w)
		return;
	remove_nick(w, who);
	if (same(who, nick)) {
		w->joined = false;
		if (!kicked) {
			close_window(w);
			return;
		}
		alarm = true;
	}
	if (kicked)
		add(w, same(who, nick), "* %s put %s out: %s", m->from, who,
		    why);
	else
		add(w, false, "* %s has left%s%s", who, *why ? ": " : "",
		    why);
}

static void somebody_quit(struct message *m)
{
	for (int i = 1; i < WINDOWS; i++) {
		struct window *w = &windows[i];

		if (!w->name[0])
			continue;
		if (w->channel ? remove_nick(w, m->from)
			       : same(w->name, m->from))
			add(w, false, "* %s has gone: %s", m->from,
			    m->parameter[0]);
	}
}

static void new_nick(struct message *m)
{
	const char *to = m->parameter[0];
	bool ours = same(m->from, nick);

	if (ours) {
		format(nick, sizeof(nick), "%s", to);
		add(&windows[0], false, "* You are now %s", nick);
	}
	for (int i = 1; i < WINDOWS; i++) {
		struct window *w = &windows[i];

		if (!w->name[0])
			continue;
		if (w->channel ? !remove_nick(w, m->from)
			       : !same(w->name, m->from))
			continue;
		if (w->channel)
			add_nick(w, to);
		else if (!find_window(to))
			format(w->name, sizeof(w->name), "%s", to);
		add(w, false, "* %s is now %s", m->from, to);
	}
}

static void set_topic(const char *channel, const char *text)
{
	struct window *w = find_window(channel);
	char clean[TEXT_SIZE];

	if (!w)
		return;
	plain(clean, sizeof(clean), text);
	format(w->topic, sizeof(w->topic), "%s", clean);
}

static void add_names(struct message *m)
{
	struct window *w = find_window(m->parameter[2]);
	char *p = m->parameter[3], *start;

	if (show_names)
		add(shown, false, "* In %s: %s", m->parameter[2], p);
	while (w && *p) {
		while (*p == ' ' || *p == '~' || *p == '&' || *p == '@' ||
		       *p == '%' || *p == '+' || *p == '!')
			p++;
		for (start = p; *p && *p != ' '; p++)
			;
		if (*p)
			*p++ = '\0';
		if (*start)
			add_nick(w, start);
	}
}

static void nick_refused(struct message *m)
{
	size_t length = strlen(nick);

	if (registered || length + 2 > sizeof(nick)) {
		add(shown, true, "* %s: %s", m->parameter[1], m->parameter[2]);
		return;
	}
	format(nick + length, 2, "_");
	send("NICK %s", nick);
}

static void welcome(struct message *m)
{
	registered = true;
	format(nick, sizeof(nick), "%s", m->parameter[0]);
	add(&windows[0], false, "%s", m->parameter[1]);
	for (int i = 1; i < WINDOWS; i++)	/* after /RECONNECT */
		if (windows[i].name[0] && windows[i].joined)
			send("JOIN %s", windows[i].name);
}

static void numeric(struct message *m, long number)
{
	char text[TEXT_SIZE];
	struct window *w;

	switch (number) {
	case 1:
		welcome(m);
		return;
	case 332:
		set_topic(m->parameter[1], m->parameter[2]);
		w = find_window(m->parameter[1]);
		add(w ? w : shown, false, "* The topic of %s: %s",
		    m->parameter[1], m->parameter[2]);
		return;
	case 4: case 5:				/* of use to programs only */
	case 329: case 333:
		return;
	case 353:
		add_names(m);
		return;
	case 366:
		w = find_window(m->parameter[1]);
		if (w && !show_names)
			add(w, false, w->nicks == 1 ? "* You are alone here"
						    : "* %d people are here",
			    w->nicks);
		show_names = false;
		return;
	case 433: case 436: case 437:
		nick_refused(m);
		return;
	}
	join(text, sizeof(text), m, 1);
	/* The greeting, and otherwise the answer to what one did last */
	w = number < 300 || (number >= 372 && number <= 376) ? &windows[0]
							     : shown;
	add(w, number >= 400, "%s%s", number >= 400 ? "* " : "", text);
}

static void handle_line(char *text)
{
	char rest[TEXT_SIZE];
	struct message m;
	struct window *w;
	long number;

	parse(text, &m);
	make_upper(m.command);
	if (strcmp(m.command, "PING") == 0) {
		send("PONG :%s", m.parameter[0]);
	} else if (strcmp(m.command, "PONG") == 0) {
		;
	} else if (strcmp(m.command, "PRIVMSG") == 0) {
		message_text(&m, false);
	} else if (strcmp(m.command, "NOTICE") == 0) {
		message_text(&m, true);
	} else if (strcmp(m.command, "JOIN") == 0) {
		somebody_joined(&m);
	} else if (strcmp(m.command, "PART") == 0) {
		somebody_left(&m, m.from, false);
	} else if (strcmp(m.command, "KICK") == 0) {
		somebody_left(&m, m.parameter[1], true);
	} else if (strcmp(m.command, "QUIT") == 0) {
		somebody_quit(&m);
	} else if (strcmp(m.command, "NICK") == 0) {
		new_nick(&m);
	} else if (strcmp(m.command, "TOPIC") == 0) {
		set_topic(m.parameter[0], m.parameter[1]);
		w = find_window(m.parameter[0]);
		if (w)
			add(w, false, "* %s sets the topic: %s", m.from,
			    m.parameter[1]);
	} else if (strcmp(m.command, "MODE") == 0) {
		w = find_window(m.parameter[0]);
		join(rest, sizeof(rest), &m, 1);
		add(w ? w : &windows[0], false, "* %s sets mode %s", m.from,
		    rest);
	} else if (strcmp(m.command, "INVITE") == 0) {
		add(shown, true, "* %s invites you to %s", m.from,
		    m.parameter[1]);
	} else if (strcmp(m.command, "ERROR") == 0) {
		add(&windows[0], true, "* %s", m.parameter[0]);
	} else if (parse_number(m.command, &number)) {
		numeric(&m, number);
	} else {
		join(rest, sizeof(rest), &m, 0);
		add(&windows[0], false, "%s %s", m.command, rest);
	}
}

static void take_data(const char *data, long length)
{
	for (long i = 0; i < length; i++) {
		if (data[i] == '\n' || data[i] == '\r') {
			line[line_length] = '\0';
			if (line_length > 0)
				handle_line(line);
			line_length = 0;
		} else if (data[i] && line_length + 1 < sizeof(line)) {
			line[line_length++] = data[i];
		}
	}
}

/* Take all that has come, and then wait for more. */
static void receive(void)
{
	static char data[NET_DATA_MAX];
	long result = 0;

	/* Show something now and then if there is no end to it. */
	for (int i = 0; connected && i < 8; i++) {
		result = channel_receive(data, sizeof(data), 0);
		if (result <= 0)
			break;
		quiet = 0;
		take_data(data, result);
	}
	if (connected && result <= 0 && result != -E_WAIT)
		lost(result < 0 ? channel_text() : NULL);
}

/* ---- From the user ---------------------------------------------------- */

static void help(void)
{
	static const char *const lines[] = {
		"What you type goes to the channel or person whose window you see.",
		"  /JOIN #channel       /PART [reason]        /NAMES",
		"  /MSG name text       /ME does something    /TOPIC [text]",
		"  /NICK name           /WHOIS name           /AWAY [reason]",
		"  /KICK name [reason]  /INVITE name          /MODE ...",
		"  /2 or /WINDOW 2      /CLOSE                /RECONNECT",
		"  /QUIT [reason]       /RAW anything else for the server",
		"Begin with // to send a line that begins with /.",
		"In the row of windows + marks new text and !! text for you.",
	};

	for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++)
		add(shown, false, "%s", lines[i]);
}

/* The first word, and on to the next */
static char *word(char **rest)
{
	char *start = *rest;

	while (**rest && **rest != ' ')
		(*rest)++;
	while (**rest == ' ')
		*(*rest)++ = '\0';
	return start;
}

static void say_to(struct window *w, const char *to, const char *text,
		   bool action)
{
	if (!send(action ? "PRIVMSG %s :\001ACTION %s\001" : "PRIVMSG %s :%s",
		  to, text))
		return;
	if (!w)
		add(shown, false, "-> %s: %s", to, text);
	else
		add(w, false, action ? "* %s %s" : "<%s> %s", nick, text);
}

static void go_to_window(const char *text)
{
	long n;

	if (parse_number(text, &n) && n >= 1 && n <= WINDOWS &&
	    windows[n - 1].name[0])
		switch_to(&windows[n - 1]);
	else
		add(shown, true, "* There is no window %s", text);
}

static void quit(const char *reason)
{
	if (connected)
		send("QUIT :%s", *reason ? reason : "Goodbye");
	finished = true;
}

static void command(char *text)
{
	char *rest = text, *name = word(&rest), *who;
	const char *here = shown->channel ? shown->name : NULL;
	struct window *w;
	long result;

	make_upper(name);
	if (strcmp(name, "HELP") == 0) {
		help();
	} else if (strcmp(name, "QUIT") == 0) {
		quit(rest);
	} else if (strcmp(name, "JOIN") == 0 || strcmp(name, "J") == 0) {
		w = *rest ? find_window(rest) : NULL;
		if (w && w->joined)
			switch_to(w);
		else
			send(is_channel(rest) ? "JOIN %s" : "JOIN #%s", rest);
	} else if (strcmp(name, "PART") == 0 && here) {
		send("PART %s :%s", here, rest);
	} else if (strcmp(name, "MSG") == 0 || strcmp(name, "QUERY") == 0) {
		who = word(&rest);
		if (!*who) {
			add(shown, true, "* /MSG name text");
			return;
		}
		if (*rest) {
			w = find_window(who);
			if (!w && !is_channel(who)) {
				w = make_window(who);
				if (w == &windows[0])
					w = NULL;
			}
			say_to(w, who, rest, false);
		} else {
			switch_to(make_window(who));
		}
	} else if (strcmp(name, "NOTICE") == 0) {
		who = word(&rest);
		if (send("NOTICE %s :%s", who, rest))
			add(shown, false, "-> -%s- %s", who, rest);
	} else if (strcmp(name, "ME") == 0 && shown != &windows[0]) {
		say_to(shown, shown->name, rest, true);
	} else if (strcmp(name, "TOPIC") == 0 && here) {
		send(*rest ? "TOPIC %s :%s" : "TOPIC %s", here, rest);
	} else if (strcmp(name, "NAMES") == 0 && here) {
		show_names = send("NAMES %s", here);
	} else if (strcmp(name, "KICK") == 0 && here) {
		who = word(&rest);
		send("KICK %s %s :%s", here, who, rest);
	} else if (strcmp(name, "INVITE") == 0 && here) {
		send("INVITE %s %s", rest, here);
	} else if (strcmp(name, "AWAY") == 0) {
		send(*rest ? "AWAY :%s" : "AWAY", rest);
	} else if (strcmp(name, "MODE") == 0) {
		send("MODE %s", *rest ? rest : here ? here : nick);
	} else if (strcmp(name, "NICK") == 0) {
		if (!registered)	/* it may be what we are waiting for */
			format(nick, sizeof(nick), "%s", rest);
		send("NICK %s", rest);
	} else if (strcmp(name, "RAW") == 0) {
		send("%s", rest);
	} else if (strcmp(name, "WINDOW") == 0) {
		go_to_window(rest);
	} else if (name[0] >= '0' && name[0] <= '9') {
		go_to_window(name);
	} else if (strcmp(name, "CLOSE") == 0) {
		if (here && shown->joined && connected)
			send("PART %s", here);
		else
			close_window(shown);
	} else if (strcmp(name, "RECONNECT") == 0) {
		if (connected) {
			send("QUIT :Reconnecting");
			lost(NULL);
		}
		result = connect_to_server();
		add(shown, true, "* %s: %s", host,
		    result < 0 ? channel_text() : "connected");
	} else if (strcmp(name, "PART") == 0 || strcmp(name, "ME") == 0 ||
		   strcmp(name, "TOPIC") == 0 || strcmp(name, "NAMES") == 0 ||
		   strcmp(name, "KICK") == 0 || strcmp(name, "INVITE") == 0) {
		add(shown, true, "* /%s works only in a channel", name);
	} else {			/* the server may know it */
		send("%s %s", name, rest);
	}
}

static void take_input(struct screen_input *input)
{
	char typed[INPUT_WIDTH + 1], text[2 * INPUT_WIDTH + 1];
	size_t used = 0, i = 0;
	int row, column;

	input->latin = true;
	if (!screen_next(input, &row, &column, typed, sizeof(typed)))
		return;
	while (typed[i] == ' ')
		i++;
	for (; typed[i]; i++) {		/* to UTF-8 */
		unsigned char c = (unsigned char)typed[i];

		if (c >= 0x80) {
			text[used++] = (char)(0xc0 | c >> 6);
			c = (c & 0x3f) | 0x80;
		}
		text[used++] = (char)c;
	}
	while (used > 0 && text[used - 1] == ' ')
		used--;
	text[used] = '\0';
	if (used == 0)
		return;
	shown->back = 0;
	if (text[0] == '/' && text[1] != '/')
		command(text + 1);
	else if (shown == &windows[0])
		add(shown, true, "* Nobody is here. /JOIN #channel first");
	else
		say_to(shown, shown->name, text + (text[0] == '/'), false);
}

static enum refresh handle_key(struct screen_input *input)
{
	switch ((int)input->key) {
	case KEY_ENTER:
		take_input(input);
		return NEW_LINE;
	case KEY_PF(1):
		help();
		return ANSWER;
	case KEY_PF(3):
		quit("");
		return ANSWER;
	case KEY_PF(7):
		shown->back += PAGE - 1;	/* show() sets a limit */
		return ANSWER;
	case KEY_PF(8):
		shown->back -= shown->back < PAGE - 1 ? shown->back : PAGE - 1;
		return ANSWER;
	case KEY_PF(10):
		step_window(-1);
		return ANSWER;
	case KEY_PF(11):
		step_window(1);
		return ANSWER;
	case KEY_CLEAR:
		return EVERYTHING;
	default:
		return ANSWER;
	}
}

/* ---- Start ------------------------------------------------------------ */

static bool parse_parameter(const char *p)
{
	char number[8];
	size_t used = 0;

	for (; *p && *p != ' ' && *p != ':'; p++)
		if (used + 1 < sizeof(host))
			host[used++] = *p;
	host[used] = '\0';
	if (*p == ':') {
		used = 0;
		for (p++; *p && *p != ' '; p++)
			if (used + 1 < sizeof(number))
				number[used++] = *p;
		number[used] = '\0';
		if (!parse_number(number, &port))
			return false;
	}
	while (*p) {			/* a nickname and PLAIN, or either */
		char word[NICK_SIZE], small[NICK_SIZE];

		for (used = 0; *p && *p != ' '; p++)
			if (used + 1 < sizeof(word))
				word[used++] = *p;
		word[used] = '\0';
		while (*p == ' ')
			p++;
		format(small, sizeof(small), "%s", word);
		make_upper(small);
		if (strcmp(small, "PLAIN") == 0)
			encrypt = false;
		else if (!nick[0])
			format(nick, sizeof(nick), "%s", word);
		else
			return false;
	}
	if (!port)
		port = encrypt ? 6697 : 6667;	/* RFC 7194, and habit */
	if (!nick[0]) {
		session_user(nick);
		for (char *c = nick; *c; c++)
			*c = fold(*c);
	}
	for (const char *c = nick; *c; c++)
		if (!in_nick(*c))
			return false;
	return host[0];
}

static void tick(void)
{
	timer = 0;
	timer_start(&timer, TICK * 100);
	if (!connected)
		return;
	quiet++;
	if (quiet == 4)
		send("PING :%s", host);
	else if (quiet == 8)
		lost(error_text(-E_TIMEOUT));
}

int program(const char *parameter)
{
	static struct screen_input input;
	ecb_t *const events[3] = { &keyboard, &timer, channel_ecb() };
	enum refresh how = EVERYTHING;
	long result;

	if (!parse_parameter(parameter)) {
		say("Usage: IRC host[:port] [nickname] [PLAIN]");
		return 8;
	}
	format(windows[0].name, sizeof(windows[0].name), "%s", host);
	add(&windows[0], false, "Connecting to %s, port %ld", host, port);
	if (show(EVERYTHING) < 0) {
		say("IRC needs a 3270 terminal");
		return 8;
	}
	result = connect_to_server();
	if (result < 0) {
		screen_end();
		say("%s: %s", host, channel_text());
		if (encrypt)
			say("If this server has no encryption, add PLAIN. "
			    "Then anyone on the way can read along");
		return 8;
	}
	add(&windows[0], false, "Connected%s. PF1 shows the commands",
	    encrypt ? " and encrypted" : ", but not encrypted");
	timer_start(&timer, TICK * 100);
	for (;;) {
		receive();
		if (show(how) < 0)
			return 12;		/* the terminal has gone */
		how = UPDATE;
		keyboard = 0;
		result = screen_poll(&input, &keyboard);
		if (result == -E_WAIT) {
			if (!connected || !channel_pending())
				wait_any(events, connected ? 3 : 2);
			if (timer & ECB_POSTED)
				tick();
			continue;
		}
		if (result < 0)
			break;
		how = handle_key(&input);
		if (finished)
			break;
	}
	channel_close();
	screen_end();
	say("IRC: goodbye");
	return finished ? 0 : 12;
}

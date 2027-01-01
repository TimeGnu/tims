/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * COURIER user [SEND] [COLLECT] [NOW]: exchange one user's mail with the
 * internet. The service POST runs it as a job of that user, with no more
 * rights than they have, as it reads what strangers have written.
 *
 * SEND passes on the messages in user.MAIL.QUEUE by SMTP (RFC 5321, and
 * 4954 for passwords). A message there is
 *     QUEUED when NEXT when TRIES n        (seconds since 1900)
 *     TO address                           for each who has not got it
 *     WHY text                             what went wrong the last time
 *     and, after an empty record, the message itself
 *
 * COLLECT fetches messages by POP3 (RFC 1939, 2449 and 5034).
 * user.MAIL.SEEN has the unique identifiers of those that we have, so that
 * nothing comes twice and nothing gets lost, whenever we are interrupted.
 *
 * How it went is in user.MAIL.STATUS, which POST reads, too.
 */
#include <tims/channel.h>
#include <tims/encode.h>
#include <tims/mailbox.h>
#include <tims/mime.h>

#define MINUTE		60
#define HOUR		(60 * MINUTE)
#define DAY		(24 * HOUR)

#define RECIPIENTS_MAX	100		/* RFC 5321 wants no fewer */
#define MESSAGES_MAX	20000
#define NOTICES		5
#define AUTH_PAUSE	HOUR		/* after a password was refused */

enum { NOT_YET, SENT, REFUSED };	/* what became of a recipient */

static char user[9];
static struct mail_account account;
static struct mail_options options;
static bool now;			/* do not wait until it is time */

static char sent_status[200], collected_status[200];
static char old_sent[200], old_collected[200];
static char notices[NOTICES][120];
static int notice_count, more_notices;
static long pause_collecting;		/* seconds */

static char answer[600];		/* the last reply, for messages */
static char scratch[RECORD_MAX + 2];

static unsigned long seconds(void)
{
	return clock_now() / CLOCK_SECOND;
}

static void __attribute__((format(printf, 1, 2))) notice(const char *text, ...)
{
	char raw[300], clean[300];
	va_list args;

	if (notice_count == NOTICES) {
		more_notices++;
		return;
	}
	va_start(args, text);
	format_list(raw, sizeof(raw), text, args);
	va_end(args);
	if (latin_from_utf8(clean, sizeof(clean), raw) > 78)
		format(clean + 75, 4, "...");
	utf8_from_latin(notices[notice_count++], sizeof(notices[0]), clean);
}

/* ---- The connection --------------------------------------------------- */

static bool open;
static char input[NET_DATA_MAX], pending[NET_DATA_MAX];
static long in_at, in_length;
static bool in_cr;			/* seen, but not passed on yet */
static size_t pending_length;

static void disconnect(void)
{
	open = false;
	channel_close();
}

static long fill(unsigned long limit)
{
	if (in_at < in_length)
		return 0;
	if (!open)
		return -E_CLOSED;
	in_at = 0;
	in_length = channel_receive(input, sizeof(input), limit);
	if (in_length <= 0) {
		long result = in_length < 0 ? in_length : -E_CLOSED;

		in_length = 0;
		disconnect();
		return result;
	}
	return 0;
}

static long flush(unsigned long limit)
{
	size_t length = pending_length;
	long result;

	pending_length = 0;
	if (length == 0)
		return 0;
	if (!open)
		return -E_CLOSED;
	result = channel_send(pending, length, limit);
	if (result < 0)
		disconnect();
	return result;
}

static long write(const char *data, size_t length, unsigned long limit)
{
	long result = 0;

	while (length > 0 && result >= 0) {
		size_t part = sizeof(pending) - pending_length;

		if (part > length)
			part = length;
		memcpy(pending + pending_length, data, part);
		pending_length += part;
		data += part;
		length -= part;
		if (pending_length == sizeof(pending))
			result = flush(limit);
	}
	return result;
}

/*
 * Read a line, up to CR LF: neither protocol ends a line any other way.
 * One that does not fit comes in pieces; whole tells if this is the last.
 */
static long read_piece(char *to, size_t size, bool *whole, unsigned long limit)
{
	size_t used = 0;

	*whole = false;
	while (used + 2 < size) {
		long result = fill(limit);
		char c;

		if (result < 0) {
			return result;
		}
		c = input[in_at++];
		if (c == '\n' && in_cr) {
			in_cr = false;
			*whole = true;
			break;
		}
		if (in_cr)
			to[used++] = '\r';
		in_cr = c == '\r';
		if (!in_cr)
			to[used++] = c;
	}
	to[used] = '\0';
	return (long)used;
}

/* Read a line of a reply. What is too long for anyone is left out. */
static long read_reply_line(char *to, size_t size, unsigned long limit)
{
	static char rest[1000];
	bool whole;
	long length = read_piece(to, size, &whole, limit);

	while (length >= 0 && !whole) {
		long more = read_piece(rest, sizeof(rest), &whole, limit);

		if (more < 0)
			return more;
	}
	return length;
}

#define WAIT_CONNECT	60

/* What the protocol or the user wants, and for how long what we had lasts */
static long connect(const char *host, long port, bool secure)
{
	long result = channel_open(host, (int)port, secure, WAIT_CONNECT);

	in_at = in_length = 0;
	in_cr = false;
	pending_length = 0;
	open = result >= 0;
	if (result < 0)
		format(answer, sizeof(answer), "%s", channel_text());
	return result;
}

/*
 * After STARTTLS or STLS. What has come before, but has not been read, could
 * be from anyone: RFC 3207, 6.
 */
static long encrypt(const char *host)
{
	long result = -E_SECURE;

	if (in_at < in_length) {
		disconnect();
		format(answer, sizeof(answer), "%s said something before the "
		       "encryption began", host);
		return result;
	}
	result = channel_secure(host, WAIT_CONNECT);
	if (result < 0) {
		open = false;
		format(answer, sizeof(answer), "%s", channel_text());
	}
	return result;
}

/* May we go on with this connection, or have we been told not to? */
static bool safe_enough(const char *host)
{
	if (channel_is_secure() || !account.encrypt)
		return true;
	format(answer, sizeof(answer), "%s offers no encryption, and MAIL "
	       "SETUP says that it must", host);
	return false;
}

/* For people: with which version */
static const char *how_secure(void)
{
	static char version[12];
	size_t n = 0;

	if (!channel_is_secure())
		return "NOT encrypted";
	while (n < 11 && channel_text()[n] && channel_text()[n] != ',')
		n++;
	format(version, n + 1, "%s", channel_text());
	return version;
}

static long __attribute__((format(printf, 2, 3)))
command(unsigned long limit, const char *text, ...)
{
	char line[1000];
	va_list args;
	size_t length;
	long result;

	va_start(args, text);
	length = format_list(line, sizeof(line) - 2, text, args);
	va_end(args);
	for (size_t i = 0; i < length; i++)	/* one command, not two */
		if (line[i] == '\r' || line[i] == '\n')
			return -E_ARGUMENT;
	memcpy(line + length, "\r\n", 2);
	result = write(line, length + 2, limit);
	memset(line, 0, sizeof(line));
	return result < 0 ? result : flush(limit);
}

/* ---- SMTP ------------------------------------------------------------- */

/* RFC 5321, 4.5.3.2 */
#define WAIT_GREETING	(5 * MINUTE)
#define WAIT_COMMAND	(5 * MINUTE)
#define WAIT_DATA	(2 * MINUTE)
#define WAIT_BLOCK	(3 * MINUTE)
#define WAIT_END	(10 * MINUTE)
#define WAIT_QUIT	30		/* it is of no consequence */

static struct {
	bool size, starttls, cram_md5, plain, login;
	unsigned long largest;		/* 0 if it does not say */
} server;

/* Is a word in a list with blanks between? */
static bool has_word(const char *list, const char *word)
{
	while (*list) {
		size_t i = 0;

		while (*list == ' ' || *list == '=')
			list++;
		while (word[i] && upper(list[i]) == word[i])
			i++;
		if (!word[i] && (!list[i] || list[i] == ' '))
			return true;
		while (*list && *list != ' ')
			list++;
	}
	return false;
}

static const char *after(const char *line, const char *word)
{
	for (; *word; word++, line++)
		if (upper(*line) != *word)
			return NULL;
	return *line == ' ' || *line == '=' || !*line ? line : NULL;
}

static void extension(const char *line)
{
	const char *rest;
	long n;

	if ((rest = after(line, "SIZE"))) {
		server.size = true;
		while (*rest == ' ')
			rest++;
		server.largest = parse_number(rest, &n) ? (unsigned long)n : 0;
	} else if (after(line, "STARTTLS")) {
		server.starttls = true;
	} else if ((rest = after(line, "AUTH"))) {
		server.cram_md5 |= has_word(rest, "CRAM-MD5");
		server.plain |= has_word(rest, "PLAIN");
		server.login |= has_word(rest, "LOGIN");
	}
}

/*
 * Read a reply. All of its lines have the same code, and all but the last
 * have "-" after it. Returns the code or an error; the text is in answer.
 */
static long read_reply(unsigned long limit, bool extensions)
{
	char line[600];
	long code = 0;

	for (int i = 0; i < 1000; i++) {
		long result = read_reply_line(line, sizeof(line), limit);
		long this;

		if (result < 0) {
			format(answer, sizeof(answer), "%s",
			       error_text(result));
			return result;
		}
		if (result < 3 || line[0] < '0' || line[0] > '9' ||
		    line[1] < '0' || line[1] > '9' || line[2] < '0' ||
		    line[2] > '9' || (line[3] && line[3] != ' ' &&
				      line[3] != '-'))
			break;
		this = (line[0] - '0') * 100 + (line[1] - '0') * 10 +
		       line[2] - '0';
		if (code && this != code)
			break;
		code = this;
		if (extensions && i > 0 && result > 4)
			extension(line + 4);
		if (line[3] != '-') {
			latin_from_utf8(answer, sizeof(answer), line);
			return code;
		}
	}
	format(answer, sizeof(answer), "the answer makes no sense: %s", line);
	answer[120] = '\0';
	disconnect();
	return -E_IO;
}

/* Only the first digit counts: programs must not rely on the others. */
static int kind(long code)
{
	return code < 0 ? 4 : code < 200 || code > 599 ? 4 :
	       (int)(code / 100);
}

/* Prove who we are. True unless the server refuses us. */
static bool smtp_authenticate(void)
{
	char text[700], encoded[1000];
	uint8_t digest[MD5_SIZE];
	char hex[MD5_TEXT];
	size_t length;
	long code;

	/* If it still wants one, it will say so. */
	if (!account.password[0] ||
	    !(server.cram_md5 || server.plain || server.login))
		return true;
	/*
	 * Nobody reads along if it is encrypted, and then PLAIN works with
	 * more servers, as it does not need them to know the password.
	 */
	if (server.cram_md5 && !(channel_is_secure() &&
				 (server.plain || server.login))) {
		if (command(WAIT_COMMAND, "AUTH CRAM-MD5") < 0)
			return false;
		code = read_reply(WAIT_COMMAND, false);
		if (code != 334)
			goto refused;
		length = base64_decode(text, answer + 4, strlen(answer + 4));
		if (length == 0) {	/* we must call it off */
			command(WAIT_COMMAND, "*");
			read_reply(WAIT_COMMAND, false);
			return false;
		}
		hmac_md5(account.password, strlen(account.password), text,
			 length, digest);
		md5_text(digest, hex);
		length = format(text, sizeof(text), "%s %s", account.user,
				hex);
		base64_encode(encoded, text, length);
		if (command(WAIT_COMMAND, "%s", encoded) < 0)
			return false;
		code = read_reply(WAIT_COMMAND, false);
		if (kind(code) == 2)
			return true;
		goto refused;
	}
	if (!account.clear && !channel_is_secure()) {
		format(answer, sizeof(answer), "the server wants the password "
		       "unencrypted, which MAIL SETUP does not allow");
		return false;
	}
	if (server.plain) {		/* RFC 4616: NUL user NUL password */
		length = strlen(account.user) + 1;
		text[0] = '\0';
		memcpy(text + 1, account.user, length);
		memcpy(text + 1 + length, account.password,
		       strlen(account.password));
		base64_encode(encoded, text,
			      1 + length + strlen(account.password));
		code = command(WAIT_COMMAND, "AUTH PLAIN %s", encoded);
	} else {			/* LOGIN: older, and nowhere defined */
		code = command(WAIT_COMMAND, "AUTH LOGIN");
		if (code >= 0)
			code = read_reply(WAIT_COMMAND, false);
		if (code != 334)
			goto refused;
		base64_encode(encoded, account.user, strlen(account.user));
		command(WAIT_COMMAND, "%s", encoded);
		code = read_reply(WAIT_COMMAND, false);
		if (code != 334)
			goto refused;
		base64_encode(encoded, account.password,
			      strlen(account.password));
		code = command(WAIT_COMMAND, "%s", encoded);
	}
	memset(text, 0, sizeof(text));
	memset(encoded, 0, sizeof(encoded));
	if (code >= 0)
		code = read_reply(WAIT_COMMAND, false);
	if (kind(code) == 2)
		return true;
refused:
	format(text, sizeof(text), "%s", answer);
	format(answer, sizeof(answer), "%s does not accept the password: %s",
	       account.smtp, text);
	return false;
}

/* Say who this system is: our name, or else our address in brackets. */
static void our_name(char *to, size_t size)
{
	char line[200];
	long length;
	int d;

	format(to, size, "[127.0.0.1]");
	if (options.host[0]) {
		format(to, size, "%s", options.host);
		return;
	}
	d = dataset_open("SYSTEM.NETWORK", OPEN_INPUT, 0, 0);
	if (d < 0)
		return;
	while ((length = get_record(d, line, sizeof(line) - 1)) >= 0) {
		const char *v;
		size_t n;

		line[length < 199 ? length : 199] = '\0';
		v = after(line, "ADDRESS");
		if (!v)
			continue;
		while (*v == ' ')
			v++;
		for (n = 0; (v[n] >= '0' && v[n] <= '9') || v[n] == '.'; n++)
			;
		line[v - line + (long)n] = '\0';
		format(to, size, "[%s]", v);
	}
	dataset_close(d, false);
}

static long say_hello(void)
{
	char name[130];
	long code;

	memset(&server, 0, sizeof(server));
	our_name(name, sizeof(name));
	if (command(WAIT_COMMAND, "EHLO %s", name) < 0)
		return -E_CLOSED;
	code = read_reply(WAIT_COMMAND, true);
	if (kind(code) == 5) {		/* it does not know EHLO */
		if (command(WAIT_COMMAND, "HELO %s", name) < 0)
			return -E_CLOSED;
		code = read_reply(WAIT_COMMAND, false);
	}
	return code;
}

/* Connect and say hello. True when we may send messages. */
static bool smtp_begin(void)
{
	/* RFC 8314: on port 465 encryption comes first. */
	if (connect(account.smtp, account.smtp_port,
		    account.smtp_port == 465) < 0)
		return false;
	if (kind(read_reply(WAIT_GREETING, false)) != 2)
		return false;
	if (kind(say_hello()) != 2)
		return false;
	if (!channel_is_secure() && server.starttls) {
		if (command(WAIT_COMMAND, "STARTTLS") < 0)
			return false;
		if (read_reply(WAIT_COMMAND, false) == 220) {
			/* Forget all that it said: RFC 3207, 4.2. */
			if (encrypt(account.smtp) < 0 ||
			    kind(say_hello()) != 2)
				return false;
		}
	}
	return open && safe_enough(account.smtp) && smtp_authenticate();
}

static void smtp_end(void)
{
	if (open && command(WAIT_QUIT, "QUIT") >= 0)
		read_reply(WAIT_QUIT, false);
	disconnect();
}

/* ---- One message ------------------------------------------------------ */

static struct {
	char name[FULL_NAME_SIZE];
	unsigned long queued, next;
	long tries;
	char why[200];
	int count;
	char to[RECIPIENTS_MAX][256];
	int state[RECIPIENTS_MAX];
	char reason[RECIPIENTS_MAX][160];
	unsigned long size;		/* as sent */
	char subject[60];
} m;

static const char *word_number(const char *p, unsigned long *value)
{
	while (*p && (*p < '0' || *p > '9'))
		p++;
	for (*value = 0; *p >= '0' && *p <= '9'; p++)
		*value = *value * 10 + (unsigned long)(*p - '0');
	return p;
}

/* Read what comes before the message. Leaves the dataset open there. */
static int open_message(const char *name)
{
	unsigned long tries = 0;
	long length;
	int d = dataset_open(name, OPEN_INPUT, 0, 0);

	memset(&m, 0, sizeof(m));
	format(m.name, sizeof(m.name), "%s", name);
	if (d < 0)
		return d;
	while ((length = get_record(d, scratch, sizeof(scratch) - 1)) > 0) {
		scratch[length] = '\0';
		if (memcmp(scratch, "QUEUED ", 7) == 0) {
			word_number(word_number(word_number(scratch,
				&m.queued), &m.next), &tries);
			m.tries = (long)tries;
		} else if (memcmp(scratch, "TO ", 3) == 0 &&
			   m.count < RECIPIENTS_MAX &&
			   address_valid(scratch + 3)) {
			format(m.to[m.count++], sizeof(m.to[0]), "%s",
			       scratch + 3);
		} else if (memcmp(scratch, "WHY ", 4) == 0) {
			format(m.why, sizeof(m.why), "%s", scratch + 4);
		}
	}
	return d;
}

/* How long is it, and what is it about? */
static void measure(int d)
{
	bool headers = true;
	long length;

	m.size = 0;
	while ((length = get_record(d, scratch, sizeof(scratch) - 1)) >= 0) {
		scratch[length] = '\0';
		m.size += (unsigned long)length + 2;
		headers = headers && length > 0;
		if (headers && mail_header(scratch, "Subject"))
			header_decode(m.subject, sizeof(m.subject),
				      mail_header(scratch, "Subject"));
	}
}

static long send_text(int d)
{
	long length, result = 0;

	while ((length = get_record(d, scratch, sizeof(scratch) - 2)) >= 0 &&
	       result >= 0) {
		/* A period of ours must not look like the end: 4.5.2. */
		if (length > 0 && scratch[0] == '.')
			result = write(".", 1, WAIT_BLOCK);
		memcpy(scratch + length, "\r\n", 2);
		if (result >= 0)
			result = write(scratch, (size_t)length + 2,
				       WAIT_BLOCK);
	}
	if (result >= 0 && length != -E_END)
		result = length;	/* the disk, not the network */
	if (result >= 0)
		result = write(".\r\n", 3, WAIT_BLOCK);
	return result < 0 ? result : flush(WAIT_BLOCK);
}

static void settle(int i, int state)
{
	m.state[i] = state;
	format(m.reason[i], sizeof(m.reason[i]), "%s", answer);
}

/*
 * One transaction, for all who still have to get it. Returns true if it is
 * worth another one at once, as the server wants fewer at a time.
 */
static bool transaction(void)
{
	static bool accepted[RECIPIENTS_MAX];
	int count = 0, d;
	bool too_many = false;
	long code, result;

	memset(accepted, 0, sizeof(accepted));
	if (server.size)
		result = command(WAIT_COMMAND, "MAIL FROM:<%s> SIZE=%lu",
				 account.address, m.size);
	else
		result = command(WAIT_COMMAND, "MAIL FROM:<%s>",
				 account.address);
	code = result < 0 ? result : read_reply(WAIT_COMMAND, false);
	if (kind(code) != 2) {
		/*
		 * 530 and the like are about us, not about the message: it
		 * can go when that has been put right.
		 */
		bool ours = code == 530 || code == 534 || code == 535 ||
			    code == 538 || code == 550;

		for (int i = 0; i < m.count; i++)
			if (m.state[i] == NOT_YET)
				settle(i, kind(code) == 5 && !ours ? REFUSED
								   : NOT_YET);
		if (code == 421)
			disconnect();
		return false;
	}
	for (int i = 0; i < m.count && open; i++) {
		if (m.state[i] != NOT_YET || too_many)
			continue;
		result = command(WAIT_COMMAND, "RCPT TO:<%s>", m.to[i]);
		code = result < 0 ? result : read_reply(WAIT_COMMAND, false);
		if (kind(code) == 2) {
			accepted[i] = true;
			count++;
			continue;
		}
		if (code == 421)
			disconnect();
		/* 4.5.3.1.10: too many at a time. 552 then means the same. */
		if (count > 0 && (code == 452 || code == 552)) {
			too_many = true;
			settle(i, NOT_YET);
			continue;
		}
		settle(i, kind(code) == 5 && code != 552 ? REFUSED : NOT_YET);
	}
	if (count == 0 || !open) {
		if (!open)
			for (int i = 0; i < m.count; i++)
				if (accepted[i])
					settle(i, NOT_YET);
		return false;
	}
	result = command(WAIT_DATA, "DATA");
	code = result < 0 ? result : read_reply(WAIT_DATA, false);
	if (code == 354) {
		d = dataset_open(m.name, OPEN_INPUT, 0, 0);
		result = d;
		while (d >= 0 && get_record(d, scratch, sizeof(scratch)) > 0)
			;		/* to the message itself */
		if (d >= 0) {
			result = send_text(d);
			dataset_close(d, false);
		}
		if (result < 0) {
			/* It must not take half a message for all of it. */
			format(answer, sizeof(answer), "%s",
			       error_text(result));
			disconnect();
			code = result;
		} else {
			code = read_reply(WAIT_END, false);
		}
	} else if (kind(code) != 4 && kind(code) != 5) {
		disconnect();		/* it makes no sense */
		code = -E_IO;
	}
	for (int i = 0; i < m.count; i++)
		if (accepted[i])
			settle(i, kind(code) == 2 ? SENT :
			       kind(code) == 5 ? REFUSED : NOT_YET);
	if (code == 421)
		disconnect();
	return too_many && kind(code) == 2;
}

/* Keep those who have not got it yet, and when to try again. */
static long requeue(unsigned long next)
{
	char line[400];
	size_t length;
	long result, n;
	bool headers = true;
	const char *why = "";
	int from = dataset_open(m.name, OPEN_INPUT, 0, 0), to;

	if (from < 0)
		return from;
	format(line, sizeof(line), "%s.MAIL.QUEUE(T%05ld)", user,
	       mail_queue_number(m.name));
	to = dataset_open(line, OPEN_OUTPUT, FORMAT_VARIABLE, 0);
	if (to < 0) {
		dataset_close(from, false);
		return to;
	}
	length = format(scratch, sizeof(scratch),
			"QUEUED %lu NEXT %lu TRIES %ld", m.queued, next,
			m.tries + 1);
	result = put_record(to, scratch, length);
	for (int i = 0; i < m.count && result >= 0; i++) {
		if (m.state[i] != NOT_YET)
			continue;
		if (m.reason[i][0])
			why = m.reason[i];
		length = format(scratch, sizeof(scratch), "TO %s", m.to[i]);
		result = put_record(to, scratch, length);
	}
	if (result >= 0) {
		length = format(scratch, sizeof(scratch), "WHY %s",
				why[0] ? why : answer);
		result = put_record(to, scratch, length);
	}
	while (result >= 0 &&
	       (n = get_record(from, scratch, sizeof(scratch))) >= 0) {
		if (headers && n > 0)
			continue;
		headers = false;
		result = put_record(to, scratch, (size_t)n);
	}
	dataset_close(from, false);
	if (result < 0) {
		dataset_close(to, false);
		return result;
	}
	result = dataset_close(to, true);
	/*
	 * From here on the new one counts, even if we are stopped before it
	 * gets its name: see adopt_orphans().
	 */
	if (result >= 0)
		result = dataset_delete(m.name);
	if (result >= 0)
		result = dataset_rename(line, m.name);
	return result;
}

/* Tell the sender, in their mailbox, who will not get the message. */
static long report(bool gave_up)
{
	char name[FULL_NAME_SIZE], date[20];
	long result = 0, n;
	int from, to;

	mailbox_draft_name(user, 'R', name);
	to = dataset_open(name, OPEN_OUTPUT, FORMAT_VARIABLE, 0);
	if (to < 0)
		return to;
	format_time(date, clock_now());
#define LINE(...) do {							\
		if (result >= 0)					\
			result = put_record(to, scratch, format(scratch, \
				sizeof(scratch), __VA_ARGS__));		\
	} while (0)
	LINE("From: POST");
	LINE("To: %s", user);
	LINE("Subject: Not delivered: %s", m.subject);
	if (result >= 0)
		result = put_record(to, "", 0);
	LINE("%s UTC", date);
	LINE(" ");
	LINE(gave_up ? "We have tried for days, and give up. These did not "
	     "get your message:" : "These did not get your message:");
	for (int i = 0; i < m.count; i++) {
		if (m.state[i] == SENT || (!gave_up && m.state[i] != REFUSED))
			continue;
		LINE(" ");
		LINE("  %s", m.to[i]);
		LINE("  %s", m.reason[i][0] ? m.reason[i] : answer);
	}
	LINE(" ");
	LINE("This is the message:");
	LINE(" ");
#undef LINE
	from = dataset_open(m.name, OPEN_INPUT, 0, 0);
	if (from < 0 && result >= 0)
		result = from;
	while (result >= 0 && get_record(from, scratch, sizeof(scratch)) > 0)
		;
	while (result >= 0 &&
	       (n = get_record(from, scratch, sizeof(scratch))) >= 0)
		result = put_record(to, scratch, (size_t)n);
	if (from >= 0)
		dataset_close(from, false);
	if (result < 0) {
		dataset_close(to, false);
		return result;
	}
	result = dataset_close(to, true);
	if (result >= 0)
		result = mailbox_store(user, 'R');
	if (result >= 0)
		notice("Mail not delivered: %s", m.subject);
	return result;
}

/* RFC 5321, 4.5.4.1: two attempts within the first hour, then fewer */
static unsigned long next_attempt(void)
{
	unsigned long wait = (unsigned long)options.retry * MINUTE;

	return seconds() + (m.tries < 2 ? wait : 4 * wait);
}

/* Returns how many got it. */
static int finish_message(void)
{
	int sent = 0, waiting = 0, refused = 0;
	bool give_up = seconds() >=
		       m.queued + (unsigned long)options.give_up * DAY;
	long result = 0;

	for (int i = 0; i < m.count; i++) {
		sent += m.state[i] == SENT;
		refused += m.state[i] == REFUSED;
		waiting += m.state[i] == NOT_YET;
	}
	/*
	 * The report comes first: it is better to get that twice than not to
	 * know.
	 */
	if (refused > 0 || (waiting > 0 && give_up))
		result = report(give_up);
	if (result < 0)			/* then they must not be forgotten */
		for (int i = 0; i < m.count; i++)
			if (m.state[i] == REFUSED)
				m.state[i] = NOT_YET;
	if (result >= 0 && (waiting == 0 || give_up)) {
		dataset_delete(m.name);
		for (int i = 0; i < m.count; i++)	/* it is over */
			if (m.state[i] == NOT_YET)
				m.state[i] = REFUSED;
	} else {
		requeue(next_attempt());
	}
	return sent;
}

/*
 * What requeue() has finished but not named is newer than what has the
 * name, which may still list people who have got the message.
 */
static void adopt_orphans(void)
{
	char name[FULL_NAME_SIZE] = "", right[FULL_NAME_SIZE];
	struct dataset_info info;

	while (mail_queue_next(user, 'T', name, &info)) {
		format(right, sizeof(right), "%s.MAIL.QUEUE(Q%05ld)", user,
		       mail_queue_number(name));
		dataset_delete(right);
		dataset_rename(name, right);
	}
}

static void send_queue(void)
{
	static char trouble[sizeof(answer)], how[16] = "";
	char name[FULL_NAME_SIZE] = "";
	struct dataset_info info;
	int sent = 0, waiting = 0;
	bool tried = false, ready = false;
	char time[20];

	adopt_orphans();
	while (mail_queue_next(user, 'Q', name, &info)) {
		int d;

		d = open_message(name);
		if (d < 0)
			continue;
		measure(d);
		dataset_close(d, false);
		if (m.count == 0) {	/* spoiled by the user */
			dataset_delete(name);
			continue;
		}
		if (!now && m.next > seconds()) {
			waiting++;
			continue;
		}
		/* If the connection breaks, one more try for the others. */
		if (!tried || (ready && !open)) {
			tried = true;
			ready = smtp_begin();
			if (!ready) {
				static char reason[sizeof(answer)];

				format(reason, sizeof(reason), "%s", answer);
				smtp_end();
				format(answer, sizeof(answer), "%s", reason);
			}
		}
		if (ready && open) {
			format(how, sizeof(how), "%s", how_secure());
			if (server.largest && m.size > server.largest) {
				format(answer, sizeof(answer), "The message "
				       "has %lu bytes, and %s takes only %lu",
				       m.size, account.smtp, server.largest);
				for (int i = 0; i < m.count; i++)
					settle(i, REFUSED);
			} else {
				while (transaction())
					;
				if (open) {
					command(WAIT_COMMAND, "RSET");
					read_reply(WAIT_COMMAND, false);
				}
			}
		}
		sent += finish_message();
		for (int i = 0; i < m.count; i++)
			if (m.state[i] == NOT_YET) {
				waiting++;
				format(trouble, sizeof(trouble), "%s",
				       m.reason[i][0] ? m.reason[i] : answer);
				break;
			}
	}
	smtp_end();
	if (!tried)
		return;
	format_time(time, clock_now());
	time[16] = '\0';
	if (trouble[0])
		format(sent_status, sizeof(sent_status),
		       "%s  %d waiting: %s", time, waiting, trouble);
	else
		format(sent_status, sizeof(sent_status), "%s  OK, %s", time, how);
	if (trouble[0] && (!old_sent[17] || memcmp(old_sent + 18,
			"OK", 2) == 0))
		notice("Mail waits to be sent: %s", trouble);
}

/* ---- POP3 ------------------------------------------------------------- */

#define WAIT_POP3	(5 * MINUTE)

struct uid {
	char text[71];
	bool seen;			/* we have it */
	unsigned long size;
};

static struct uid *uids;		/* of messages 1 to message_count */
static long message_count;
static int *table;			/* of uids, by hash */
static long table_size;
static bool has_uids;

static struct {
	bool cram_md5, stls;
} can;

/* True if the answer is +OK. Otherwise it is the reason. */
static bool pop3_reply(void)
{
	long result = read_reply_line(answer, sizeof(answer), WAIT_POP3);

	if (result < 0) {
		format(answer, sizeof(answer), "%s", error_text(result));
		return false;
	}
	if (memcmp(answer, "+OK", 3) == 0)
		return true;
	if (memcmp(answer, "-ERR", 4) != 0) {
		answer[100] = '\0';
		disconnect();
	}
	return false;
}

static bool __attribute__((format(printf, 1, 2)))
pop3(const char *text, ...)
{
	char line[300];
	va_list args;
	long result;

	va_start(args, text);
	format_list(line, sizeof(line), text, args);
	va_end(args);
	result = command(WAIT_POP3, "%s", line);
	memset(line, 0, sizeof(line));
	if (result < 0) {
		format(answer, sizeof(answer), "%s", error_text(result));
		return false;
	}
	return pop3_reply();
}

/* A line of a list. False at its end, or if the connection breaks. */
static bool list_line(char *line, size_t size)
{
	long length = read_reply_line(line, size, WAIT_POP3);

	if (length < 0) {
		format(answer, sizeof(answer), "%s", error_text(length));
		return false;
	}
	return !(line[0] == '.' && !line[1]);
}

/* RFC 2449. Servers without it say -ERR, which does no harm. */
static void ask_capabilities(void)
{
	char line[600];

	memset(&can, 0, sizeof(can));
	if (!pop3("CAPA"))
		return;
	while (list_line(line, sizeof(line))) {
		const char *rest;
		long n;

		can.stls |= after(line, "STLS") != NULL;
		if ((rest = after(line, "SASL")))
			can.cram_md5 = has_word(rest, "CRAM-MD5");
		if ((rest = after(line, "LOGIN-DELAY"))) {
			char number[12];
			size_t used = 0;

			while (*rest == ' ')
				rest++;
			for (; *rest && *rest != ' ' && used < 11; rest++)
				number[used++] = *rest;
			number[used] = '\0';
			if (parse_number(number, &n) && n < DAY)
				pause_collecting = n;
		}
	}
}

/*
 * The time stamp in the greeting, from "<" to ">". It has to be a proper
 * msg-id: others can be chosen so that the digest betrays the password.
 */
static bool find_stamp(char *stamp, size_t size)
{
	const char *p = answer;
	size_t used = 0;
	bool at = false;

	while (*p && *p != '<')
		p++;
	if (!*p)
		return false;
	for (; *p && used + 1 < size; p++) {
		if (*p <= ' ' || *p > '~' || (*p == '<' && used > 0))
			return false;
		at = at || *p == '@';
		stamp[used++] = *p;
		if (*p == '>') {
			stamp[used] = '\0';
			return at;
		}
	}
	return false;
}

/* Is it something else that the password? RFC 2449 and 3206 */
static bool is_other_trouble(void)
{
	const char *p = answer + 4;

	while (*p == ' ')
		p++;
	return !open || after(p, "[IN-USE]") || after(p, "[LOGIN-DELAY]") ||
	       memcmp(p, "[SYS/", 5) == 0 || memcmp(p, "[sys/", 5) == 0;
}

/* Use the best way that the server knows. */
static bool pop3_authenticate(const char *stamp)
{
	char text[700], encoded[1000], hex[MD5_TEXT];
	uint8_t digest[MD5_SIZE];
	struct md5 md5;
	size_t length;

	/* As for SMTP: if nobody reads along, the simplest way is best. */
	if (channel_is_secure()) {
		if (pop3("USER %s", account.user) &&
		    pop3("PASS %s", account.password))
			return true;
		if (is_other_trouble())
			return false;
	}
	if (stamp[0]) {			/* RFC 1939, 7: APOP */
		md5_begin(&md5);
		md5_add(&md5, stamp, strlen(stamp));
		md5_add(&md5, account.password, strlen(account.password));
		md5_end(&md5, digest);
		md5_text(digest, hex);
		if (pop3("APOP %s %s", account.user, hex))
			return true;
		if (is_other_trouble())
			return false;
	}
	if (can.cram_md5) {		/* RFC 5034 */
		if (command(WAIT_POP3, "AUTH CRAM-MD5") < 0 ||
		    read_reply_line(answer, sizeof(answer), WAIT_POP3) < 0)
			return false;
		if (answer[0] == '+' && answer[1] == ' ') {
			length = base64_decode(text, answer + 2,
					       strlen(answer + 2));
			hmac_md5(account.password, strlen(account.password),
				 text, length, digest);
			md5_text(digest, hex);
			length = format(text, sizeof(text), "%s %s",
					account.user, hex);
			base64_encode(encoded, text, length);
			if (command(WAIT_POP3, "%s", encoded) < 0)
				return false;
			if (pop3_reply())
				return true;
		}
		if (is_other_trouble())
			return false;
	}
	if (channel_is_secure())
		return false;		/* we have tried that */
	if (!account.clear) {
		if (!stamp[0] && !can.cram_md5)
			format(answer, sizeof(answer), "the server wants the "
			       "password unencrypted, which MAIL SETUP does "
			       "not allow");
		return false;
	}
	return pop3("USER %s", account.user) &&
	       pop3("PASS %s", account.password);
}

static unsigned long hash(const char *text)
{
	unsigned long h = 5381;

	while (*text)
		h = h * 33 + (unsigned char)*text++;
	return h;
}

/* The place in the table where an identifier is, or would be */
static int *find_uid(const char *text)
{
	unsigned long at = hash(text) % (unsigned long)table_size;

	while (table[at] && strcmp(uids[table[at]].text, text) != 0)
		at = (at + 1) % (unsigned long)table_size;
	return &table[at];
}

static bool valid_uid(const char *text)
{
	size_t length = strlen(text);

	for (size_t i = 0; i < length; i++)
		if (text[i] < 0x21 || text[i] > 0x7e)
			return false;
	return length >= 1 && length <= 70;
}

/*
 * We have a message with this identifier. Some servers give the same one to
 * several messages, which may well be different. So an identifier is in
 * user.MAIL.SEEN as often as we have got such a message, and here we mark
 * one for each, and fetch the others.
 */
static void have_seen(const char *uid)
{
	long i = *find_uid(uid);

	if (!i)
		return;
	for (; i <= message_count; i++)
		if (!uids[i].seen && strcmp(uids[i].text, uid) == 0) {
			uids[i].seen = true;
			return;
		}
}

/* Identifiers mean nothing to another server, or for another user of it. */
static size_t whose_uids(char *line, size_t size)
{
	return format(line, size, "FROM %s:%ld %s", account.pop3,
		      account.pop3_port, account.user);
}

/* Learn the size and identifier of every message, and which we have. */
static bool pop3_lists(void)
{
	char line[600], whose[300], name[FULL_NAME_SIZE];
	unsigned long n, size;
	long length;
	int d;

	table_size = 2 * message_count + 1;
	uids = getmain((size_t)(message_count + 1) * sizeof(*uids));
	table = getmain((size_t)table_size * sizeof(*table));
	if (!uids || !table) {
		format(answer, sizeof(answer), "%s", error_text(-E_LIMIT));
		return false;
	}
	memset(uids, 0, (size_t)(message_count + 1) * sizeof(*uids));
	memset(table, 0, (size_t)table_size * sizeof(*table));
	if (!pop3("LIST"))
		return false;
	while (list_line(line, sizeof(line))) {
		word_number(word_number(line, &n), &size);
		if (n >= 1 && n <= (unsigned long)message_count)
			uids[n].size = size;
	}
	if (!open)
		return false;
	has_uids = pop3("UIDL");
	while (has_uids && list_line(line, sizeof(line))) {
		const char *p = word_number(line, &n);

		while (*p == ' ')
			p++;
		if (n < 1 || n > (unsigned long)message_count ||
		    !valid_uid(p))
			continue;
		format(uids[n].text, sizeof(uids[n].text), "%s", p);
		if (!*find_uid(p))
			*find_uid(p) = (int)n;
	}
	if (!open)
		return false;
	if (!has_uids)
		return true;
	format(name, sizeof(name), "%s.MAIL.SEEN", user);
	d = dataset_open(name, OPEN_INPUT, 0, 0);
	if (d < 0)
		return true;
	whose_uids(whose, sizeof(whose));
	length = get_record(d, line, sizeof(line) - 1);
	line[length < 0 ? 0 : length < 599 ? length : 599] = '\0';
	while (strcmp(line, whose) == 0 || whose[0] == '\0') {
		whose[0] = '\0';
		length = get_record(d, line, sizeof(line) - 1);
		if (length < 0)
			break;
		line[length < 71 ? length : 71] = '\0';
		if (line[0])
			have_seen(line);
	}
	dataset_close(d, false);
	return true;
}

/* Only those still on the server matter, so this does not grow for ever. */
static long save_seen(void)
{
	char name[FULL_NAME_SIZE];
	char whose[300];
	long result;
	int d;

	if (!has_uids)
		return 0;
	format(name, sizeof(name), "%s.MAIL.SEEN", user);
	d = dataset_open(name, OPEN_OUTPUT, FORMAT_VARIABLE, 0);
	if (d < 0)
		return d;
	result = put_record(d, whose, whose_uids(whose, sizeof(whose)));
	for (long i = 1; i <= message_count && result >= 0; i++)
		if (uids[i].seen)
			result = put_record(d, uids[i].text,
					    strlen(uids[i].text));
	if (result < 0) {
		dataset_close(d, false);
		return result;
	}
	return dataset_close(d, true);
}

/* A line end on its own inside a line does not end it, but looks so. */
static long put_lines(int d, char *line, long length)
{
	long start = 0, result = 0;

	for (long i = 0; i <= length && result >= 0; i++) {
		if (i < length && line[i] != '\n')
			continue;
		result = put_record(d, line + start, (size_t)(i - start));
		start = i + 1;
	}
	return result;
}

/* Mon, 1 Jan 2026 12:00:00 +0000, as in MAILER */
static void mail_date(char *to, size_t size)
{
	static const char *const days[] = {
		"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"
	};
	static const char *const months[] = {
		"Jan", "Feb", "Mar", "Apr", "May", "Jun",
		"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
	};
	unsigned long time = clock_now();
	char text[20];

	format_time(text, time);
	text[4] = text[10] = '\0';
	format(to, size, "%s, %s %s %s %s +0000",
	       days[time / CLOCK_SECOND / 86400 % 7], text + 8,
	       months[(text[5] - '0') * 10 + text[6] - '1'], text, text + 11);
}

/* Tell the user who has written, from the header. */
static void note_arrival(char *from, char *subject)
{
	char text[200];
	struct address a = { .address = "" };
	const char *list = from;

	address_next(&list, &a);
	latin_from_utf8(text, sizeof(text), a.address[0] ? a.address : "?");
	header_decode(scratch, 100, subject);
	notice("Mail from %s: %s", text, scratch);
}

enum fetched { FETCHED, NOT_GIVEN, NOT_STORED, BROKEN };

/* Get message n and put it in the mailbox. */
static enum fetched retrieve(long n)
{
	static char from[1000], subject[1000];
	char name[FULL_NAME_SIZE], line[500], date[40], us[130];
	bool large = uids[n].size > (unsigned long)options.largest * 1024;
	bool whole = true, begins, headers = true;
	static bool in_from, in_subject;
	long result, length;
	int d;

	from[0] = subject[0] = '\0';
	in_from = in_subject = false;
	if (large ? !pop3("TOP %ld 0", n) : !pop3("RETR %ld", n)) {
		if (!open)
			return BROKEN;
		if (!large)
			return NOT_GIVEN;
		/* No TOP: we can only say that there is something. */
	}
	mailbox_draft_name(user, 'P', name);
	d = dataset_open(name, OPEN_OUTPUT, FORMAT_VARIABLE, 0);
	result = d;
	mail_date(date, sizeof(date));
	our_name(us, sizeof(us));
	/* RFC 5321, 4.4. That it comes first marks it as from outside. */
	if (d >= 0) {
		length = (long)format(line, sizeof(line),
				      "Received: from %s by %s with POP3",
				      account.pop3, us);
		result = put_record(d, line, (size_t)length);
	}
	if (result >= 0) {
		length = (long)format(line, sizeof(line), " for <%s>; %s",
				      account.address, date);
		result = put_record(d, line, (size_t)length);
	}
	while (answer[0] == '+') {	/* read all, even if we cannot write */
		char *p = scratch;

		begins = whole;
		length = read_piece(scratch, sizeof(scratch) - 1, &whole,
				    WAIT_POP3);
		if (length < 0) {
			if (d >= 0)
				dataset_close(d, false);
			format(answer, sizeof(answer), "%s",
			       error_text(length));
			return BROKEN;
		}
		if (begins && scratch[0] == '.') {
			if (whole && length == 1)
				break;		/* the end */
			p++;			/* this one was added */
			length--;
		}
		if (headers && begins) {
			bool more = p[0] == ' ' || p[0] == '\t';
			const char *value;

			headers = length > 0;
			if (!more) {
				in_from = in_subject = false;
				if ((value = mail_header(p, "From")) &&
				    !from[0]) {
					in_from = true;
					format(from, sizeof(from), "%s",
					       value);
				} else if ((value = mail_header(p,
						"Subject")) && !subject[0]) {
					in_subject = true;
					format(subject, sizeof(subject), "%s",
					       value);
				}
			} else if (in_from) {
				format(from + strlen(from), sizeof(from) -
				       strlen(from), "%s", p);
			} else if (in_subject) {
				format(subject + strlen(subject),
				       sizeof(subject) - strlen(subject),
				       "%s", p);
			}
		}
		if (result >= 0)
			result = put_lines(d, p, length);
	}
	if (large && result >= 0) {
		if (headers)
			result = put_record(d, "", 0);
		length = (long)format(line, sizeof(line), "[This message has "
			"%lu KB, more than this system collects. It is still "
			"on %s.]", uids[n].size / 1024, account.pop3);
		if (result >= 0)
			result = put_record(d, line, (size_t)length);
	}
	if (d >= 0) {
		if (result < 0)
			dataset_close(d, false);
		else
			result = dataset_close(d, true);
	}
	if (result >= 0)
		result = mailbox_store(user, 'P');
	if (result < 0) {
		format(answer, sizeof(answer), "%s", result == -E_LIMIT
		       ? "your mailbox is full" : error_text(result));
		return NOT_STORED;
	}
	note_arrival(from, subject);
	return FETCHED;
}

static char how[16];			/* was it encrypted? */

/* Returns how many messages came, or a negative number with the reason. */
static long collect(void)
{
	char stamp[512] = "";
	unsigned long n = 0;
	long got = 0, unsaved = 0;
	bool failed = false, refused = false;
	static char reason[300];

	if (connect(account.pop3, account.pop3_port,
		    account.pop3_port == 995) < 0)
		return -1;
	if (!pop3_reply())
		return -1;
	if (!find_stamp(stamp, sizeof(stamp)))
		stamp[0] = '\0';
	ask_capabilities();
	if (!channel_is_secure() && can.stls && pop3("STLS")) {
		if (encrypt(account.pop3) < 0)
			return -1;
		/* RFC 2595, 4: nothing said before this counts any more. */
		stamp[0] = '\0';
		ask_capabilities();
	}
	if (!open)
		return -1;
	if (!safe_enough(account.pop3)) {
		format(reason, sizeof(reason), "%s", answer);
		pop3("QUIT");
		format(answer, sizeof(answer), "%s", reason);
		return -1;
	}
	format(how, sizeof(how), "%s", how_secure());
	if (!pop3_authenticate(stamp)) {
		bool other = is_other_trouble();

		format(reason, sizeof(reason), "%s: %s", account.pop3,
		       answer);
		pop3("QUIT");
		format(answer, sizeof(answer), "%s", reason);
		if (!other)		/* or the provider may lock us out */
			pause_collecting = AUTH_PAUSE;
		return -1;
	}
	if (!pop3("STAT"))
		return -1;
	word_number(answer, &n);
	if (n > MESSAGES_MAX) {
		format(answer, sizeof(answer), "%lu messages are too many", n);
		return -1;
	}
	message_count = (long)n;
	if (n > 0 && !pop3_lists())
		return -1;
	if (n > 0 && account.keep && !has_uids) {
		pop3("QUIT");
		format(answer, sizeof(answer), "%s cannot tell us which "
		       "messages are new. Use MAIL SETUP, and do not leave "
		       "them there", account.pop3);
		return -1;
	}
	for (long i = 1; i <= message_count && !failed; i++) {
		enum fetched what = FETCHED;

		if (has_uids && !uids[i].text[0] && account.keep)
			continue;	/* it would come again and again */
		if (!uids[i].seen) {
			what = retrieve(i);
			if (what == FETCHED) {
				got++;
				unsaved++;
				uids[i].seen = true;
			} else {
				format(reason, sizeof(reason), "%s", answer);
				/* One bad message must not stop the rest. */
				refused |= what == NOT_GIVEN;
				failed = what != NOT_GIVEN;
			}
		}
		/*
		 * It is safe on our disk. Before it may go there, we must
		 * know that we have it, or it could come again if the
		 * connection broke before QUIT: RFC 1939, 6.
		 */
		if (unsaved && (!account.keep || unsaved >= 20 || failed ||
				i == message_count)) {
			if (save_seen() < 0) {
				failed = true;
				format(reason, sizeof(reason), "we cannot "
				       "keep track of what has come");
				break;
			}
			unsaved = 0;
		}
		if (what == FETCHED && !account.keep && uids[i].size <=
		    (unsigned long)options.largest * 1024 &&
		    !pop3("DELE %ld", i) && !open) {
			failed = true;
			format(reason, sizeof(reason), "%s", answer);
		}
	}
	if (open && !pop3("QUIT") && !failed) {
		failed = true;
		format(reason, sizeof(reason), "%s", answer);
	}
	disconnect();
	failed = failed || refused;
	if (failed)
		format(answer, sizeof(answer), "%s%s", got
		       ? "some have come, but then: " : "", reason);
	return failed ? -1 : got;
}

static void collect_mail(void)
{
	long result = collect();
	char time[20];

	disconnect();
	format_time(time, clock_now());
	time[16] = '\0';
	if (result < 0)
		format(collected_status, sizeof(collected_status),
		       "%s  Failed: %s", time, answer);
	else
		format(collected_status, sizeof(collected_status),
		       "%s  OK, %ld new, %s", time, result, how);
	if (result < 0 && (!old_collected[17] ||
			   memcmp(old_collected + 18, "OK", 2) == 0))
		notice("Mail could not be collected: %s", answer);
}

/* ---- Start ------------------------------------------------------------ */

static void load_status(void)
{
	char name[FULL_NAME_SIZE];
	long length;
	int d;

	format(name, sizeof(name), "%s.MAIL.STATUS", user);
	d = dataset_open(name, OPEN_INPUT, 0, 0);
	if (d < 0)
		return;
	while ((length = get_record(d, scratch, 300)) >= 0) {
		scratch[length < 299 ? length : 299] = '\0';
		if (memcmp(scratch, "SENT ", 5) == 0)
			format(old_sent, sizeof(old_sent), "%s", scratch + 5);
		if (memcmp(scratch, "COLLECTED ", 10) == 0)
			format(old_collected, sizeof(old_collected), "%s",
			       scratch + 10);
	}
	dataset_close(d, false);
	format(sent_status, sizeof(sent_status), "%s", old_sent);
	format(collected_status, sizeof(collected_status), "%s",
	       old_collected);
}

static void save_status(void)
{
	char name[FULL_NAME_SIZE];
	int d;

	format(name, sizeof(name), "%s.MAIL.STATUS", user);
	d = dataset_open(name, OPEN_OUTPUT, FORMAT_VARIABLE, 0);
	if (d < 0)
		return;
#define LINE(...) put_record(d, scratch, format(scratch, sizeof(scratch), \
						__VA_ARGS__))
	LINE("SENT %s", sent_status);
	LINE("COLLECTED %s", collected_status);
	LINE("DELAY %ld", pause_collecting);
	for (int i = 0; i < notice_count; i++)
		LINE("NOTICE %s", notices[i]);
	if (more_notices)
		LINE("NOTICE and %d more", more_notices);
#undef LINE
	dataset_close(d, true);
}

int program(const char *parameter)
{
	char name[FULL_NAME_SIZE];
	bool send = has_word(parameter, "SEND");
	bool fetch = has_word(parameter, "COLLECT");
	int lock;

	now = has_word(parameter, "NOW");
	session_user(user);
	/*
	 * Only one at a time. This dataset is never kept, but nobody else
	 * can open it for output as long as we have it.
	 */
	format(name, sizeof(name), "%s.MAIL.LOCK", user);
	lock = dataset_open(name, OPEN_OUTPUT, FORMAT_VARIABLE, 0);
	if (lock < 0)
		return 8;
	mail_options_load(&options);
	load_status();
	if (mail_account_load(user, &account) == 0) {
		answer[0] = '\0';
		if (send && account.smtp[0] && address_valid(account.address))
			send_queue();
		answer[0] = '\0';
		if (fetch && account.pop3[0])
			collect_mail();
	}
	memset(&account, 0, sizeof(account));
	save_status();
	dataset_close(lock, false);
	return 0;
}

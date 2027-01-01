/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * MAILER: the service that delivers mail. See include/tims/mailbox.h.
 *
 * The only request is "SEND dataset". The sender's dataset is read with
 * the sender's rights, and each copy is written with those of the user
 * who gets it. For people elsewhere, the message goes into the sender's own
 * queue, and the service POST sees to the rest.
 */
#include <tims/mailbox.h>
#include <tims/mime.h>

#define RECIPIENTS_MAX	100
#define LINES_MAX	5000

static char request[MESSAGE_MAX + 1], reply[256];
static char recipients[RECIPIENTS_MAX][MEMBER_NAME_MAX + 1];
static char outside[RECIPIENTS_MAX][ADDRESS_SIZE];
static int recipient_count, outside_count;

/* From the draft. The first two have only addresses elsewhere. */
#define HEADER_SIZE	16000
static char to_header[HEADER_SIZE], cc_header[HEADER_SIZE];
static char bcc_header[HEADER_SIZE], subject[1000];
static char in_reply_to[1000], references[1000];

static void act_for(const char *user)
{
	SVC(SVC_ACTFOR, user, 0, 0);
}

static bool user_exists(const char *name)
{
	char full[FULL_NAME_SIZE];
	struct dataset_info info;
	bool found;

	format(full, sizeof(full), "SYSTEM.USERS(%s)", name);
	user_list_access(true);
	found = dataset_info(full, &info) == 0;
	user_list_access(false);
	return found;
}

/* Thu, 31 Dec 2026 12:00:00 +0000 */
static void mail_date(char *to, size_t size)
{
	static const char *const days[] = {	/* 1 January 1900: a Monday */
		"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"
	};
	static const char *const months[] = {
		"Jan", "Feb", "Mar", "Apr", "May", "Jun",
		"Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
	};
	unsigned long now = clock_now();
	char text[20];
	int month;

	format_time(text, now);
	month = (text[5] - '0') * 10 + text[6] - '0';
	text[4] = text[10] = '\0';
	format(to, size, "%s, %s %s %s %s +0000",
	       days[now / CLOCK_SECOND / 86400 % 7], text + 8,
	       months[month - 1], text, text + 11);
}

static bool has_at(const char *text)
{
	while (*text && *text != '@')
		text++;
	return *text;
}

/* Add a user of this system, or someone elsewhere. */
static long add_recipient(const char *given)
{
	char name[ADDRESS_SIZE];
	int i;

	format(name, sizeof(name), "%s", given);
	if (has_at(name)) {
		if (!address_valid(name))
			return (long)format(reply, sizeof(reply),
					    "%s is not a proper address",
					    name);
		for (i = 0; i < outside_count; i++)
			if (strcmp(outside[i], name) == 0)
				return 0;
		if (outside_count == RECIPIENTS_MAX)
			return (long)format(reply, sizeof(reply),
					    "Too many recipients");
		format(outside[outside_count++], ADDRESS_SIZE, "%s", name);
		return 0;
	}
	make_upper(name);
	if (strlen(name) > MEMBER_NAME_MAX || !user_exists(name))
		return (long)format(reply, sizeof(reply),
				    "%s: there is no such user", name);
	for (i = 0; i < recipient_count; i++)
		if (strcmp(recipients[i], name) == 0)
			return 0;
	if (recipient_count == RECIPIENTS_MAX)
		return (long)format(reply, sizeof(reply),
				    "Too many recipients");
	format(recipients[recipient_count++], sizeof(recipients[0]), "%s",
	       name);
	return 0;
}

/* Add someone elsewhere to a header that others will see. */
static void add_shown(char *header, const char *name, const char *address)
{
	size_t used = strlen(header);

	if (used + 600 > HEADER_SIZE)
		return;
	if (used > 0)
		used += format(header + used, HEADER_SIZE - used, ", ");
	if (name[0]) {
		used += phrase_encode(header + used, HEADER_SIZE - used,
				      name);
		format(header + used, HEADER_SIZE - used, " <%s>", address);
	} else {
		format(header + used, HEADER_SIZE - used, "%s", address);
	}
}

/*
 * Add those in a header such as To. Between names of users here, blanks are
 * enough. Returns 0, or explains in reply.
 */
static long add_recipients(const char *list, char *header)
{
	static struct address a;
	long result = 0;

	while (result == 0 && address_next(&list, &a)) {
		const char *p = a.words;

		if (!a.words[0]) {
			if (!a.address[0])
				continue;
			result = add_recipient(a.address);
			if (result == 0 && has_at(a.address))
				add_shown(header, a.name, a.address);
			continue;
		}
		while (*p && result == 0) {
			char word[ADDRESS_SIZE];
			size_t n = 0;

			/* A quoted name may have blanks in it. */
			if (a.address[0] == '"') {
				n = format(word, sizeof(word), "%s",
					   a.address);
				p += strlen(p);
			}
			for (; *p && *p != ' '; p++)
				if (n + 1 < sizeof(word))
					word[n++] = *p;
			word[n] = '\0';
			while (*p == ' ')
				p++;
			result = add_recipient(word);
			if (result == 0 && has_at(word))
				add_shown(header, "", word);
		}
	}
	return result;
}

/* ---- To the internet ---------------------------------------------------- */

/* What the text of a message needs: RFC 2045, 2.7 and 6.7 */
enum text_kind { TEXT_PLAIN, TEXT_ASCII, TEXT_UTF8, TEXT_LATIN };

static long text_kind(const char *from, enum text_kind *kind)
{
	static char line[RECORD_MAX];
	long length = 0;
	int d = dataset_open(from, OPEN_INPUT, 0, 0);

	*kind = TEXT_PLAIN;
	if (d < 0)
		return d;
	while (get_record(d, line, sizeof(line)) > 0)
		;			/* the headers */
	while ((length = get_record(d, line, sizeof(line))) >= 0) {
		if (length > 78 && *kind == TEXT_PLAIN)
			*kind = TEXT_ASCII;
		for (long i = 0; i < length; i++) {
			if (line[i] > '~' && *kind < TEXT_UTF8)
				*kind = TEXT_UTF8;
			/* That includes line ends that are not ours. */
			else if (line[i] < ' ' && *kind == TEXT_PLAIN)
				*kind = TEXT_ASCII;
		}
		if (*kind == TEXT_UTF8 && !utf8_valid(line, (size_t)length))
			*kind = TEXT_LATIN;
	}
	dataset_close(d, false);
	return length == -E_END ? 0 : length;
}

/* Write lines that end with newlines as records. */
static long put_text(int d, const char *text, size_t length)
{
	long result = 0;

	while (length > 0 && result >= 0) {
		size_t n = 0;

		while (n < length && text[n] != '\n')
			n++;
		if (n > MAIL_LINE_MAX)
			return -E_ARGUMENT;
		result = put_record(d, text, n);
		n += n < length;
		text += n;
		length -= n;
	}
	return result;
}

/* Unique in all the world and for ever: RFC 5322, 3.6.4 */
static void message_id(char *to, size_t size, const char *address)
{
	uint64_t random = 0;
	const char *domain = address;

	while (*domain && *domain != '@')
		domain++;
	SVC(SVC_RANDOM, &random, sizeof(random), 0);
	format(to, size, "<%lx.%lx%s>", clock_now(), (unsigned long)random,
	       domain);
}

/* Is it nothing but <something@something>, perhaps several? */
static bool valid_ids(const char *text)
{
	int depth = 0;

	for (; *text; text++) {
		if (*text < ' ' || *text > '~')
			return false;
		if (*text == '<')
			depth++;
		else if (*text == '>')
			depth--;
		else if ((depth == 0) != (*text == ' '))
			return false;
		if (depth < 0 || depth > 1)
			return false;
	}
	return depth == 0;
}

/*
 * Put the message in the sender's queue, in the form that it will have on
 * the internet. We are acting for the sender.
 */
static long queue(const char *sender, const char *from,
		  const struct mail_account *account, const char *date)
{
	static char text[4 * RECORD_MAX + 16], line[RECORD_MAX];
	static char phrase[1000];
	char name[FULL_NAME_SIZE], draft[FULL_NAME_SIZE], id[400];
	struct dataset_info info;
	enum text_kind kind;
	unsigned long time = clock_now() / CLOCK_SECOND;
	long length, number = 0, result = text_kind(from, &kind);
	size_t used = 0;
	int in, out;

	if (result < 0)
		return result;
	format(draft, sizeof(draft), "%s.MAIL.QUEUE(NEW)", sender);
	out = dataset_open(draft, OPEN_OUTPUT, FORMAT_VARIABLE, 0);
	if (out < 0)
		return out;
	/* For the courier: it is due at once. */
	used = format(text, sizeof(text), "QUEUED %lu NEXT %lu TRIES 0\n",
		      time, time);
	for (int i = 0; i < outside_count; i++)
		used += format(text + used, sizeof(text) - used, "TO %s\n",
			       outside[i]);
	used += format(text + used, sizeof(text) - used, "\n");
	result = put_text(out, text, used);

	/* RFC 5322, 3.6. Bcc is for nobody to see, so we leave it out. */
	used = header_fold(text, sizeof(text), "Date", date);
	if (account->name[0]) {
		size_t n = phrase_encode(phrase, sizeof(phrase),
					 account->name);

		format(phrase + n, sizeof(phrase) - n, " <%s>",
		       account->address);
	} else {
		format(phrase, sizeof(phrase), "%s", account->address);
	}
	used += header_fold(text + used, sizeof(text) - used, "From", phrase);
	if (to_header[0])
		used += header_fold(text + used, sizeof(text) - used, "To",
				    to_header);
	if (cc_header[0])
		used += header_fold(text + used, sizeof(text) - used, "Cc",
				    cc_header);
	used += header_encode(text + used, sizeof(text) - used, "Subject",
			      subject);
	message_id(id, sizeof(id), account->address);
	used += header_fold(text + used, sizeof(text) - used, "Message-ID",
			    id);
	if (in_reply_to[0] && valid_ids(in_reply_to))
		used += header_fold(text + used, sizeof(text) - used,
				    "In-Reply-To", in_reply_to);
	if (references[0] && valid_ids(references))
		used += header_fold(text + used, sizeof(text) - used,
				    "References", references);
	used += format(text + used, sizeof(text) - used,
		       "MIME-Version: 1.0\n"
		       "Content-Type: text/plain; charset=%s\n"
		       "Content-Transfer-Encoding: %s\n\n",
		       kind == TEXT_UTF8 ? "utf-8" :
		       kind == TEXT_LATIN ? "iso-8859-1" : "us-ascii",
		       kind == TEXT_PLAIN ? "7bit" : "quoted-printable");
	if (result >= 0)
		result = put_text(out, text, used);

	in = dataset_open(from, OPEN_INPUT, 0, 0);
	if (in < 0)
		result = in;
	while (result >= 0 && get_record(in, line, sizeof(line)) > 0)
		;
	while (result >= 0 &&
	       (length = get_record(in, line, sizeof(line))) >= 0) {
		if (kind == TEXT_PLAIN)
			result = put_record(out, line, (size_t)length);
		else
			result = put_text(out, text, quoted_printable(text,
						line, (size_t)length));
	}
	if (in >= 0)
		dataset_close(in, false);
	if (result < 0) {
		dataset_close(out, false);
		return result;
	}
	result = dataset_close(out, true);
	if (result < 0)
		return result;

	/* After the last one. The courier may be removing others. */
	name[0] = '\0';
	while (mail_queue_next(sender, 'Q', name, &info))
		number = mail_queue_number(name);
	result = -E_EXISTS;
	while (result == -E_EXISTS && number < 99999) {
		format(name, sizeof(name), "%s.MAIL.QUEUE(Q%05ld)", sender,
		       ++number);
		result = dataset_rename(draft, name);
	}
	return result;
}

/* Copy the message to one user. */
static long deliver(const char *sender, const char *from, const char *to,
		    const char *date)
{
	static char line[RECORD_MAX];
	char name[FULL_NAME_SIZE];
	bool headers = true;
	long length, result;
	bool hidden = false;
	int in, out;

	act_for(to);
	mailbox_draft_name(to, 'L', name);
	out = dataset_open(name, OPEN_OUTPUT, FORMAT_VARIABLE, 0);
	act_for(sender);
	in = dataset_open(from, OPEN_INPUT, 0, 0);
	act_for("");
	result = out < 0 ? out : in < 0 ? in : 0;
	if (result == 0) {
		length = (long)format(line, sizeof(line), "From: %s", sender);
		result = put_record(out, line, (size_t)length);
	}
	if (result == 0) {
		length = (long)format(line, sizeof(line), "Date: %s", date);
		result = put_record(out, line, (size_t)length);
	}
	while (result == 0 &&
	       (length = get_record(in, line, sizeof(line) - 1)) >= 0) {
		line[length] = '\0';
		headers = headers && length > 0;
		/* The sender does not get to say who they are, or when. */
		if (headers && line[0] != ' ' && line[0] != '\t')
			hidden = mail_header(line, "From") ||
				 mail_header(line, "Sender") ||
				 mail_header(line, "Date") ||
				 mail_header(line, "Bcc");
		if (headers && hidden)
			continue;
		result = put_record(out, line, (size_t)length);
	}
	if (in >= 0)
		dataset_close(in, false);
	if (out >= 0) {
		if (result == 0)
			result = dataset_close(out, true);
		else
			dataset_close(out, false);
	}
	if (result == 0) {
		act_for(to);
		result = mailbox_store(to, 'L');
		act_for("");
		if (result == -E_LIMIT)
			return (long)format(reply, sizeof(reply),
					    "%s's mailbox is full", to);
	}
	if (result < 0)
		return (long)format(reply, sizeof(reply), "%s: %s", to,
				    error_text(result));
	return 0;
}

/*
 * Take what we need from a header of the draft. One that goes on in the next
 * line has been put together before.
 */
static long take_header(const char *line)
{
	const char *value;

	if ((value = mail_header(line, "To")))
		return add_recipients(value, to_header);
	if ((value = mail_header(line, "Cc")))
		return add_recipients(value, cc_header);
	if ((value = mail_header(line, "Bcc")))
		return add_recipients(value, bcc_header);
	if ((value = mail_header(line, "Subject")))
		format(subject, sizeof(subject), "%s", value);
	else if ((value = mail_header(line, "In-Reply-To")))
		format(in_reply_to, sizeof(in_reply_to), "%s", value);
	else if ((value = mail_header(line, "References")))
		format(references, sizeof(references), "%s", value);
	return 0;
}

static long read_headers(int d)
{
	static char line[RECORD_MAX], header[RECORD_MAX];
	size_t used = 0;
	long length, result = 0;

	header[0] = '\0';
	while (result == 0 &&
	       (length = get_record(d, line, sizeof(line) - 1)) > 0) {
		line[length] = '\0';
		if (line[0] != ' ' && line[0] != '\t') {
			result = take_header(header);
			used = 0;
		}
		used += format(header + used, sizeof(header) - used, "%s",
			       line);
	}
	return result ? result : take_header(header);
}

/* Returns the length of an explanation in reply, or 0 if all is well. */
static long send(const char *sender, const char *from)
{
	static struct mail_account account;
	char date[40], notice[121], short_subject[121];
	struct dataset_info info;
	long result;
	int d;

	recipient_count = outside_count = 0;
	to_header[0] = cc_header[0] = bcc_header[0] = subject[0] = '\0';
	in_reply_to[0] = references[0] = '\0';
	act_for(sender);
	result = dataset_info(from, &info);
	d = result < 0 ? (int)result : dataset_open(from, OPEN_INPUT, 0, 0);
	act_for("");
	if (d < 0)
		return (long)format(reply, sizeof(reply), "%s: %s", from,
				    error_text(d));
	if (info.format == FORMAT_STREAM || info.records > LINES_MAX) {
		dataset_close(d, false);
		return (long)format(reply, sizeof(reply),
				    "%s is not a message, or is too long",
				    from);
	}
	result = read_headers(d);
	dataset_close(d, false);
	if (result)
		return result;
	if (recipient_count + outside_count == 0)
		return (long)format(reply, sizeof(reply),
				    "The message is not addressed to anyone");
	mail_date(date, sizeof(date));
	if (outside_count) {
		act_for(sender);
		result = mail_account_load(sender, &account);
		if (result < 0 || !account.smtp[0] ||
		    !address_valid(account.address))
			result = (long)format(reply, sizeof(reply), "For mail "
				"to other systems, use MAIL SETUP first");
		else if ((result = queue(sender, from, &account, date)) < 0)
			result = (long)format(reply, sizeof(reply),
				"The queue cannot be written: %s",
				error_text(result));
		act_for("");
		memset(&account, 0, sizeof(account));
		if (result)
			return result;
		/* If it does not hear us now, it will look by itself. */
		call_service("POST", notice, format(notice, sizeof(notice),
			     "SEND %s", sender), NULL, 0);
	}
	latin_from_utf8(notice, 61, subject);	/* not half a letter */
	utf8_from_latin(short_subject, sizeof(short_subject), notice);
	for (int i = 0; i < recipient_count; i++) {
		result = deliver(sender, from, recipients[i], date);
		if (result)
			return result;
		format(notice, sizeof(notice), "Mail from %s: %s", sender,
		       short_subject);
		SVC(SVC_NOTIFY, recipients[i], notice, 0);
	}
	return 0;
}

int program(const char *parameter)
{
	ecb_t message = 0;
	struct received r = {
		.buffer = request, .size = MESSAGE_MAX, .ecb = &message
	};
	long id, result;

	(void)parameter;
	if (SVC(SVC_SERVICE, "MAIL", 0, 0) < 0)
		return 8;
	for (;;) {
		id = SVC(SVC_RECEIVE, &r, 0, 0);
		if (id == -E_WAIT) {
			wait_for(&message);
			continue;
		}
		if (id < 0)
			return 12;
		request[r.length] = '\0';
		if (memcmp(request, "SEND ", 5) == 0 && r.user[0])
			result = send(r.user, request + 5);
		else
			result = -E_ARGUMENT;
		SVC(SVC_REPLY, id, reply, result);
	}
}

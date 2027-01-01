/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * MAIL: read and send messages.
 *
 *     MAIL                    show the mailbox
 *     MAIL user ...           write to someone
 *     MAIL READ n             show a message line by line
 *     MAIL DELETE n
 *     MAIL SEND user subject  send what INPUT is assigned to
 *     MAIL SAVE n part name   copy a file that came with a message
 *     MAIL SETUP              ask how to reach one's internet provider
 *     MAIL CHECK              exchange mail with it now
 *     MAIL QUEUE              what has not been sent yet
 *     MAIL CANCEL n           take something out of the queue
 *
 * On a 3270 the first two use the whole screen, and the text is written
 * with EDIT. Elsewhere everything is line by line.
 */
#include <tims/mailbox.h>
#include <tims/mime.h>
#include <tims/screen.h>

#define PAGE		19
#define TEXT_LINES	50000
#define HEADERS_SIZE	16000

struct entry {
	int number;
	bool is_new;
	bool outside;			/* it came from the internet */
	char from[25], subject[40], date[13];
};

static char user[9], draft[FULL_NAME_SIZE], message[COLUMNS];
static struct entry *entries;
static int entry_count;
static char **text;
static int text_count;
static bool have_screen;
static bool show_all;			/* the message as it came */

static struct part parts[PARTS_MAX];
static int part_count;
static char *raw;			/* the message, as lines */
static size_t raw_length;

/* For the reply to a message: RFC 5322, 3.6.4 */
static char in_reply_to[1000], references[1000];

/* ---- Messages -------------------------------------------------------- */

static void message_name(const struct entry *e, char *name)
{
	format(name, FULL_NAME_SIZE, "%s.MAIL.INBOX(%c%05d)", user,
	       e->is_new ? 'N' : 'M', e->number);
}

/*
 * Everything in text[] and on screens is Latin-1, and in datasets UTF-8.
 * Add lines to text[], and break those that are too wide at a blank.
 */
static char *add_text(char *to, const char *line, size_t length, size_t width)
{
	while (length > 0 && line[length - 1] == ' ')
		length--;
	do {
		size_t part = length;

		if (text_count == TEXT_LINES)
			return to;
		if (part > width) {
			for (part = width; part > 0 && line[part] != ' ';)
				part--;
			if (part == 0)
				part = width;
		}
		text[text_count++] = to;
		memcpy(to, line, part);
		to += part;
		*to++ = '\0';
		line += part;
		length -= part;
		while (length > 0 && *line == ' ') {
			line++;
			length--;
		}
	} while (length > 0);
	return to;
}

static char *add_lines(char *to, const char *from, size_t length, size_t width)
{
	while (length > 0) {
		size_t n = 0;

		while (n < length && from[n] != '\n')
			n++;
		to = add_text(to, from, n, width);
		n += n < length;
		from += n;
		length -= n;
	}
	return to;
}

/* Read a dataset as lines that end with newlines. */
static long read_raw(const char *name)
{
	static char record[RECORD_MAX];
	struct dataset_info info;
	size_t room;
	long length, result = dataset_info(name, &info);
	int d;

	if (result < 0)
		return result;
	if (raw)
		freemain(raw);
	room = info.size + info.records + 1;
	raw = getmain(room);
	raw_length = 0;
	if (!raw)
		return -E_LIMIT;
	d = dataset_open(name, OPEN_INPUT, 0, 0);
	if (d < 0)
		return d;
	while ((length = get_record(d, record, sizeof(record))) >= 0 &&
	       raw_length + (size_t)length + 1 <= room) {
		memcpy(raw + raw_length, record, (size_t)length);
		raw_length += (size_t)length;
		raw[raw_length++] = '\n';
	}
	dataset_close(d, false);
	return 0;
}

/* Who may have sent it: only we can put this line first. */
static bool is_outside(const char *message, size_t length)
{
	return length > 9 && memcmp(message, "Received:", 9) == 0;
}

/* Read a message into text[], in a form for people. */
static long load(const struct entry *e, size_t width)
{
	static const char *const shown[] = {
		"Date", "From", "To", "Cc", "Subject"
	};
	static char header[HEADERS_SIZE], decoded[HEADERS_SIZE];
	static char *arena;
	char name[FULL_NAME_SIZE], *to, *buffer;
	size_t room;
	long result;

	if (!text)
		text = getmain(TEXT_LINES * sizeof(*text));
	if (!text)
		return -E_LIMIT;
	message_name(e, name);
	result = read_raw(name);
	if (result < 0)
		return result;
	if (arena)
		freemain(arena);
	/* Each byte may become 4 characters, and each line gets a zero. */
	room = 6 * raw_length + 4 * HEADERS_SIZE;
	arena = getmain(room);
	buffer = getmain(4 * raw_length + 1);
	text_count = part_count = 0;
	if (!arena || !buffer)
		return -E_LIMIT;
	to = arena;
	if (!e->outside || show_all) {
		struct part all = { .data = raw, .length = raw_length,
				    .charset = "utf-8", .type = "text/plain" };

		memcpy(buffer, raw, raw_length);
		add_lines(to, buffer, part_text(&all, buffer, raw_length),
			  width);
		freemain(buffer);
		return 0;
	}
	for (size_t i = 0; i < sizeof(shown) / sizeof(shown[0]); i++) {
		size_t n;

		if (!message_header(raw, raw_length, shown[i], header,
				    sizeof(header)))
			continue;
		n = format(decoded, sizeof(decoded), "%s: ", shown[i]);
		n += header_decode(decoded + n, sizeof(decoded) - n, header);
		to = add_text(to, decoded, n, width);
	}
	to = add_text(to, "", 0, width);
	part_count = message_parts(raw, raw_length, parts);
	for (int i = 0; i < part_count; i++) {
		const struct part *p = &parts[i];
		size_t n = part_decode(p, buffer);

		if (!p->attachment && memcmp(p->type, "text/", 5) == 0) {
			to = add_lines(to, buffer, part_text(p, buffer, n),
				       width);
			continue;
		}
		n = format(decoded, sizeof(decoded), "[Part %d: %s%s%s, %lu "
			   "bytes. MAIL SAVE %d %d name]", i + 1, p->name,
			   p->name[0] ? ", " : "", p->type, n, e->number,
			   i + 1);
		to = add_text(to, "", 0, width);
		to = add_text(to, decoded, n, width);
	}
	freemain(buffer);
	return 0;
}

static void mark_read(struct entry *e)
{
	char old[FULL_NAME_SIZE], new[FULL_NAME_SIZE];

	if (!e->is_new)
		return;
	message_name(e, old);
	e->is_new = false;
	message_name(e, new);
	if (dataset_rename(old, new) < 0)
		e->is_new = true;
}

static bool mail_address(const char *text)
{
	while (*text && *text != '@')
		text++;
	return *text;
}

/* List the mailbox, the newest message first. */
static bool load_entries(void)
{
	char name[FULL_NAME_SIZE] = "", line[24];
	struct dataset_info info;

	if (!entries)
		entries = getmain(INBOX_MAX * sizeof(*entries));
	if (!entries)
		return false;
	entry_count = 0;
	while (entry_count < INBOX_MAX && mailbox_next(user, name, &info)) {
		static char headers[HEADERS_SIZE], value[1000];
		struct entry e = { .from = "?", .subject = "(no subject)" };
		size_t used = 0;
		long length;
		int d, i;

		e.number = mailbox_number(name, &e.is_new);
		if (!e.number)
			continue;
		format_time(line, info.created);
		line[16] = '\0';
		format(e.date, sizeof(e.date), "%s", line + 5);
		d = dataset_open(name, OPEN_INPUT, 0, 0);
		if (d < 0)
			continue;
		while (used + 2 < sizeof(headers) &&
		       (length = get_record(d, headers + used,
				sizeof(headers) - used - 2)) > 0) {
			used += (size_t)length;
			if (used > sizeof(headers) - 2)
				used = sizeof(headers) - 2;
			headers[used++] = '\n';
		}
		dataset_close(d, false);
		e.outside = is_outside(headers, used);
		if (message_header(headers, used, "From", value,
				   sizeof(value))) {
			struct address a;
			const char *list = value;

			/*
			 * A stranger can choose any name, such as that of a
			 * user here. So show the address.
			 */
			if (e.outside && address_next(&list, &a) &&
			    a.address[0])
				format(value, sizeof(value), "%s%s",
				       a.address, mail_address(a.address)
				       ? "" : "?");
			latin_from_utf8(e.from, sizeof(e.from), value);
		}
		if (message_header(headers, used, "Subject", value,
				   sizeof(value)) && value[0])
			header_decode(e.subject, sizeof(e.subject), value);
		for (i = entry_count++; i > 0 &&
					entries[i - 1].number < e.number; i--)
			entries[i] = entries[i - 1];
		entries[i] = e;
	}
	return true;
}

static struct entry *find_entry(const char *number)
{
	long n;

	if (!parse_number(number, &n) || !load_entries())
		return NULL;
	for (int i = 0; i < entry_count; i++)
		if (entries[i].number == n)
			return &entries[i];
	return NULL;
}

static long delete_entry(const struct entry *e)
{
	char name[FULL_NAME_SIZE];

	message_name(e, name);
	return dataset_delete(name);
}

/* Ask for a dataset to be sent. True if it was; otherwise says why not. */
static bool send(const char *dataset, char *why, size_t size)
{
	char request[FULL_NAME_SIZE + 6], reply[256];
	size_t length = format(request, sizeof(request), "SEND %s", dataset);
	long result = call_service("MAIL", request, length, reply,
				   sizeof(reply) - 1);

	if (result == 0)
		return true;
	if (result < 0) {
		format(why, size, "Not sent: %s", error_text(result));
	} else {
		reply[result] = '\0';
		format(why, size, "Not sent: %s", reply);
	}
	return false;
}

/* ---- Line by line ---------------------------------------------------- */

/* Write a line that is Latin-1. */
static void say_latin(const char *line)
{
	char utf8[400];

	say("%s", utf8_from_latin(utf8, sizeof(utf8), line[0] ? line : " ")
	    ? utf8 : " ");
}

static int list_lines(void)
{
	if (!load_entries())
		return 12;
	if (entry_count == 0) {
		say("You have no mail");
		return 0;
	}
	say("  %5s  %-11s  %-24s %s", "", "DATE", "FROM", "SUBJECT");
	for (int i = 0; i < entry_count; i++) {
		char line[100];

		format(line, sizeof(line), "%c %5d  %-11s  %-24s %s",
		       entries[i].is_new ? '*' : ' ', entries[i].number,
		       entries[i].date, entries[i].from, entries[i].subject);
		say_latin(line);
	}
	say("MAIL READ and a number shows a message. * means new");
	return 0;
}

static int read_lines(const char *number)
{
	struct entry *e = find_entry(number);
	long result;

	if (!e) {
		say("There is no message %s", number);
		return 8;
	}
	result = load(e, 78);
	if (result < 0) {
		say("MAIL: %s", error_text(result));
		return 8;
	}
	for (int i = 0; i < text_count; i++)
		say_latin(text[i]);
	mark_read(e);
	return 0;
}

/* Write the headers, and an empty line, to a new draft. */
static int begin_draft(const char *to, const char *subject)
{
	char line[256];
	size_t length;
	int d = dataset_open(draft, OPEN_OUTPUT, FORMAT_VARIABLE, 0);

	if (d < 0) {
		say("%s: %s", draft, error_text(d));
		return d;
	}
	length = format(line, sizeof(line), "To: %s", to);
	put_record(d, line, length);
	length = format(line, sizeof(line), "Subject: %s", subject);
	put_record(d, line, length);
	put_record(d, "", 0);
	return d;
}

static int finish_lines(int d, long result)
{
	char why[256];

	if (result >= 0)
		result = dataset_close(d, true);
	else
		dataset_close(d, false);
	if (result < 0) {
		say("MAIL: %s", error_text(result));
		return 8;
	}
	if (!send(draft, why, sizeof(why))) {
		say("%s. It is still in %s", why, draft);
		return 8;
	}
	dataset_delete(draft);
	say("Sent");
	return 0;
}

static int write_lines(const char *to)
{
	char subject[160], line[256];
	long length, result = 0;
	int d;

	say("Subject:");
	if (read_line(subject, sizeof(subject)) < 0)
		return 8;
	d = begin_draft(to, subject);
	if (d < 0)
		return 8;
	say("Type the message. A period on its own ends it.");
	while ((length = read_line(line, sizeof(line))) >= 0 &&
	       strcmp(line, ".") != 0 && result >= 0)
		result = put_record(d, line, (size_t)length);
	return finish_lines(d, length < 0 ? length : result);
}

/* SEND user subject: the text comes from what INPUT is assigned to. */
static int send_input(const char *to, const char *subject)
{
	static char line[RECORD_MAX];
	struct stream in;
	long length, result;
	int d;

	result = stream_open(&in, "INPUT", OPEN_INPUT);
	if (result < 0) {
		say("INPUT: %s", error_text(result));
		return 8;
	}
	d = begin_draft(to, subject);
	if (d < 0)
		return 8;
	while ((length = stream_get(&in, line, sizeof(line))) >= 0 &&
	       result >= 0)
		result = put_record(d, line, (size_t)length);
	stream_close(&in, false);
	return finish_lines(d, result);
}

/* ---- Full screen ----------------------------------------------------- */

static void row(struct screen *s, int at, int attribute, const char *line)
{
	size_t length = strlen(line);

	screen_field(s, at, 0, attribute);
	screen_text(s, line, length < 79 ? length : 79, 0, 79);
}

static void show_message(struct screen *s)
{
	row(s, 1, FIELD_BRIGHT, message);
	message[0] = '\0';
}

/*
 * Ask for the names and the subject, then have the text written with
 * EDIT, and ask what to do with it.
 */
#define TO_WIDTH	145		/* goes on in the next row */

static void compose(const char *to, const char *subject, int quote)
{
	static struct screen s;
	static struct screen_input in;
	static char record[RECORD_MAX];
	char names[TO_WIDTH + 1], title[66], line[1100];
	char field[TO_WIDTH + 1], utf8[2 * TO_WIDTH + 1];
	int d, at_row, column;
	bool again = false;
	ecb_t ended;

	format(names, sizeof(names), "%s", to);
	format(title, sizeof(title), "%s", subject);
	for (;;) {
		screen_begin(&s);
		row(&s, 0, FIELD_BRIGHT, "NEW MESSAGE");
		show_message(&s);
		row(&s, 3, FIELD_TEXT, "To");
		screen_field(&s, 3, 9, FIELD_INPUT_BRIGHT);
		screen_text(&s, names, strlen(names), 0, TO_WIDTH);
		screen_field(&s, 4, 75, FIELD_TEXT);
		row(&s, 5, FIELD_TEXT, "Subject");
		screen_field(&s, 5, 9, FIELD_INPUT_BRIGHT);
		screen_text(&s, title, strlen(title), 0, 65);
		screen_field(&s, 5, 75, FIELD_TEXT);
		row(&s, 7, FIELD_TEXT, again
		    ? "PF5 sends it. Enter edits the text again. PF3 keeps "
		      "the draft for later."
		    : "Press Enter to write the text with EDIT, and PF3 there "
		      "when it is finished.");
		row(&s, 8, FIELD_TEXT, "To write to several people, put "
		    "blanks between their names or addresses.");
		row(&s, 23, FIELD_TEXT, again
		    ? "Enter Edit text  PF3 Leave  PF5 Send"
		    : "Enter Edit text  PF3 Leave");
		screen_cursor(&s, names[0] ? 5 : 3, 10);
		screen_show(&s);
		in.latin = true;
		if (screen_read(&in) < 0)
			return;
		while (screen_next(&in, &at_row, &column, field,
				   sizeof(field))) {
			if (at_row == 3)
				format(names, sizeof(names), "%s", field);
			if (at_row == 5)
				format(title, sizeof(title), "%s", field);
		}
		if (in.key == KEY_PF(3)) {
			if (again)
				format(message, sizeof(message),
				       "The text is still in %s", draft);
			return;
		}
		if (in.key != KEY_ENTER && !(again && in.key == KEY_PF(5)))
			continue;

		/* What EDIT works on is only the text. */
		if (in.key == KEY_ENTER) {
			long result;

			if (!again) {
				int i = 0;

				d = dataset_open(draft, OPEN_OUTPUT,
						 FORMAT_VARIABLE, 0);
				/* Only the text, not the headers */
				while (quote && i < text_count && text[i][0])
					i++;
				if (d >= 0 && quote)
					put_record(d, line, format(line,
						sizeof(line), "%s wrote:",
						to));
				for (i++; d >= 0 && quote &&
					  i < text_count; i++) {
					size_t length = format(line,
						sizeof(line), "> ");

					length += utf8_from_latin(line +
						length, sizeof(line) - length,
						text[i]);
					put_record(d, line, length);
				}
				if (d < 0 || dataset_close(d, true) < 0) {
					format(message, sizeof(message),
					       "%s cannot be written", draft);
					continue;
				}
			}
			screen_end();
			result = task_attach("EDIT", draft, &ended);
			if (result >= 0)
				wait_for(&ended);
			again = true;
			continue;
		}
		{
			char outgoing[FULL_NAME_SIZE];
			long length = 0, result;
			int from = dataset_open(draft, OPEN_INPUT, 0, 0);

			format(outgoing, sizeof(outgoing), "%s.MAIL.OUT",
			       user);
			d = dataset_open(outgoing, OPEN_OUTPUT,
					 FORMAT_VARIABLE, 0);
			result = d < 0 ? d : from < 0 ? from : 0;
			if (result == 0)
				result = put_record(d, line, format(line,
					sizeof(line), "To: %s", names));
			utf8_from_latin(utf8, sizeof(utf8), title);
			if (result == 0)
				result = put_record(d, line, format(line,
					sizeof(line), "Subject: %s", utf8));
			if (result == 0 && quote && in_reply_to[0])
				result = put_record(d, line, format(line,
					sizeof(line), "In-Reply-To: %s",
					in_reply_to));
			if (result == 0 && quote && references[0])
				result = put_record(d, line, format(line,
					sizeof(line), "References: %s",
					references));
			if (result == 0)
				result = put_record(d, "", 0);
			while (result == 0 && (length = get_record(from,
					record, sizeof(record))) >= 0)
				result = put_record(d, record,
						    (size_t)length);
			if (from >= 0)
				dataset_close(from, false);
			if (d >= 0 && result == 0)
				result = dataset_close(d, true);
			else if (d >= 0)
				dataset_close(d, false);
			if (result < 0) {
				format(message, sizeof(message),
				       "Not sent: %s", error_text(result));
				continue;
			}
			if (!send(outgoing, message, sizeof(message)))
				continue;
			dataset_delete(outgoing);
			dataset_delete(draft);
			format(message, sizeof(message), "Sent to %s", names);
			if (strlen(names) > 70)
				format(message + 67, 4, "...");
			return;
		}
	}
}

/* To whom does a reply go, and about what? For its first line of names. */
static void prepare_reply(const struct entry *e, char *to, size_t to_size,
			  char *subject, size_t subject_size)
{
	static char value[HEADERS_SIZE], id[1000];
	const char *list = value;
	struct address a;
	size_t used = 0;

	to[0] = subject[0] = '\0';
	if (!(e->outside && message_header(raw, raw_length, "Reply-To", value,
					   sizeof(value)) && value[0]))
		message_header(raw, raw_length, "From", value, sizeof(value));
	while (address_next(&list, &a))
		if (a.address[0] && used + strlen(a.address) + 2 < to_size)
			used += format(to + used, to_size - used, "%s%s",
				       used ? " " : "", a.address);
	if (message_header(raw, raw_length, "Subject", value, sizeof(value))) {
		char clean[200];

		header_decode(clean, sizeof(clean), value);
		format(subject, subject_size, "%s%s",
		       mail_header(clean, "Re") ? "" : "Re: ", clean);
	}

	/* What it answers, and all that went before */
	in_reply_to[0] = references[0] = '\0';
	if (!message_header(raw, raw_length, "Message-ID", id, sizeof(id)) ||
	    !id[0])
		return;
	format(in_reply_to, sizeof(in_reply_to), "%s", id);
	if (!message_header(raw, raw_length, "References", value,
			    sizeof(value)))
		message_header(raw, raw_length, "In-Reply-To", value,
			       sizeof(value));
	/* If it gets too long, leave out the oldest. */
	list = value;
	while (strlen(list) + strlen(id) + 2 > 900) {
		while (*list && *list != ' ')
			list++;
		while (*list == ' ')
			list++;
		if (!*list)
			break;
	}
	format(references, sizeof(references), "%s%s%s", list,
	       *list ? " " : "", id);
}

/* Show one message. Returns true if it was deleted. */
static bool show_entry(struct entry *e)
{
	static struct screen s;
	static struct screen_input in;
	char line[COLUMNS + 1], to[TO_WIDTH + 1], subject[66];
	int top = 0;
	long result;

	show_all = false;
	result = load(e, 78);

	if (result < 0) {
		format(message, sizeof(message), "Message %d: %s", e->number,
		       error_text(result));
		return false;
	}
	mark_read(e);
	for (;;) {
		screen_begin(&s);
		format(line, sizeof(line), "MESSAGE %d   lines %d-%d of %d",
		       e->number, top + 1, top + PAGE + 2 < text_count
		       ? top + PAGE + 2 : text_count, text_count);
		row(&s, 0, FIELD_BRIGHT, line);
		if (message[0])
			show_message(&s);
		for (int i = 0; i < PAGE + 2; i++)
			row(&s, 2 + i, FIELD_TEXT, top + i < text_count
			    ? text[top + i] : "");
		row(&s, 23, FIELD_TEXT, "PF3 Back  PF5 Reply  PF6 Delete  "
		    "PF7/PF8 Up/Down  PF9 All of it");
		screen_cursor(&s, 0, 0);
		screen_show(&s);
		if (screen_read(&in) < 0)
			return false;
		switch ((int)in.key) {
		case KEY_PF(3):
			return false;
		case KEY_PF(5):
			if (show_all) {		/* quote what people read */
				show_all = false;
				top = 0;
				load(e, 78);
			}
			prepare_reply(e, to, sizeof(to), subject,
				      sizeof(subject));
			compose(to, subject, true);
			break;
		case KEY_PF(6):
			result = delete_entry(e);
			if (result == 0) {
				format(message, sizeof(message),
				       "Message %d deleted", e->number);
				return true;
			}
			format(message, sizeof(message), "Not deleted: %s",
			       error_text(result));
			break;
		case KEY_PF(9):
			show_all = !show_all;
			load(e, 78);
			top = 0;
			break;
		case KEY_PF(7):
			top = top > PAGE ? top - PAGE : 0;
			break;
		case KEY_PF(8):
		case KEY_ENTER:
			if (top + PAGE + 2 < text_count)
				top += PAGE;
			break;
		}
	}
}

/* The mailbox. S in front of a message shows it and D deletes it. */
static int show_mailbox(void)
{
	static struct screen s;
	static struct screen_input in;
	char line[COLUMNS + 1], field[COLUMNS + 1];
	int top = 0, at_row, column, show, deleted;

	for (;;) {
		if (!load_entries())
			return 12;
		if (top >= entry_count)
			top = entry_count > PAGE ? entry_count - PAGE : 0;
		screen_begin(&s);
		format(line, sizeof(line), "MAIL FOR %s   %d messages", user,
		       entry_count);
		row(&s, 0, FIELD_BRIGHT, line);
		show_message(&s);
		format(line, sizeof(line), "    %5s  %-11s  %-24s %s", "",
		       "DATE", "FROM", "SUBJECT");
		row(&s, 2, FIELD_TEXT, line);
		for (int i = 0; i < PAGE; i++) {
			const struct entry *e = &entries[top + i];

			if (top + i >= entry_count) {
				row(&s, 3 + i, FIELD_TEXT, "");
				continue;
			}
			screen_field(&s, 3 + i, 0, FIELD_INPUT_BRIGHT);
			screen_text(&s, "_", 1, 0, 1);
			screen_field(&s, 3 + i, 2, e->is_new ? FIELD_BRIGHT
							     : FIELD_TEXT);
			format(line, sizeof(line), "%c%5d  %-11s  %-24s %s",
			       e->is_new ? '*' : ' ', e->number, e->date,
			       e->from, e->subject);
			screen_text(&s, line, strlen(line), 0, 76);
		}
		row(&s, 22, FIELD_TEXT, "Type S to show or D to delete in "
		    "front of messages. * means new.");
		row(&s, 23, FIELD_TEXT, "PF3 Leave  PF5 New message  "
		    "PF7/PF8 Up/Down");
		screen_cursor(&s, 3, 1);
		screen_show(&s);
		if (screen_read(&in) < 0)
			return 12;

		show = deleted = 0;
		while (screen_next(&in, &at_row, &column, field,
				   sizeof(field))) {
			struct entry *e = &entries[top + at_row - 3];
			char what = upper(field[0]);

			if (at_row < 3 || top + at_row - 3 >= entry_count ||
			    what == '_' || what == ' ' || !what)
				continue;
			if (what == 'D') {
				if (delete_entry(e) == 0)
					deleted++;
			} else if (what == 'S') {
				show_entry(e);
				show++;
			} else {
				format(message, sizeof(message),
				       "Use S or D, not %c", what);
			}
		}
		if (deleted)
			format(message, sizeof(message), "%d deleted", deleted);
		switch ((int)in.key) {
		case KEY_PF(3):
			return 0;
		case KEY_PF(5):
			compose("", "", false);
			break;
		case KEY_PF(7):
			top = top > PAGE ? top - PAGE : 0;
			break;
		case KEY_PF(8):
			if (top + PAGE < entry_count)
				top += PAGE;
			break;
		case KEY_ENTER:
			/* Enter with the cursor on a message shows it. */
			if (!show && !deleted && in.row >= 3 &&
			    top + in.row - 3 < entry_count && !message[0])
				show_entry(&entries[top + in.row - 3]);
			break;
		}
	}
}

/* ---- The internet ----------------------------------------------------- */

static int save_part(const char *number, const char *which, const char *name)
{
	struct entry *e = find_entry(number);
	char full[FULL_NAME_SIZE], *data;
	long n, result;
	int d;

	if (!e || !parse_number(which, &n) || !name[0]) {
		say(e ? "Usage: MAIL SAVE number part dataset"
		      : "There is no message %s", number);
		return 8;
	}
	show_all = false;
	result = load(e, 78);
	if (result < 0 || n < 1 || n > part_count) {
		say("Message %s: %s", number, result < 0 ? error_text(result)
		    : "it does not have this part");
		return 8;
	}
	if (format(full, sizeof(full), "%s.%s", user, name) ==
	    sizeof(full) - 1) {
		say("%s: %s", name, error_text(-E_NAME));
		return 8;
	}
	make_upper(full);
	data = getmain(parts[n - 1].length + 1);
	result = data ? (long)part_decode(&parts[n - 1], data) : -E_LIMIT;
	d = result < 0 ? (int)result
		       : dataset_open(full, OPEN_OUTPUT, FORMAT_STREAM, 0);
	if (d >= 0) {
		n = result;
		for (long at = 0; at < n && result >= 0; at += 32000)
			result = put_record(d, data + at, (size_t)
				(n - at < 32000 ? n - at : 32000));
		if (result >= 0)
			result = dataset_close(d, true);
		else
			dataset_close(d, false);
	} else {
		result = d;
	}
	if (result < 0) {
		say("%s: %s", full, error_text(result));
		return 8;
	}
	say("%ld bytes written to %s", n, full);
	return 0;
}

/* Ask for a value. Enter keeps what there is, and "-" takes it away. */
static bool ask(const char *question, char *value, size_t size, bool hidden)
{
	char typed[256];
	long length;

	if (hidden)
		say("%s%s", question, value[0] ? " (Enter keeps the old one)"
						: "");
	else if (value[0])
		say("%s [%s]", question, value);
	else
		say("%s", question);
	length = hidden ? read_password(typed, sizeof(typed))
			: read_line(typed, sizeof(typed));
	if (length < 0)
		return false;
	if (!hidden)
		while (length > 0 && typed[length - 1] == ' ')
			typed[--length] = '\0';
	if (strcmp(typed, "-") == 0)
		value[0] = '\0';
	else if (length > 0)
		format(value, size, "%s", typed);
	memset(typed, 0, sizeof(typed));
	return true;
}

static bool ask_yes(const char *question, bool *value)
{
	char word[8];

	for (;;) {
		format(word, sizeof(word), "%s", *value ? "YES" : "NO");
		if (!ask(question, word, sizeof(word), false))
			return false;
		if (upper(word[0]) == 'Y' || upper(word[0]) == 'N') {
			*value = upper(word[0]) == 'Y';
			return true;
		}
	}
}

static bool ask_host(const char *question, char *host, size_t size,
		     long *port, long usual)
{
	char text[140];

	for (;;) {
		size_t used = 0;

		text[0] = '\0';
		if (host[0] && *port != usual)
			format(text, sizeof(text), "%s:%ld", host, *port);
		else
			format(text, sizeof(text), "%s", host);
		if (!ask(question, text, sizeof(text), false))
			return false;
		*port = usual;
		while (text[used] && text[used] != ':')
			used++;
		if (text[used]) {
			text[used] = '\0';
			if (!parse_number(text + used + 1, port) ||
			    *port < 1 || *port > 65535) {
				say("That is not a port");
				continue;
			}
		}
		format(host, size, "%s", text);
		return true;
	}
}

static int set_up(void)
{
	static struct mail_account a;
	long result = mail_account_load(user, &a);
	bool good;

	if (result < 0 && result != -E_NOT_FOUND) {
		say("MAIL: %s", error_text(result));
		return 8;
	}
	if (result < 0)
		a.encrypt = true;	/* unless one decides otherwise */
	say("This is for mail to and from the internet, through a provider.");
	say("Enter keeps what is in brackets, and - takes it away.");
	do {
		if (!ask("Your address, such as me@example.org:", a.address,
			 sizeof(a.address), false))
			return 8;
		good = address_valid(a.address);
		if (!good)
			say("That is not a proper address");
	} while (!good);
	if (!ask("Your name, as others will see it:", a.name, sizeof(a.name),
		 false) ||
	    !ask_yes("Insist on encrypted connections?", &a.encrypt))
		return 8;
	if (!a.encrypt)
		say("Then your password and your mail may be open to others!");
	if (!ask_host("Server for sending (SMTP), host or host:port:", a.smtp,
		      sizeof(a.smtp), &a.smtp_port, a.encrypt ? 465 : 587) ||
	    !ask_host("Server for collecting (POP3), host or host:port:",
		      a.pop3, sizeof(a.pop3), &a.pop3_port,
		      a.encrypt ? 995 : 110) ||
	    !ask("User name there:", a.user, sizeof(a.user), false) ||
	    !ask("Password there:", a.password, sizeof(a.password), true))
		return 8;
	if (a.encrypt) {
		a.clear = false;
	} else {
		say("If a connection is not encrypted, good servers let us "
		    "prove the");
		say("password without sending it. Others want it in the open. "
		    "Allow that");
		say("only if the server is on a network that you trust.");
		if (!ask_yes("May the password be sent unencrypted?",
			     &a.clear))
			return 8;
	}
	if (!ask_yes("Leave collected mail on the server as well?", &a.keep))
		return 8;
	result = mail_account_save(user, &a);
	memset(&a, 0, sizeof(a));
	if (result < 0) {
		say("MAIL: %s", error_text(result));
		return 8;
	}
	say("Saved. MAIL CHECK tries it");
	return 0;
}

/* Say something after a label of 12 columns, on as many lines as it needs. */
static void say_long(const char *label, const char *words)
{
	size_t left = strlen(words), width = 66;

	do {
		char piece[67];
		size_t n = left;

		if (n > width) {
			for (n = width; n > 0 && words[n] != ' '; n--)
				;
			if (n == 0)
				n = width;
		}
		format(piece, n + 1, "%s", words);
		say("%-12s%s", label, piece);
		label = "";
		words += n;
		left -= n;
		while (*words == ' ') {
			words++;
			left--;
		}
	} while (left > 0);
}

/* Say how it went the last time: lines with SENT or COLLECTED. */
static int say_status(char *line)
{
	int code = 0;

	while (*line) {
		char *next = line;

		while (*next && *next != '\n')
			next++;
		if (*next)
			*next++ = '\0';
		if (memcmp(line, "SENT ", 5) == 0 && line[5]) {
			say_long("Sending", line + 5);
			code = memcmp(line + 23, "OK", 2) ? 4 : code;
		} else if (memcmp(line, "COLLECTED ", 10) == 0 && line[10]) {
			say_long("Collecting", line + 10);
			code = memcmp(line + 28, "OK", 2) ? 4 : code;
		} else if (memcmp(line, "The ", 4) == 0) {
			say("%s", line);
			code = 8;
		}
		line = next;
	}
	return code;
}

static int check(void)
{
	char answer[700];
	long result;

	say("Exchanging mail");
	result = call_service("POST", "CHECK", 5, answer, sizeof(answer) - 1);
	if (result < 0) {
		say("MAIL: %s", result == -E_NOT_FOUND
		    ? "use MAIL SETUP first" : error_text(result));
		return 8;
	}
	answer[result] = '\0';
	return say_status(answer);
}

static int list_queue(void)
{
	char name[FULL_NAME_SIZE] = "", line[1100];
	struct dataset_info info;
	int d, waiting = 0;
	long length;

	while (mail_queue_next(user, 'Q', name, &info)) {
		char number[12];

		format(number, sizeof(number), "%5ld",
		       mail_queue_number(name));
		d = dataset_open(name, OPEN_INPUT, 0, 0);
		if (d < 0)
			continue;
		waiting++;
		while ((length = get_record(d, line, sizeof(line) - 1)) > 0) {
			line[length < 1099 ? length : 1099] = '\0';
			if (memcmp(line, "TO ", 3) == 0)
				say_long(number, line);
			if (memcmp(line, "WHY ", 4) == 0)
				say_long("", line + 4);
		}
		dataset_close(d, false);
	}
	if (!waiting)
		say("Nothing waits to be sent");
	format(name, sizeof(name), "%s.MAIL.STATUS", user);
	d = dataset_open(name, OPEN_INPUT, 0, 0);
	while (d >= 0 &&
	       (length = get_record(d, line, sizeof(line) - 1)) >= 0) {
		line[length < 1099 ? length : 1099] = '\0';
		say_status(line);
	}
	if (d >= 0)
		dataset_close(d, false);
	return 0;
}

static int cancel(const char *number)
{
	char name[FULL_NAME_SIZE];
	long n, result = -E_NOT_FOUND;

	if (parse_number(number, &n) && n > 0 && n <= 99999) {
		format(name, sizeof(name), "%s.MAIL.QUEUE(Q%05ld)", user, n);
		result = dataset_delete(name);
	}
	if (result < 0)
		say("%s: %s", number, error_text(result));
	else
		say("Cancelled");
	return result < 0 ? 8 : 0;
}

/* ---- Start ----------------------------------------------------------- */

/* Take the next word, and step past the blanks after it. */
static void take(const char **from, char *to, size_t size)
{
	size_t length = 0;

	for (; **from && **from != ' '; (*from)++)
		if (length + 1 < size)
			to[length++] = **from;
	to[length] = '\0';
	while (**from == ' ')
		(*from)++;
}

int program(const char *parameter)
{
	struct screen s;
	char word[80], name[ADDRESS_SIZE];
	const char *rest = parameter;
	int code;

	session_user(user);
	format(draft, sizeof(draft), "%s.MAIL.DRAFT", user);
	take(&rest, word, sizeof(word));
	make_upper(word);
	if (strcmp(word, "READ") == 0)
		return read_lines(rest);
	if (strcmp(word, "DELETE") == 0) {
		struct entry *e = find_entry(rest);
		long result = e ? delete_entry(e) : -E_NOT_FOUND;

		if (result < 0)
			say("Message %s: %s", rest, error_text(result));
		return result < 0 ? 8 : 0;
	}
	if (strcmp(word, "SAVE") == 0) {
		char number[8];

		take(&rest, number, sizeof(number));
		take(&rest, name, sizeof(name));
		return save_part(number, name, rest);
	}
	if (strcmp(word, "SETUP") == 0 && !*rest)
		return set_up();
	if (strcmp(word, "CHECK") == 0 && !*rest)
		return check();
	if (strcmp(word, "QUEUE") == 0 && !*rest)
		return list_queue();
	if (strcmp(word, "CANCEL") == 0 && *rest)
		return cancel(rest);
	if (strcmp(word, "SEND") == 0) {
		take(&rest, name, sizeof(name));
		if (!name[0]) {
			say("Usage: MAIL SEND user subject");
			return 8;
		}
		return send_input(name, rest);
	}

	/* Is this a terminal that can show a whole screen? */
	screen_begin(&s);
	have_screen = screen_show(&s) == 0;
	if (!have_screen)
		return parameter[0] ? write_lines(parameter) : list_lines();
	if (parameter[0]) {
		compose(parameter, "", false);
		code = 0;
	} else {
		code = show_mailbox();
	}
	screen_end();
	if (message[0])
		say("%s", message);
	return code;
}

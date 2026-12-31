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
 *
 * On a 3270 the first two use the whole screen, and the text is written
 * with EDIT. Elsewhere everything is line by line.
 */
#include <tims/mailbox.h>
#include <tims/screen.h>

#define PAGE		19
#define TEXT_LINES	2000

struct entry {
	int number;
	bool is_new;
	char from[24], subject[40], date[13];
};

static char user[9], draft[FULL_NAME_SIZE], message[COLUMNS];
static struct entry *entries;
static int entry_count;
static char **text;
static int text_count;
static bool have_screen;

/* ---- Messages -------------------------------------------------------- */

static void message_name(const struct entry *e, char *name)
{
	format(name, FULL_NAME_SIZE, "%s.MAIL.INBOX(%c%05d)", user,
	       e->is_new ? 'N' : 'M', e->number);
}

/* Read a message into text[]. Lines wider than the screen are folded. */
static long load(const struct entry *e, int width)
{
	static char *arena;
	static char line[RECORD_MAX];
	char name[FULL_NAME_SIZE], *to;
	long length;
	int d;

	if (!arena)
		arena = getmain(TEXT_LINES * 160UL);
	if (!text)
		text = getmain(TEXT_LINES * sizeof(*text));
	if (!arena || !text)
		return -E_LIMIT;
	message_name(e, name);
	d = dataset_open(name, OPEN_INPUT, 0, 0);
	if (d < 0)
		return d;
	to = arena;
	text_count = 0;
	while ((length = get_record(d, line, sizeof(line))) >= 0 &&
	       text_count < TEXT_LINES) {
		long at = 0;

		do {
			long part = length - at;

			if (part > width) {
				/* Break at a blank if there is one. */
				for (part = width; part > 0 &&
						   line[at + part] != ' '; )
					part--;
				if (part == 0)
					part = width;
			}
			text[text_count++] = to;
			memcpy(to, line + at, (size_t)part);
			to += part;
			*to++ = '\0';
			at += part;
			if (at < length && line[at] == ' ')
				at++;
		} while (at < length && text_count < TEXT_LINES);
	}
	dataset_close(d, false);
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

/* List the mailbox, the newest message first. */
static bool load_entries(void)
{
	char name[FULL_NAME_SIZE] = "", line[256];
	struct dataset_info info;

	if (!entries)
		entries = getmain(INBOX_MAX * sizeof(*entries));
	if (!entries)
		return false;
	entry_count = 0;
	while (entry_count < INBOX_MAX && mailbox_next(user, name, &info)) {
		struct entry e = { .from = "?", .subject = "(no subject)" };
		const char *value;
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
		while ((length = get_record(d, line, sizeof(line) - 1)) > 0) {
			line[length < 255 ? length : 255] = '\0';
			value = mail_header(line, "From");
			if (value)
				format(e.from, sizeof(e.from), "%s", value);
			value = mail_header(line, "Subject");
			if (value && *value)
				format(e.subject, sizeof(e.subject), "%s",
				       value);
		}
		dataset_close(d, false);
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

static int list_lines(void)
{
	if (!load_entries())
		return 12;
	if (entry_count == 0) {
		say("You have no mail");
		return 0;
	}
	say("  %5s  %-11s  %-16s %s", "", "DATE", "FROM", "SUBJECT");
	for (int i = 0; i < entry_count; i++)
		say("%c %5d  %-11s  %-16s %s", entries[i].is_new ? '*' : ' ',
		    entries[i].number, entries[i].date, entries[i].from,
		    entries[i].subject);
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
		say("%s", text[i][0] ? text[i] : " ");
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
static void compose(const char *to, const char *subject, int quote)
{
	static struct screen s;
	static struct screen_input in;
	static char record[RECORD_MAX];
	char names[66], title[66], field[COLUMNS + 1], line[256];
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
		screen_text(&s, names, strlen(names), 0, 65);
		screen_field(&s, 3, 75, FIELD_TEXT);
		row(&s, 4, FIELD_TEXT, "Subject");
		screen_field(&s, 4, 9, FIELD_INPUT_BRIGHT);
		screen_text(&s, title, strlen(title), 0, 65);
		screen_field(&s, 4, 75, FIELD_TEXT);
		row(&s, 6, FIELD_TEXT, again
		    ? "PF5 sends it. Enter edits the text again. PF3 keeps "
		      "the draft for later."
		    : "Press Enter to write the text with EDIT, and PF3 there "
		      "when it is finished.");
		row(&s, 7, FIELD_TEXT, "To write to several users, put blanks "
		    "between their names.");
		row(&s, 23, FIELD_TEXT, again
		    ? "Enter Edit text  PF3 Leave  PF5 Send"
		    : "Enter Edit text  PF3 Leave");
		screen_cursor(&s, names[0] ? 4 : 3, 10);
		screen_show(&s);
		if (screen_read(&in) < 0)
			return;
		while (screen_next(&in, &at_row, &column, field,
				   sizeof(field))) {
			if (at_row == 3)
				format(names, sizeof(names), "%s", field);
			if (at_row == 4)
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
				d = dataset_open(draft, OPEN_OUTPUT,
						 FORMAT_VARIABLE, 0);
				for (int i = 0; d >= 0 && quote &&
						i < text_count; i++) {
					size_t length = format(line,
						sizeof(line), "> %s", text[i]);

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
			if (result == 0)
				result = put_record(d, line, format(line,
					sizeof(line), "Subject: %s", title));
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
			return;
		}
	}
}

static const char *find_header(const char *header)
{
	for (int i = 0; i < text_count && text[i][0]; i++) {
		const char *value = mail_header(text[i], header);

		if (value)
			return value;
	}
	return "";
}

/* Show one message. Returns true if it was deleted. */
static bool show_entry(struct entry *e)
{
	static struct screen s;
	static struct screen_input in;
	char line[COLUMNS + 1], to[66], subject[66];
	int top = 0;
	long result = load(e, 78);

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
		    "PF7/PF8 Up/Down");
		screen_cursor(&s, 0, 0);
		screen_show(&s);
		if (screen_read(&in) < 0)
			return false;
		switch ((int)in.key) {
		case KEY_PF(3):
			return false;
		case KEY_PF(5):
			format(to, sizeof(to), "%s", find_header("From"));
			format(subject, sizeof(subject), "%s%s",
			       mail_header(find_header("Subject"), "Re")
			       ? "" : "Re: ", find_header("Subject"));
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
		format(line, sizeof(line), "    %5s  %-11s  %-16s %s", "",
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
			format(line, sizeof(line), "%c%5d  %-11s  %-16s %s",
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
	char word[80], name[80];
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

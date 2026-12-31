/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * MAILER: the service that delivers mail. See include/tims/mailbox.h.
 *
 * The only request is "SEND dataset". The sender's dataset is read with
 * the sender's rights, and each copy is written with those of the user
 * who gets it.
 */
#include <tims/mailbox.h>

#define RECIPIENTS_MAX	50
#define LINES_MAX	5000

static char request[MESSAGE_MAX + 1], reply[256];
static char recipients[RECIPIENTS_MAX][MEMBER_NAME_MAX + 1];
static int recipient_count;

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

/* Add the names in a To header. Returns 0, or explains in reply. */
static long add_recipients(const char *list)
{
	char name[64];

	for (;;) {
		size_t length = 0;
		int i;

		while (*list == ' ' || *list == ',')
			list++;
		if (!*list)
			return 0;
		for (; *list && *list != ' ' && *list != ','; list++)
			if (length + 1 < sizeof(name))
				name[length++] = upper(*list);
		name[length] = '\0';
		for (i = 0; name[i] && name[i] != '@'; i++)
			;
		if (name[i])
			return (long)format(reply, sizeof(reply), "%s: mail to "
					    "other systems is not possible yet",
					    name);
		if (length > MEMBER_NAME_MAX || !user_exists(name))
			return (long)format(reply, sizeof(reply),
					    "%s: there is no such user", name);
		for (i = 0; i < recipient_count; i++)
			if (strcmp(recipients[i], name) == 0)
				break;
		if (i < recipient_count)
			continue;
		if (recipient_count == RECIPIENTS_MAX)
			return (long)format(reply, sizeof(reply),
					    "Too many recipients");
		memcpy(recipients[recipient_count++], name, length + 1);
	}
}

/* Find a free place in a mailbox. We are acting for its owner. */
static int next_number(const char *user)
{
	char name[FULL_NAME_SIZE] = "";
	struct dataset_info info;
	int last = 0, count = 0, number;
	bool is_new;

	while (mailbox_next(user, name, &info)) {
		number = mailbox_number(name, &is_new);
		if (number > last)
			last = number;
		count++;
	}
	return count >= INBOX_MAX || last >= 99999 ? 0 : last + 1;
}

/* Copy the message to one user. */
static long deliver(const char *sender, const char *from, const char *to,
		    const char *date)
{
	static char line[RECORD_MAX];
	char name[FULL_NAME_SIZE];
	bool headers = true;
	long length, result;
	int in, out, number;

	act_for(to);
	number = next_number(to);
	if (!number)
		return (long)format(reply, sizeof(reply),
				    "%s's mailbox is full", to);
	format(name, sizeof(name), "%s.MAIL.INBOX(N%05d)", to, number);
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
		if (headers && (mail_header(line, "From") ||
				mail_header(line, "Sender") ||
				mail_header(line, "Date")))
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
	if (result < 0)
		return (long)format(reply, sizeof(reply), "%s: %s", to,
				    error_text(result));
	return 0;
}

/* Returns the length of an explanation in reply, or 0 if all is well. */
static long send(const char *sender, const char *from)
{
	static char line[RECORD_MAX];
	char subject[60] = "", date[40], notice[121];
	struct dataset_info info;
	long length, result;
	int d;

	recipient_count = 0;
	act_for(sender);
	result = dataset_info(from, &info);
	d = result < 0 ? (int)result : dataset_open(from, OPEN_INPUT, 0, 0);
	act_for("");
	if (d < 0)
		return (long)format(reply, sizeof(reply), "%s: %s", from,
				    error_text(d));
	result = 0;
	if (info.format == FORMAT_STREAM || info.records > LINES_MAX) {
		dataset_close(d, false);
		return (long)format(reply, sizeof(reply),
				    "%s is not a message, or is too long",
				    from);
	}
	while (result == 0 &&
	       (length = get_record(d, line, sizeof(line) - 1)) > 0) {
		const char *value;

		line[length] = '\0';
		value = mail_header(line, "To");
		if (!value)
			value = mail_header(line, "Cc");
		if (value)
			result = add_recipients(value);
		value = mail_header(line, "Subject");
		if (value)
			format(subject, sizeof(subject), "%s", value);
	}
	dataset_close(d, false);
	if (result == 0 && recipient_count == 0)
		result = (long)format(reply, sizeof(reply),
				      "The message is not addressed to anyone");
	mail_date(date, sizeof(date));
	for (int i = 0; i < recipient_count && result == 0; i++) {
		result = deliver(sender, from, recipients[i], date);
		if (result)
			break;
		format(notice, sizeof(notice), "Mail from %s: %s", sender,
		       subject);
		SVC(SVC_NOTIFY, recipients[i], notice, 0);
	}
	return result;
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

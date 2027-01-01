/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include <tims/mailbox.h>

/* The next member of a library, in order of name */
static bool member_next(const char *user, const char *which, char *name,
			struct dataset_info *info)
{
	char library[FULL_NAME_SIZE];
	size_t length;

	length = format(library, sizeof(library), "%s.MAIL.%s(", user, which);
	if (!name[0]) {
		memcpy(name, library, length);
		name[length - 1] = '\0';
	}
	if (dataset_next(name, info) < 0 ||
	    memcmp(info->name, library, length) != 0)
		return false;
	memcpy(name, info->name, FULL_NAME_SIZE);
	return true;
}

bool mailbox_next(const char *user, char *name, struct dataset_info *info)
{
	return member_next(user, "INBOX", name, info);
}

static const char *member_of(const char *name)
{
	while (*name && *name != '(')
		name++;
	return *name ? name + 1 : name;
}

bool mail_queue_next(const char *user, char letter, char *name,
		     struct dataset_info *info)
{
	while (member_next(user, "QUEUE", name, info))
		if (*member_of(name) == letter)
			return true;
	return false;
}

long mail_queue_number(const char *name)
{
	char digits[6];
	long number;

	format(digits, sizeof(digits), "%s", member_of(name) + 1);
	return parse_number(digits, &number) ? number : 0;
}

int mailbox_number(const char *name, bool *is_new)
{
	char digits[MEMBER_NAME_MAX + 1];
	size_t length = 0;
	long number;

	while (*name && *name != '(')
		name++;
	if (!*name || (name[1] != 'N' && name[1] != 'M'))
		return 0;
	*is_new = name[1] == 'N';
	for (name += 2; *name && *name != ')' && length < MEMBER_NAME_MAX;)
		digits[length++] = *name++;
	digits[length] = '\0';
	return parse_number(digits, &number) ? (int)number : 0;
}

int mailbox_count(const char *user, bool only_new)
{
	char name[FULL_NAME_SIZE] = "";
	struct dataset_info info;
	bool is_new;
	int count = 0;

	while (mailbox_next(user, name, &info))
		if (mailbox_number(name, &is_new) && (is_new || !only_new))
			count++;
	return count;
}

const char *mail_header(const char *line, const char *header)
{
	for (; *header; header++, line++)
		if (upper(*line) != upper(*header))
			return NULL;
	if (*line++ != ':')
		return NULL;
	while (*line == ' ' || *line == '\t')
		line++;
	return line;
}

void mailbox_draft_name(const char *user, char writer, char *name)
{
	format(name, FULL_NAME_SIZE, "%s.MAIL.INBOX(T%c)", user, writer);
}

long mailbox_store(const char *user, char writer)
{
	char from[FULL_NAME_SIZE], name[FULL_NAME_SIZE];
	struct dataset_info info;
	long result = -E_EXISTS;
	bool is_new;

	mailbox_draft_name(user, writer, from);
	for (int attempt = 0; attempt < 10 && result == -E_EXISTS;
	     attempt++) {
		int last = 0, count = 0;

		name[0] = '\0';
		while (mailbox_next(user, name, &info)) {
			int number = mailbox_number(name, &is_new);

			if (number > last)
				last = number;
			count++;
		}
		if (count > INBOX_MAX || last >= 99999)
			result = -E_LIMIT;
		else
			result = 0;
		if (result == 0) {
			format(name, sizeof(name), "%s.MAIL.INBOX(N%05d)",
			       user, last + 1);
			result = dataset_rename(from, name);
		}
	}
	if (result < 0)
		dataset_delete(from);
	return result;
}

/* ---- Accounts --------------------------------------------------------- */

/* A line is a word and its value. Returns the value if the word is right. */
static const char *value_for(const char *line, const char *word)
{
	for (; *word; word++, line++)
		if (upper(*line) != *word)
			return NULL;
	if (*line && *line != ' ')
		return NULL;
	while (*line == ' ')
		line++;
	return line;
}

/* host or host:port */
static void take_host(const char *value, char *host, size_t size, long *port)
{
	size_t used = 0;

	for (; *value && *value != ':'; value++)
		if (used + 1 < size)
			host[used++] = *value;
	host[used] = '\0';
	if (*value && !parse_number(value + 1, port))
		*port = 0;
}

long mail_account_load(const char *user, struct mail_account *a)
{
	char name[FULL_NAME_SIZE], line[300];
	const char *v;
	long length;
	int d;

	memset(a, 0, sizeof(*a));
	a->smtp_port = 587;		/* submission: RFC 6409 */
	a->pop3_port = 110;		/* RFC 1939 */
	a->keep = true;
	format(name, sizeof(name), "%s.MAIL.ACCOUNT", user);
	d = dataset_open(name, OPEN_INPUT, 0, 0);
	if (d < 0)
		return d;
	while ((length = get_record(d, line, sizeof(line) - 1)) >= 0) {
		line[length < 299 ? length : 299] = '\0';
		if ((v = value_for(line, "ADDRESS")))
			format(a->address, sizeof(a->address), "%s", v);
		else if ((v = value_for(line, "NAME")))
			format(a->name, sizeof(a->name), "%s", v);
		else if ((v = value_for(line, "SMTP")))
			take_host(v, a->smtp, sizeof(a->smtp), &a->smtp_port);
		else if ((v = value_for(line, "POP3")))
			take_host(v, a->pop3, sizeof(a->pop3), &a->pop3_port);
		else if ((v = value_for(line, "USER")))
			format(a->user, sizeof(a->user), "%s", v);
		else if (memcmp(line, "PASSWORD ", 9) == 0)
			format(a->password, sizeof(a->password), "%s",
			       line + 9);	/* may begin with blanks */
		else if ((v = value_for(line, "ENCRYPT")))
			a->encrypt = upper(*v) == 'Y';
		else if ((v = value_for(line, "CLEARTEXT")))
			a->clear = upper(*v) == 'Y';
		else if ((v = value_for(line, "KEEP")))
			a->keep = upper(*v) != 'N';
	}
	dataset_close(d, false);
	memset(line, 0, sizeof(line));
	return 0;
}

long mail_account_save(const char *user, const struct mail_account *a)
{
	char name[FULL_NAME_SIZE], line[300];
	long result = 0;
	int d;

	format(name, sizeof(name), "%s.MAIL.ACCOUNT", user);
	d = dataset_open(name, OPEN_OUTPUT, FORMAT_VARIABLE, 0);
	if (d < 0)
		return d;
	for (int i = 0; i < 9 && result >= 0; i++) {
		size_t length = 0;

		switch (i) {
		case 0:
			length = format(line, sizeof(line), "ADDRESS %s",
					a->address);
			break;
		case 1:
			length = format(line, sizeof(line), "NAME %s",
					a->name);
			break;
		case 2:
			length = format(line, sizeof(line), "SMTP %s:%ld",
					a->smtp, a->smtp_port);
			break;
		case 3:
			length = format(line, sizeof(line), "POP3 %s:%ld",
					a->pop3, a->pop3_port);
			break;
		case 4:
			length = format(line, sizeof(line), "USER %s",
					a->user);
			break;
		case 5:
			length = format(line, sizeof(line), "PASSWORD %s",
					a->password);
			break;
		case 6:
			length = format(line, sizeof(line), "CLEARTEXT %s",
					a->clear ? "YES" : "NO");
			break;
		case 7:
			length = format(line, sizeof(line), "KEEP %s",
					a->keep ? "YES" : "NO");
			break;
		case 8:
			length = format(line, sizeof(line), "ENCRYPT %s",
					a->encrypt ? "YES" : "NO");
			break;
		}
		result = put_record(d, line, length);
	}
	memset(line, 0, sizeof(line));
	if (result < 0) {
		dataset_close(d, false);
		return result;
	}
	return dataset_close(d, true);
}

void mail_options_load(struct mail_options *o)
{
	char line[200];
	const char *v;
	long length, n;
	int d = dataset_open("SYSTEM.MAIL", OPEN_INPUT, 0, 0);

	memset(o, 0, sizeof(*o));
	o->retry = 30;
	o->give_up = 5;
	o->collect = 10;
	o->largest = 4096;
	if (d < 0)
		return;
	while ((length = get_record(d, line, sizeof(line) - 1)) >= 0) {
		line[length < 199 ? length : 199] = '\0';
		while (length > 0 && length < 199 && line[length - 1] == ' ')
			line[--length] = '\0';
		if ((v = value_for(line, "HOST")))
			format(o->host, sizeof(o->host), "%s", v);
		else if ((v = value_for(line, "RETRY")) && parse_number(v, &n))
			o->retry = n;
		else if ((v = value_for(line, "GIVEUP")) &&
			 parse_number(v, &n))
			o->give_up = n;
		else if ((v = value_for(line, "COLLECT")) &&
			 parse_number(v, &n))
			o->collect = n > 0 ? n : 1;
		else if ((v = value_for(line, "LARGEST")) &&
			 parse_number(v, &n))
			o->largest = n;
	}
	dataset_close(d, false);
}

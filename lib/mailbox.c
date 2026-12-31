/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include <tims/mailbox.h>

bool mailbox_next(const char *user, char *name, struct dataset_info *info)
{
	char library[FULL_NAME_SIZE];
	size_t length;

	length = format(library, sizeof(library), "%s.MAIL.INBOX(", user);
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

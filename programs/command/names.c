/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "command.h"

/*
 * A name is complete if its first qualifier is SYSTEM or a user.
 * Otherwise the user's own name goes in front.
 */
bool complete_name(const char *typed, char *full)
{
	char first[MEMBER_NAME_MAX + 1];
	size_t length = strlen(typed), at = 0, i;
	bool complete = false;

	for (i = 0; typed[i] && typed[i] != '.' && typed[i] != '('; i++)
		if (i < MEMBER_NAME_MAX)
			first[i] = upper(typed[i]);
	if (i > 0 && i <= MEMBER_NAME_MAX) {
		first[i] = '\0';
		complete = strcmp(first, "SYSTEM") == 0 ||
			   strcmp(first, user) == 0 || user_exists(first);
	}
	if (!complete)
		at = strlen(user) + 1;
	if (length == 0 || at + length >= FULL_NAME_SIZE)
		return false;
	if (!complete) {
		memcpy(full, user, at - 1);
		full[at - 1] = '.';
	}
	memcpy(full + at, typed, length + 1);
	make_upper(full);
	return true;
}

/* An asterisk stands for any characters, or none. */
bool matches(const char *pattern, const char *name)
{
	for (; *pattern != '*'; pattern++, name++) {
		if (*pattern != *name)
			return false;
		if (*name == '\0')
			return true;
	}
	do {
		if (matches(pattern + 1, name))
			return true;
	} while (*name++);
	return false;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Users and passwords. Each user is a member of SYSTEM.USERS, which only
 * trusted programs may read, with two records:
 *     PASSWORD n salt hash
 *     PRIVILEGES name ...
 */
#include "command.h"

#define SCRYPT_N	2048
#define PASSWORD_MIN	8
#define TRIES		3

struct profile {
	unsigned long n;
	uint8_t salt[16], hash[32];
	unsigned int privileges;
};

static const struct {
	const char *name;
	unsigned int bit;
} privilege_names[] = {
	{ "OPERATOR", PRIVILEGE_OPERATOR },
	{ "USERADM", PRIVILEGE_USERADM },
	{ "STORAGE", PRIVILEGE_STORAGE },
	{ "AUDIT", PRIVILEGE_AUDIT },
};

#define PRIVILEGES (sizeof(privilege_names) / sizeof(privilege_names[0]))

static bool profile_name(const char *name, char *full)
{
	if (strlen(name) == 0 || strlen(name) > MEMBER_NAME_MAX)
		return false;
	format(full, FULL_NAME_SIZE, "SYSTEM.USERS(%s)", name);
	return true;
}

bool user_exists(const char *name)
{
	char full[FULL_NAME_SIZE];
	struct dataset_info info;

	bool found;

	user_list_access(true);
	found = profile_name(name, full) && dataset_info(full, &info) == 0;
	user_list_access(false);
	return found;
}

static void to_hex(char *to, const uint8_t *from, size_t length)
{
	for (size_t i = 0; i < length; i++)
		format(to + 2 * i, 3, "%02x", from[i]);
}

static bool from_hex(uint8_t *to, const char *from, size_t length)
{
	if (strlen(from) != 2 * length)
		return false;
	for (size_t i = 0; i < 2 * length; i++) {
		char c = upper(from[i]);
		int digit = c >= '0' && c <= '9' ? c - '0' :
			    c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;

		if (digit < 0)
			return false;
		to[i / 2] = (uint8_t)(to[i / 2] << 4 | digit);
	}
	return true;
}

static bool read_profile(const char *name, struct profile *profile)
{
	char full[FULL_NAME_SIZE], line[LINE_MAX], *word[WORDS_MAX];
	bool good = false;
	long length, n;
	int d, count, i;

	memset(profile, 0, sizeof(*profile));
	if (!profile_name(name, full))
		return false;
	user_list_access(true);
	d = dataset_open(full, OPEN_INPUT, 0, 0);
	user_list_access(false);
	if (d < 0)
		return false;
	while ((length = get_record(d, line, sizeof(line) - 1)) >= 0) {
		if ((size_t)length > sizeof(line) - 1)
			break;
		line[length] = '\0';
		count = split_words(line, word, WORDS_MAX);
		if (count == 4 && strcmp(word[0], "PASSWORD") == 0) {
			good = parse_number(word[1], &n) &&
			       from_hex(profile->salt, word[2], 16) &&
			       from_hex(profile->hash, word[3], 32);
			profile->n = (unsigned long)n;
		} else if (count > 0 && strcmp(word[0], "PRIVILEGES") == 0) {
			while (--count > 0)
				for (i = 0; i < (int)PRIVILEGES; i++)
					if (strcmp(word[count],
						   privilege_names[i].name)
					    == 0)
						profile->privileges |=
							privilege_names[i].bit;
		}
	}
	dataset_close(d, false);
	return good && profile->n >= 2 && (profile->n & (profile->n - 1)) == 0;
}

static long write_profile(const char *name, const char *password,
			  unsigned int bits)
{
	/* The clock and the name make a salt that is never used twice. */
	struct { unsigned long time; char name[8]; } salt = { clock_now(), "" };
	char full[FULL_NAME_SIZE], line[LINE_MAX], hex[33], hash_hex[65];
	uint8_t hash[32];
	size_t length;
	long result;
	int d;

	memcpy(salt.name, name, strlen(name));
	if (!profile_name(name, full))
		return -E_NAME;
	if (!scrypt(password, strlen(password), (uint8_t *)&salt,
		    sizeof(salt), SCRYPT_N, hash))
		return -E_LIMIT;
	user_list_access(true);
	d = dataset_open(full, OPEN_OUTPUT, FORMAT_VARIABLE, 0);
	user_list_access(false);
	if (d < 0)
		return d;
	to_hex(hex, (uint8_t *)&salt, sizeof(salt));
	to_hex(hash_hex, hash, sizeof(hash));
	length = format(line, sizeof(line), "PASSWORD %d %s %s", SCRYPT_N,
			hex, hash_hex);
	result = put_record(d, line, length);
	length = format(line, sizeof(line), "PRIVILEGES");
	for (int i = 0; i < (int)PRIVILEGES; i++)
		if (bits & privilege_names[i].bit)
			length += format(line + length, sizeof(line) - length,
					 " %s", privilege_names[i].name);
	if (result >= 0)
		result = put_record(d, line, length);
	return result < 0 ? result : dataset_close(d, true);
}

static bool password_right(const char *name, const char *password,
			   struct profile *profile)
{
	uint8_t hash[32], difference = 0;
	bool known = read_profile(name, profile);

	/* Take as long for an unknown user, so that nobody can tell. */
	if (!known)
		profile->n = SCRYPT_N;
	if (!scrypt(password, strlen(password), profile->salt,
		    sizeof(profile->salt), profile->n, hash))
		return false;
	for (int i = 0; i < 32; i++)
		difference |= hash[i] ^ profile->hash[i];
	return known && difference == 0;
}

static bool any_users(void)
{
	struct dataset_info info;

	bool found;

	user_list_access(true);
	found = dataset_next("SYSTEM.USERS", &info) == 0 &&
		memcmp(info.name, "SYSTEM.USERS(", 13) == 0;
	user_list_access(false);
	return found;
}

static bool good_user_name(const char *name)
{
	/* Words that people will want to begin dataset names with */
	static const char *const reserved[] = {
		"SYSTEM", "SOURCE", "PROGRAMS", "EXEC", "MAIL", "POST", "JOBS", "TEXT",
		"DATA", "TEST", "USERS", "USER", "INPUT", "OUTPUT", "CONSOLE",
		"SPOOL", "NETWORK", "LISTING", "NOTES", "BACKUP", "TEMP",
		"PUBLIC", "SHARED", "READ", "SEND", "LIST", "DELETE", "REPLY",
	};
	size_t length = strlen(name);

	if (length == 0 || length > MEMBER_NAME_MAX || name[0] < 'A' ||
	    name[0] > 'Z')
		return false;
	for (const char *p = name; *p; p++)
		if (!(*p >= 'A' && *p <= 'Z') && !(*p >= '0' && *p <= '9'))
			return false;
	for (size_t i = 0; i < sizeof(reserved) / sizeof(reserved[0]); i++)
		if (strcmp(name, reserved[i]) == 0)
			return false;
	return true;
}

/* Ask for a new password twice. */
static bool ask_new_password(char *password, size_t size)
{
	char again[LINE_MAX];

	for (;;) {
		say("New password, at least %d characters:", PASSWORD_MIN);
		if (read_password(password, size) <= 0)
			return false;
		if (strlen(password) < PASSWORD_MIN) {
			say("That is too short");
			continue;
		}
		say("The same again:");
		if (read_password(again, sizeof(again)) < 0)
			return false;
		if (strcmp(password, again) == 0)
			return true;
		say("They are different. Try again, or enter a blank line");
	}
}

/* On a new system, the first person to arrive becomes its manager. */
static bool first_user(void)
{
	char name[LINE_MAX], password[LINE_MAX];
	unsigned int all = 0;
	long result;

	say("This system has no users yet. You will be its first, with all");
	say("privileges.");
	do {
		say("Choose a user name of up to 8 letters and digits:");
		if (read_line(name, sizeof(name)) < 0)
			return false;
		make_upper(name);
	} while (!good_user_name(name));
	if (!ask_new_password(password, sizeof(password)))
		return false;
	for (int i = 0; i < (int)PRIVILEGES; i++)
		all |= privilege_names[i].bit;
	result = write_profile(name, password, all);
	memset(password, 0, sizeof(password));
	if (result < 0) {
		fail(name, result);
		return false;
	}
	memcpy(user, name, strlen(name) + 1);
	privileges = all;
	return session_logon(user, privileges) == 0;
}

bool logon(void)
{
	char line[LINE_MAX], password[LINE_MAX], *word[WORDS_MAX];
	const char *name;
	struct profile profile;
	bool right;
	int count, tries;

	if (!any_users())
		return first_user();
	for (tries = 0; tries < TRIES; tries++) {
		say("Enter LOGON and your user name");
		if (read_line(line, sizeof(line)) < 0)
			return false;
		make_upper(line);
		count = split_words(line, word, WORDS_MAX);
		if (count == 0)
			continue;
		name = word[count > 1 && strcmp(word[0], "LOGON") == 0];
		say("Password:");
		if (read_password(password, sizeof(password)) < 0)
			return false;
		right = strlen(name) <= MEMBER_NAME_MAX &&
			password_right(name, password, &profile);
		memset(password, 0, sizeof(password));
		if (right) {
			memcpy(user, name, strlen(name) + 1);
			privileges = profile.privileges;
			if (session_logon(user, privileges) == 0)
				return true;
			say("%s is already logged on at another terminal",
			    user);
			user[0] = '\0';
			continue;
		}
		say("User name or password is wrong");
	}
	return false;
}

/* PASSWORD: change your own */
int command_password(int count, char **word)
{
	char password[LINE_MAX];
	struct profile profile;
	bool right;
	long result;

	(void)count;
	(void)word;
	say("Current password:");
	if (read_password(password, sizeof(password)) < 0)
		return RC_ERROR;
	right = password_right(user, password, &profile);
	if (!right) {
		say("That is not your password");
		return RC_ERROR;
	}
	if (!ask_new_password(password, sizeof(password)))
		return RC_ERROR;
	result = write_profile(user, password, profile.privileges);
	memset(password, 0, sizeof(password));
	if (result < 0)
		return fail("PASSWORD", result);
	say("Password changed");
	return 0;
}

static bool may_manage_users(void)
{
	if (privileges & PRIVILEGE_USERADM)
		return true;
	say("This needs the USERADM privilege");
	return false;
}

/* ADDUSER name [privilege ...] */
int command_adduser(int count, char **word)
{
	char password[LINE_MAX];
	unsigned int bits = 0;
	long result;
	int i, j;

	if (!may_manage_users())
		return RC_ERROR;
	make_upper(word[1]);
	if (!good_user_name(word[1])) {
		say("%s cannot be a user name", word[1]);
		return RC_ERROR;
	}
	if (user_exists(word[1]))
		return fail(word[1], -E_EXISTS);
	for (i = 2; i < count; i++) {
		make_upper(word[i]);
		for (j = 0; j < (int)PRIVILEGES; j++)
			if (strcmp(word[i], privilege_names[j].name) == 0)
				break;
		if (j == (int)PRIVILEGES) {
			say("There is no privilege called %s", word[i]);
			return RC_ERROR;
		}
		/* Nobody can hand out what they do not have. */
		if (!(privileges & privilege_names[j].bit)) {
			say("You do not have %s yourself", word[i]);
			return RC_ERROR;
		}
		bits |= privilege_names[j].bit;
	}
	if (!ask_new_password(password, sizeof(password)))
		return RC_ERROR;
	result = write_profile(word[1], password, bits);
	memset(password, 0, sizeof(password));
	if (result < 0)
		return fail(word[1], result);
	say("User %s added", word[1]);
	return 0;
}

/* DELUSER name */
int command_deluser(int count, char **word)
{
	char full[FULL_NAME_SIZE];
	long result;

	(void)count;
	if (!may_manage_users())
		return RC_ERROR;
	make_upper(word[1]);
	if (strcmp(word[1], user) == 0) {
		say("You cannot remove yourself");
		return RC_ERROR;
	}
	if (!profile_name(word[1], full))
		return fail(word[1], -E_NAME);
	user_list_access(true);
	result = dataset_delete(full);
	user_list_access(false);
	if (result < 0)
		return fail(word[1], result);
	say("User %s removed. Their datasets are still there", word[1]);
	return 0;
}

int command_users(int count, char **word)
{
	struct dataset_info info;

	(void)count;
	(void)word;
	user_list_access(true);
	format(info.name, sizeof(info.name), "SYSTEM.USERS");
	while (dataset_next(info.name, &info) == 0 &&
	       memcmp(info.name, "SYSTEM.USERS(", 13) == 0) {
		info.name[strlen(info.name) - 1] = '\0';
		say("%s", info.name + 13);
		format(info.name + strlen(info.name), 2, ")");
	}
	user_list_access(false);
	return 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* The built-in commands. Their arguments are already split into words. */
#include "command.h"

static char record[RECORD_MAX + 1];

static const char *const formats[] = {
	"?", "VARIABLE", "FIXED", "STREAM", "LIBRARY"
};

/* LIST [pattern] */
static int command_list(int count, char **word)
{
	char pattern[FULL_NAME_SIZE], changed[20];
	struct dataset_info info;
	size_t length;
	long result;
	int found = 0;

	if (count < 2 || strcmp(word[1], "*") == 0)
		format(pattern, sizeof(pattern), "%s.*", user);
	else if (!complete_name(word[1], pattern))
		return fail(word[1], -E_NAME);

	/* The name of a library on its own means its members. */
	length = strlen(pattern);
	if (dataset_info(pattern, &info) == 0 &&
	    info.format == FORMAT_LIBRARY && length + 4 < sizeof(pattern))
		format(pattern + length, sizeof(pattern) - length, "(*)");

	info.name[0] = '\0';
	while ((result = dataset_next(info.name, &info)) == 0) {
		bool member = info.name[strlen(info.name) - 1] == ')';
		bool wanted = false;

		for (const char *p = pattern; *p; p++)
			wanted |= *p == '(';
		if (member != wanted || !matches(pattern, info.name))
			continue;
		if (found++ == 0)
			say("%-35s %-8s %8s %8s  %s", "NAME", "FORMAT",
			    "RECORDS", "BYTES", "CHANGED");
		format_time(changed, info.changed);
		changed[16] = '\0';
		if (info.format == FORMAT_LIBRARY)
			say("%-35s %-8s %8s %8s  %s", info.name, "LIBRARY",
			    "", "", changed);
		else
			say("%-35s %-8s %8lu %8lu  %s", info.name,
			    formats[info.format <= 4 ? info.format : 0],
			    info.records, info.size, changed);
	}
	if (result != -E_NOT_FOUND)
		return fail("LIST", result);
	if (found == 0) {
		say("Nothing matches %s", pattern);
		return 4;
	}
	return 0;
}

/* TYPE dataset */
static int command_type(int count, char **word)
{
	char full[FULL_NAME_SIZE];
	struct dataset_info info;
	long length;
	int d;

	(void)count;
	if (!complete_name(word[1], full))
		return fail(word[1], -E_NAME);
	if (dataset_info(full, &info) == 0 && info.format == FORMAT_STREAM) {
		say("%s is a STREAM dataset, not text", full);
		return RC_ERROR;
	}
	d = dataset_open(full, OPEN_INPUT, 0, 0);
	if (d < 0)
		return fail(full, d);
	while ((length = get_record(d, record, RECORD_MAX)) >= 0) {
		long at = 0;

		do {		/* fold what is wider than the terminal */
			long part = length - at < 120 ? length - at : 120;

			tput(record + at, (unsigned long)part);
			at += part;
		} while (at < length);
	}
	dataset_close(d, false);
	return length == -E_END ? 0 : fail(full, length);
}

/* EDIT dataset */
static int command_edit(int count, char **word)
{
	char full[FULL_NAME_SIZE];

	(void)count;
	if (!complete_name(word[1], full))
		return fail(word[1], -E_NAME);
	return run_program("EDIT", "EDIT", full);
}

/* INPUT dataset: type its contents */
static int command_input(int count, char **word)
{
	char full[FULL_NAME_SIZE], line[LINE_MAX];
	long length, result = 0, lines = 0;
	int d;

	(void)count;
	if (!complete_name(word[1], full))
		return fail(word[1], -E_NAME);
	d = dataset_open(full, OPEN_OUTPUT, FORMAT_VARIABLE, 0);
	if (d < 0)
		return fail(full, d);
	say("Type the lines of %s. A period on its own ends it.", full);
	while ((length = read_line(line, sizeof(line))) >= 0 &&
	       strcmp(line, ".") != 0) {
		result = put_record(d, line, (size_t)length);
		if (result < 0)
			break;
		lines++;
	}
	if (result == 0)
		result = dataset_close(d, true);
	else
		dataset_close(d, false);
	if (result < 0)
		return fail(full, result);
	say("%ld lines written to %s", lines, full);
	return 0;
}

/* COPY from to */
static int command_copy(int count, char **word)
{
	char from[FULL_NAME_SIZE], to[FULL_NAME_SIZE];
	struct dataset_info info;
	long length, result;
	int in, out;

	(void)count;
	if (!complete_name(word[1], from))
		return fail(word[1], -E_NAME);
	if (!complete_name(word[2], to))
		return fail(word[2], -E_NAME);
	result = dataset_info(from, &info);
	if (result < 0)
		return fail(from, result);
	in = dataset_open(from, OPEN_INPUT, 0, 0);
	if (in < 0)
		return fail(from, in);
	out = dataset_open(to, OPEN_OUTPUT, info.format, info.record_length);
	if (out < 0) {
		dataset_close(in, false);
		return fail(to, out);
	}
	while ((length = get_record(in, record, RECORD_MAX)) >= 0) {
		result = put_record(out, record, (size_t)length);
		if (result < 0)
			break;
	}
	dataset_close(in, false);
	if (length != -E_END && result == 0)
		result = length;
	if (result < 0) {
		dataset_close(out, false);
		return fail(to, result);
	}
	result = dataset_close(out, true);
	return result < 0 ? fail(to, result) : 0;
}

/* RENAME old new */
static int command_rename(int count, char **word)
{
	char from[FULL_NAME_SIZE], to[FULL_NAME_SIZE];
	long result;

	(void)count;
	if (!complete_name(word[1], from))
		return fail(word[1], -E_NAME);
	if (!complete_name(word[2], to))
		return fail(word[2], -E_NAME);
	result = dataset_rename(from, to);
	return result < 0 ? fail(from, result) : 0;
}

/* DELETE dataset */
static int command_delete(int count, char **word)
{
	char full[FULL_NAME_SIZE];
	long result;

	(void)count;
	if (!complete_name(word[1], full))
		return fail(word[1], -E_NAME);
	result = dataset_delete(full);
	if (result < 0)
		return fail(full, result);
	say("%s deleted", full);
	return 0;
}

/* ASSIGN logical [dataset] */
static int command_assign(int count, char **word)
{
	char full[FULL_NAME_SIZE] = "";
	long result;

	if (strlen(word[1]) > MEMBER_NAME_MAX)
		return fail(word[1], -E_NAME);
	make_upper(word[1]);
	if (count > 2 && !complete_name(word[2], full))
		return fail(word[2], -E_NAME);
	result = assign(word[1], full);
	return result < 0 ? fail(word[1], result) : 0;
}

static int command_time(int count, char **word)
{
	char now[20];

	(void)count;
	(void)word;
	format_time(now, clock_now());
	say("%s UTC", now);
	return 0;
}

static int command_status(int count, char **word)
{
	static const char *const kinds[] = {
		"SERVICE", "INTERACTIVE", "BATCH"
	};
	struct session_info info;
	char started[20];

	(void)count;
	(void)word;
	say("%-8s %-8s %-11s %4s %3s %7s %8s  %s", "SESSION", "USER",
	    "KIND", "TERM", "TSK", "KB", "CPU SECS", "STARTED");
	for (int i = 0; session_status(i, &info) == 0; i++) {
		format_time(started, info.started);
		say("%-8s %-8s %-11s %04x %3u %7u %5lu.%02lu  %s", info.name,
		    info.user, kinds[info.kind % 3], info.terminal, info.tasks,
		    info.pages * 4, info.cpu / CLOCK_SECOND,
		    info.cpu / (CLOCK_SECOND / 100) % 100, started);
	}
	return 0;
}

static int command_logoff(int count, char **word)
{
	(void)count;
	(void)word;
	logged_off = true;
	return 0;
}

static int command_shutdown(int count, char **word)
{
	long result = system_shutdown();

	(void)count;
	(void)word;
	if (result < 0) {
		say("This needs the OPERATOR privilege");
		return RC_ERROR;
	}
	return 0;
}

/* WAIT seconds */
static int command_wait(int count, char **word)
{
	ecb_t timer;
	long seconds, result;

	(void)count;
	if (!parse_number(word[1], &seconds) || seconds < 0 || seconds > 86400)
		return fail(word[1], -E_ARGUMENT);
	result = timer_start(&timer, (unsigned long)seconds * 100);
	if (result < 0)
		return fail("WAIT", result);
	wait_for(&timer);
	return 0;
}

/* RESTART service */
static int command_restart(int count, char **word)
{
	long result;

	(void)count;
	make_upper(word[1]);
	result = SVC(SVC_RESTART, word[1], 0, 0);
	return result < 0 ? fail(word[1], result) : 0;
}

static int command_help(int count, char **word);

static const struct {
	const char *name;
	int words;			/* at least, with the name */
	int (*run)(int count, char **word);
	const char *usage, *help;
} builtins[] = {
	{ "ADDUSER", 2, command_adduser, "name [privilege ...]",
	  "add a user" },
	{ "ASSIGN", 2, command_assign, "logical [dataset]",
	  "connect INPUT, OUTPUT ... to a dataset" },
	{ "CANCEL", 2, command_cancel, "job", "stop a batch job" },
	{ "COPY", 3, command_copy, "from to", "copy a dataset" },
	{ "DELETE", 2, command_delete, "dataset", "delete a dataset" },
	{ "DELUSER", 2, command_deluser, "name", "remove a user" },
	{ "EDIT", 2, command_edit, "dataset",
	  "edit a dataset on a full screen" },
	{ "HELP", 1, command_help, "[command]", "explain the commands" },
	{ "INPUT", 2, command_input, "dataset", "type in a dataset" },
	{ "JOBS", 1, command_jobs, "", "list batch jobs and printing" },
	{ "LIST", 1, command_list, "[pattern]", "list datasets" },
	{ "LOGOFF", 1, command_logoff, "", "end your session" },
	{ "PASSWORD", 1, command_password, "", "change your password" },
	{ "PRINT", 2, command_print, "dataset", "print a dataset" },
	{ "RENAME", 3, command_rename, "old new", "rename a dataset" },
	{ "RESTART", 2, command_restart, "service", "restart a service" },
	{ "SHUTDOWN", 1, command_shutdown, "", "stop the system" },
	{ "STATUS", 1, command_status, "", "show who and what is running" },
	{ "SUBMIT", 2, command_submit, "command ...",
	  "run a command as a batch job" },
	{ "TIME", 1, command_time, "", "show the date and time" },
	{ "TYPE", 2, command_type, "dataset", "show a dataset" },
	{ "USERS", 1, command_users, "", "list the users" },
	{ "WAIT", 2, command_wait, "seconds", "do nothing for a while" },
};

#define BUILTINS ((int)(sizeof(builtins) / sizeof(builtins[0])))

static int command_help(int count, char **word)
{
	char text[80];

	for (int i = 0; i < BUILTINS; i++) {
		int number;

		if (count > 1) {
			make_upper(word[1]);
			if (!find_builtin(word[1], FIND_SHORT, &number))
				return fail(word[1], -E_NOT_FOUND);
			if (i != number)
				continue;
		}
		format(text, sizeof(text), "%s %s", builtins[i].name,
		       builtins[i].usage);
		say("%-32s %s", text, builtins[i].help);
	}
	if (count < 2) {
		say("Anything else is looked for in your EXEC and PROGRAMS");
		say("libraries, then in SYSTEM.EXEC and SYSTEM.PROGRAMS.");
		say("Enter TYPE SYSTEM.HELP to read about EXEC scripts.");
	}
	return 0;
}

bool find_builtin(const char *name, enum find how, int *number)
{
	size_t length = strlen(name);
	int found = 0;

	for (int i = 0; i < BUILTINS; i++) {
		if (strcmp(builtins[i].name, name) == 0) {
			*number = i;
			return true;
		}
		if (how == FIND_SHORT && length > 0 &&
		    length < strlen(builtins[i].name) &&
		    memcmp(builtins[i].name, name, length) == 0) {
			*number = i;
			found++;
		}
	}
	return found == 1;
}

int run_builtin(int number, int count, char **word)
{
	if (count < builtins[number].words) {
		say("Usage: %s %s", builtins[number].name,
		    builtins[number].usage);
		return RC_ERROR;
	}
	return builtins[number].run(count, word);
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* Batch jobs and printing: both sides of a job */
#include "command.h"

static char reply[MESSAGE_MAX + 1], data[MESSAGE_MAX], record[RECORD_MAX];

/*
 * We are a batch session. The parameter is the job's name and the command
 * to run. What it writes goes to a member of the user's SPOOL library.
 */
int run_batch(const char *parameter)
{
	char name[FULL_NAME_SIZE], job[9], now[20];
	size_t length = 0;
	int d, code;

	while (length < 8 && parameter[length] && parameter[length] != ' ') {
		job[length] = parameter[length];
		length++;
	}
	job[length] = '\0';
	parameter += parameter[length] ? length + 1 : length;
	privileges = (unsigned int)session_user(user);
	format(name, sizeof(name), "%s.SPOOL(%s)", user, job);
	d = dataset_open(name, OPEN_OUTPUT, FORMAT_VARIABLE, 0);
	if (d >= 0)
		SVC(SVC_OUTPUT, d, 0, 0);
	format_time(now, clock_now());
	say("Job %s of %s started at %s UTC", job, user, now);
	say("%s", parameter);
	code = run_line(parameter);
	format_time(now, clock_now());
	say("Job %s ended at %s UTC with return code %d", job, now, code);
	return code;
}

static long spool(const char *request, const char *rest)
{
	char line[LINE_MAX];
	long length;

	format(line, sizeof(line), "%s %s", request, rest);
	length = call_service("SPOOL", line, strlen(line), reply,
			      MESSAGE_MAX);
	reply[length < 0 ? 0 : length] = '\0';
	return length;
}

/* SUBMIT command ... */
int command_submit(int count, char **word)
{
	char line[LINE_MAX];
	size_t length = 0;
	long result;

	line[0] = '\0';
	/* Quote what had quotes, or would not come through in one piece. */
	for (int i = 1; i < count; i++) {
		bool quote = !word[i][0];

		for (const char *p = word[i]; *p; p++)
			quote |= *p == ' ' || *p == '\'';
		if (i > 1)
			length += format(line + length, sizeof(line) - length,
					 " ");
		if (!quote) {
			length += format(line + length, sizeof(line) - length,
					 "%s", word[i]);
			continue;
		}
		length += format(line + length, sizeof(line) - length, "'");
		for (const char *p = word[i]; *p; p++)
			length += format(line + length, sizeof(line) - length,
					 *p == '\'' ? "''" : "%c", *p);
		length += format(line + length, sizeof(line) - length, "'");
	}
	result = spool("SUBMIT", line);
	if (result == -E_LIMIT) {
		say("You have too many jobs waiting");
		return RC_ERROR;
	}
	if (result < 0)
		return fail("SUBMIT", result);
	say("Job %s submitted. Its output will be in SPOOL(%s)", reply,
	    reply);
	return 0;
}

int command_jobs(int count, char **word)
{
	long result = spool("JOBS", "");
	char *line = reply;

	(void)count;
	(void)word;
	if (result < 0)
		return fail("JOBS", result);
	if (result == 0) {
		say("There are no jobs");
		return 0;
	}
	say("%-7s %-8s %-9s %s", "JOB", "USER", "STATE", "COMMAND");
	for (char *p = reply; *p; p++)
		if (*p == '\n') {
			*p = '\0';
			say("%s", line);
			line = p + 1;
		}
	return 0;
}

int command_cancel(int count, char **word)
{
	long result = spool("CANCEL", word[1]);

	(void)count;
	return result < 0 ? fail(word[1], result) : 0;
}

/* PRINT dataset: send it to the spool in pieces */
int command_print(int count, char **word)
{
	char full[FULL_NAME_SIZE], number[16];
	struct dataset_info info;
	size_t used, header;
	long length, result;
	int d;

	(void)count;
	if (!complete_name(word[1], full))
		return fail(word[1], -E_NAME);
	result = dataset_info(full, &info);
	if (result == 0 && info.format == FORMAT_STREAM)
		result = -E_ARGUMENT;
	if (result < 0)
		return fail(full, result);
	d = dataset_open(full, OPEN_INPUT, 0, 0);
	if (d < 0)
		return fail(full, d);
	result = spool("PRINT", full);
	if (result < 0) {
		dataset_close(d, false);
		return fail("PRINT", result);
	}
	format(number, sizeof(number), "%s", reply);
	header = used = format(data, sizeof(data), "DATA %s ", number);
	do {
		length = get_record(d, record, sizeof(record));
		if (length > 3000)
			length = 3000;		/* nobody can read more */
		if (used > header &&
		    (length < 0 || used + 2 + (size_t)length > sizeof(data))) {
			result = call_service("SPOOL", data, used, reply,
					      MESSAGE_MAX);
			if (result < 0)
				break;
			used = header;
		}
		if (length >= 0) {
			data[used++] = (char)(length >> 8);
			data[used++] = (char)length;
			memcpy(data + used, record, (size_t)length);
			used += (size_t)length;
		}
	} while (length >= 0);
	dataset_close(d, false);
	if (result >= 0)
		result = spool("END", number);
	if (result < 0)
		return fail("PRINT", result);
	say("%s will be printed", full);
	return 0;
}

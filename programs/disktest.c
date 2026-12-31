/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * DISKTEST: exercise datasets and the catalog.
 *     AUTO     make many datasets and check them, or if they are there
 *              from an earlier IPL, only check them
 *     CHURN    change the catalog for ever, until the power fails
 */
#include <tims/tims.h>

#define MEMBERS 200

static int failures;
static char record[RECORD_MAX], other[RECORD_MAX];

static void check(const char *what, long got, long wanted)
{
	if (got == wanted) {
		say("ok %s", what);
	} else {
		say("FAILED %s: got %ld, wanted %ld", what, got, wanted);
		failures++;
	}
}

/* The same contents every time, but different for each seed */
static void fill(char *to, unsigned int seed, size_t length)
{
	for (size_t i = 0; i < length; i++) {
		seed = seed * 1103515245 + 12345;
		to[i] = (char)(seed >> 16);
	}
}

static int write_records(const char *name, int format, int count, int step)
{
	int d = dataset_open(name, OPEN_OUTPUT, format, 80), i;
	long result = d < 0 ? d : 0;

	for (i = 0; i < count && result == 0; i++) {
		size_t length = format == FORMAT_FIXED ? 80
						: (size_t)(i * step % 9000);

		fill(record, (unsigned int)i, length);
		result = put_record(d, record, length);
	}
	return (int)(result < 0 ? result : dataset_close(d, true));
}

/* Returns how many records are right, or an error. */
static int read_records(const char *name, int format, int count, int step)
{
	int d = dataset_open(name, OPEN_INPUT, 0, 0), i, good = 0;
	long length;

	if (d < 0)
		return d;
	for (i = 0; i < count; i++) {
		size_t wanted = format == FORMAT_FIXED ? 80
						: (size_t)(i * step % 9000);

		fill(record, (unsigned int)i, wanted);
		length = get_record(d, other, sizeof(other));
		if (length == (long)wanted &&
		    memcmp(record, other, wanted) == 0)
			good++;
	}
	if (get_record(d, other, sizeof(other)) != -E_END)
		good = -1;
	dataset_close(d, false);
	return good;
}

static void verify(void)
{
	char name[FULL_NAME_SIZE];
	struct dataset_info info;
	int i, bad = 0, seen = 0;

	check("variable records", read_records("SYSTEM.TEST.VARIABLE",
					       FORMAT_VARIABLE, 500, 37), 500);
	check("fixed records", read_records("SYSTEM.TEST.FIXED", FORMAT_FIXED,
					    1000, 0), 1000);
	for (i = 0; i < MEMBERS; i++) {
		format(name, sizeof(name), "SYSTEM.TEST.LIBRARY(M%d)", i);
		if (read_records(name, FORMAT_VARIABLE, 3, 11) !=
		    (i % 2 ? 3 : -E_NOT_FOUND))
			bad++;
	}
	check("library members", bad, 0);
	info.name[0] = '\0';
	format(name, sizeof(name), "SYSTEM.TEST");
	while (dataset_next(info.name[0] ? info.name : name, &info) == 0 &&
	       memcmp(info.name, "SYSTEM.TEST.LIBRARY(", 12) == 0)
		if (info.name[19] == '(')
			seen++;
	check("listing the library", seen, MEMBERS / 2);
	check("renamed dataset", read_records("SYSTEM.TEST.NEW",
					      FORMAT_VARIABLE, 5, 7), 5);
	check("old name is gone", dataset_info("SYSTEM.TEST.OLD", &info),
	      -E_NOT_FOUND);
}

static void write_all(void)
{
	char name[FULL_NAME_SIZE];
	struct dataset_info info;
	int d, e, i, bad = 0;

	check("write variable records", write_records("SYSTEM.TEST.VARIABLE",
			FORMAT_VARIABLE, 500, 37), 0);
	check("write fixed records", write_records("SYSTEM.TEST.FIXED",
			FORMAT_FIXED, 1000, 0), 0);
	for (i = 0; i < MEMBERS; i++) {
		format(name, sizeof(name), "SYSTEM.TEST.LIBRARY(M%d)", i);
		if (write_records(name, FORMAT_VARIABLE, 3, 11) != 0)
			bad++;
	}
	check("write 200 members", bad, 0);
	for (i = 0; i < MEMBERS; i += 2) {
		format(name, sizeof(name), "SYSTEM.TEST.LIBRARY(M%d)", i);
		if (dataset_delete(name) != 0)
			bad++;
	}
	check("delete every other one", bad, 0);
	check("a library in use cannot go", dataset_delete(
			"SYSTEM.TEST.LIBRARY"), -E_EXISTS);

	write_records("SYSTEM.TEST.OLD", FORMAT_VARIABLE, 5, 7);
	check("rename", dataset_rename("SYSTEM.TEST.OLD", "SYSTEM.TEST.NEW"),
	      0);

	d = dataset_open("SYSTEM.TEST.NEW", OPEN_INPUT, 0, 0);
	check("no writing while it is read", dataset_open("SYSTEM.TEST.NEW",
			OPEN_OUTPUT, 0, 0), -E_BUSY);
	e = dataset_open("SYSTEM.TEST.NEW", OPEN_INPUT, 0, 0);
	check("two may read", e > 0, 1);
	dataset_close(d, false);
	dataset_close(e, false);

	d = dataset_open("SYSTEM.TEST.NEW", OPEN_OUTPUT, 0, 0);
	put_record(d, "unwanted", 8);
	dataset_close(d, false);
	check("abandoned output changes nothing", read_records(
			"SYSTEM.TEST.NEW", FORMAT_VARIABLE, 5, 7), 5);

	write_records("SYSTEM.TEST.APPEND", FORMAT_VARIABLE, 3, 5);
	for (i = 0; i < 2000; i++) {
		d = i % 100 ? d : dataset_open("SYSTEM.TEST.APPEND",
					       OPEN_APPEND, 0, 0);
		fill(record, 1, 50);
		put_record(d, record, 50);
		if (i % 100 == 99)
			dataset_close(d, true);
	}
	dataset_info("SYSTEM.TEST.APPEND", &info);
	check("append in 20 rounds", (long)info.records, 2003);
	check("appended size", (long)info.size, 0 + 5 + 10 + 6 + 2000 * 52);

	check("someone else's dataset", dataset_info("NOBODY.DATA", &info),
	      -E_ACCESS);
	check("bad name", dataset_info("SYSTEM..X", &info), -E_NAME);
	check("name too long", dataset_info("SYSTEM.TOOLONGNAME", &info),
	      -E_NAME);
}

static void churn(void)
{
	char name[FULL_NAME_SIZE], next[FULL_NAME_SIZE];
	int i;

	say("CHURN started");
	for (i = 0; ; i++) {
		format(name, sizeof(name), "SYSTEM.CHURN.A%d", i % 97);
		format(next, sizeof(next), "SYSTEM.CHURN.B%d", i % 89);
		write_records(name, FORMAT_VARIABLE, i % 9 + 1, 1777);
		dataset_delete(next);
		dataset_rename(name, next);
	}
}

int program(const char *parameter)
{
	const char *phase = "VERIFY";
	struct dataset_info info;

	if (strcmp(parameter, "CHURN") == 0)
		churn();
	if (dataset_info("SYSTEM.TEST.NEW", &info) < 0) {
		phase = "WRITE";
		write_all();
	}
	verify();
	say("DISKTEST %s ended with %d failures", phase, failures);
	return failures ? 8 : 0;
}

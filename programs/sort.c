/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* SORT: copy INPUT to OUTPUT with its records in order. */
#include <tims/tims.h>

#define RECORDS_MAX	10000
#define RECORD_SIZE	1024

struct item {
	char *text;
	size_t length;
};

static int compare(const struct item *a, const struct item *b)
{
	size_t shorter = a->length < b->length ? a->length : b->length;
	int c = memcmp(a->text, b->text, shorter);

	return c ? c : (a->length > b->length) - (a->length < b->length);
}

/* Merge sort, so that equal records stay in their order */
static void sort(struct item *items, struct item *scratch, size_t count)
{
	size_t half = count / 2, i = 0, j = half, k;

	if (count < 2)
		return;
	sort(items, scratch, half);
	sort(items + half, scratch, count - half);
	for (k = 0; k < count; k++)
		scratch[k] = j == count ||
			     (i < half && compare(&items[i], &items[j]) <= 0)
			? items[i++] : items[j++];
	for (k = 0; k < count; k++)
		items[k] = scratch[k];
}

int program(const char *parameter)
{
	struct item *items = getmain(2 * RECORDS_MAX * sizeof(*items));
	char *text = getmain((unsigned long)RECORDS_MAX * RECORD_SIZE);
	struct stream in, out;
	size_t count = 0;
	long result;

	(void)parameter;
	if (!items || !text)
		return 12;
	result = stream_open(&in, "INPUT", OPEN_INPUT);
	if (result < 0) {
		say("SORT: INPUT: %s", error_text(result));
		return 8;
	}
	while ((result = stream_get(&in, text, RECORD_SIZE)) >= 0) {
		if (count == RECORDS_MAX || result > RECORD_SIZE) {
			say("SORT: too much data");
			return 8;
		}
		items[count++] = (struct item) { text, (size_t)result };
		text += result;
	}
	stream_close(&in, false);
	sort(items, items + RECORDS_MAX, count);

	result = stream_open(&out, "OUTPUT", OPEN_OUTPUT);
	for (size_t i = 0; i < count && result >= 0; i++)
		result = stream_put(&out, items[i].text, items[i].length);
	if (result >= 0)
		result = stream_close(&out, true);
	if (result < 0) {
		say("SORT: OUTPUT: %s", error_text(result));
		return 8;
	}
	return 0;
}

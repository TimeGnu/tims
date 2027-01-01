/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * CONNECT host port [TLS]: talk to a server in lines of text. What you type
 * is sent, and what comes back is shown. A period on its own ends it.
 */
#include <tims/channel.h>

#define PATIENCE	60		/* seconds */

static char line[120];
static size_t line_length;

static void show(const char *data, long length)
{
	for (long i = 0; i < length; i++) {
		if (data[i] == '\r')
			continue;
		if (data[i] == '\n' || line_length == sizeof(line)) {
			tput(line_length ? line : " ",
			     line_length ? line_length : 1);
			line_length = 0;
			if (data[i] == '\n')
				continue;
		}
		line[line_length++] = data[i];
	}
}

/* Show what has come. 0 if the other side has finished, or an error. */
static long listen(void)
{
	static char data[NET_DATA_MAX];
	long result;

	while ((result = channel_receive(data, sizeof(data), 0)) > 0)
		show(data, result);
	return result;
}

/* Send the lines that have been typed. False after a period. */
static bool send_lines(ecb_t *keyboard, bool *reading, long *result)
{
	char typed[256];
	long length;

	while (*reading && *result == -E_WAIT) {
		length = tget(typed, sizeof(typed) - 2, keyboard);
		if (length == -E_WAIT)
			return true;
		if (length < 0) {		/* batch: only listen */
			*reading = false;
			return true;
		}
		if (length == 1 && typed[0] == '.')
			return false;
		typed[length++] = '\r';
		typed[length++] = '\n';
		length = channel_send(typed, (size_t)length, PATIENCE);
		if (length < 0)
			*result = length;
	}
	return true;
}

static void take(const char **from, char *to, size_t size)
{
	size_t used = 0;

	for (; **from && **from != ' '; (*from)++)
		if (used + 1 < size)
			to[used++] = **from;
	to[used] = '\0';
	while (**from == ' ')
		(*from)++;
}

int program(const char *parameter)
{
	char host[128], number[8], word[8];
	ecb_t keyboard = 0;
	ecb_t *const events[2] = { channel_ecb(), &keyboard };
	bool reading = true;
	long port, result;

	take(&parameter, host, sizeof(host));
	take(&parameter, number, sizeof(number));
	take(&parameter, word, sizeof(word));
	make_upper(word);
	if (!host[0] || !parse_number(number, &port) ||
	    (word[0] && strcmp(word, "TLS") != 0)) {
		say("Usage: CONNECT host port [TLS]");
		return 8;
	}
	if (channel_open(host, (int)port, word[0], PATIENCE) < 0) {
		say("%s: %s", host, channel_text());
		return 8;
	}
	say("Connected to %s. A period on its own ends it", host);
	if (channel_is_secure())
		say("Encrypted with %s", channel_text());
	for (;;) {
		result = listen();
		if (!send_lines(&keyboard, &reading, &result)) {
			channel_close();
			return 0;
		}
		if (result != -E_WAIT)
			break;
		wait_any(events, reading ? 2 : 1);
	}
	if (line_length)
		tput(line, line_length);
	if (result < 0) {
		say("%s", channel_text());
		return 8;
	}
	channel_close();
	say("%s has closed the connection", host);
	return 0;
}

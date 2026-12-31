/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * CONNECT host port: talk to a server in lines of text. What you type is
 * sent, and what comes back is shown. A period on its own ends it.
 */
#include <tims/net.h>

static struct net_receive in;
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

int program(const char *parameter)
{
	char host[128], typed[256];
	size_t length = 0;
	ecb_t keyboard = 0;
	ecb_t *const events[2] = { &in.ecb, &keyboard };
	bool listening = true, reading = true;
	long port, connection, result;

	for (; *parameter && *parameter != ' '; parameter++)
		if (length + 1 < sizeof(host))
			host[length++] = *parameter;
	host[length] = '\0';
	while (*parameter == ' ')
		parameter++;
	if (!host[0] || !parse_number(parameter, &port)) {
		say("Usage: CONNECT host port");
		return 8;
	}
	connection = net_open(host, (int)port);
	if (connection < 0) {
		say("%s: %s", host, error_text(connection));
		return 8;
	}
	say("Connected to %s. A period on its own ends it", host);
	result = net_receive_start(connection, &in);
	while (listening && result >= 0) {
		while (reading &&
		       (result = tget(typed, sizeof(typed) - 2, &keyboard)) !=
			       -E_WAIT) {
			if (result == -E_END) {	/* batch: only listen */
				reading = false;
				break;
			}
			if (result < 0)
				return 12;
			if (result == 1 && typed[0] == '.') {
				net_close(connection);
				return 0;
			}
			typed[result++] = '\r';
			typed[result++] = '\n';
			result = net_send(connection, typed, (size_t)result);
			if (result < 0)
				break;
		}
		if (result < 0 && result != -E_WAIT && result != -E_END)
			break;
		wait_any(events, reading ? 2 : 1);
		result = 0;
		if (in.ecb & ECB_POSTED) {
			result = net_receive_result(&in);
			if (result > 0) {
				show(in.data, result);
				result = net_receive_start(connection, &in);
			} else {
				listening = false;
			}
		}
	}
	if (line_length)
		tput(line, line_length);
	net_close(connection);
	if (result < 0) {
		say("%s", error_text(result));
		return 8;
	}
	say("%s has closed the connection", host);
	return 0;
}

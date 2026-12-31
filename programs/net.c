/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * NET: look at the network.
 *     NET                 its state, and connections
 *     NET PING host
 *     NET LOOKUP host
 */
#include <tims/net.h>

int program(const char *parameter)
{
	char reply[MESSAGE_MAX + 1], word[8];
	const char *host = parameter;
	size_t length = 0;
	long result;

	for (; *host && *host != ' '; host++)
		if (length + 1 < sizeof(word))
			word[length++] = upper(*host);
	word[length] = '\0';
	while (*host == ' ')
		host++;

	if (!word[0]) {
		char *line = reply;

		result = net_request(reply, sizeof(reply), "STATUS");
		for (char *p = reply; result > 0 && *p; p++)
			if (*p == '\n') {
				*p = '\0';
				say("%s", line);
				line = p + 1;
			}
	} else if (strcmp(word, "PING") == 0 && *host) {
		result = 0;
		for (int i = 0; i < 4 && result >= 0; i++) {
			ecb_t timer;

			if (i) {
				timer_start(&timer, 50);
				wait_for(&timer);
			}
			result = net_request(reply, sizeof(reply), "PING %s",
					     host);
			if (result >= 0)
				say("%s answers in %s ms", host, reply);
		}
	} else if (strcmp(word, "LOOKUP") == 0 && *host) {
		result = net_request(reply, sizeof(reply), "LOOKUP %s", host);
		if (result >= 0)
			say("%s is %s", host, reply);
	} else {
		say("Usage: NET, NET PING host or NET LOOKUP host");
		return 8;
	}
	if (result < 0) {
		say("%s%s%s", host, *host ? ": " : "", error_text(result));
		return 8;
	}
	return 0;
}

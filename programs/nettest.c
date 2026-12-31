/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * NETTEST host port bytes: send bytes to a server that echoes them, and
 * check what comes back, both at the same time.
 */
#include <tims/net.h>

static struct net_receive in;
static char out[NET_DATA_MAX];

/* The byte at a place in the stream */
static char pattern(unsigned long at)
{
	return (char)(at * 7 + at / 251 + at / 65537);
}

int program(const char *parameter)
{
	char host[64], request[MESSAGE_MAX], empty[1];
	unsigned long sent = 0, received = 0, total, start;
	const char *p = parameter;
	size_t length = 0, header, part;
	ecb_t ready = ECB_POSTED;
	ecb_t *const events[2] = { &in.ecb, &ready };
	long port = 0, connection, result;

	for (; *p && *p != ' '; p++)
		if (length + 1 < sizeof(host))
			host[length++] = *p;
	host[length] = '\0';
	while (*p == ' ')
		p++;
	for (; *p >= '0' && *p <= '9'; p++)
		port = port * 10 + *p - '0';
	while (*p == ' ')
		p++;
	if (!parse_number(p, (long *)&total))
		return 8;

	connection = net_open(host, (int)port);
	if (connection < 0) {
		say("NETTEST: %s", error_text(connection));
		return 8;
	}
	header = format(request, 30, "SEND %ld\n", connection);
	start = clock_now();
	net_receive_start(connection, &in);
	while (received < total) {
		if (ready & ECB_POSTED && sent < total) {
			struct call_request call = {
				.service = "NETWORK", .data = request,
				.reply = empty, .ecb = &ready,
			};

			if (ready & CALL_FAILED) {
				say("NETTEST: sending: %s", error_text(
				    -(long)(ready & ECB_CODE & ~CALL_FAILED)));
				return 8;
			}
			part = total - sent < sizeof(out) ? total - sent
							  : sizeof(out);
			for (size_t i = 0; i < part; i++)
				request[header + i] = pattern(sent + i);
			call.length = header + part;
			result = SVC(SVC_CALL, &call, 0, 0);
			if (result < 0) {
				say("NETTEST: call: %s", error_text(result));
				return 8;
			}
			sent += part;
		}
		/* Once all is sent, only what comes back matters. */
		wait_any(events, sent < total ? 2 : 1);
		if (!(in.ecb & ECB_POSTED))
			continue;
		result = net_receive_result(&in);
		if (result <= 0) {
			say("NETTEST: receiving, after %lu bytes: %s",
			    received, error_text(result ? result : -E_END));
			return 8;
		}
		for (long i = 0; i < result; i++)
			if (in.data[i] != pattern(received + (size_t)i)) {
				say("NETTEST: byte %lu is wrong",
				    received + (size_t)i);
				return 8;
			}
		received += (size_t)result;
		net_receive_start(connection, &in);
	}
	net_close(connection);
	start = (clock_now() - start) / (CLOCK_SECOND / 1000) + 1;
	say("NETTEST: %lu bytes there and back, %lu KB/s", total,
	    total / start * 1000 / 1024);
	return 0;
}

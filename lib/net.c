/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include <stdarg.h>

#include <tims/net.h>

#define SERVICE "NETWORK"

long net_request(char *reply, size_t size, const char *request, ...)
{
	char line[400];
	va_list args;
	size_t length;
	long result;

	va_start(args, request);
	length = format_list(line, sizeof(line), request, args);
	va_end(args);
	result = call_service(SERVICE, line, length, reply, size - 1);
	reply[result < 0 ? 0 : (size_t)result < size ? (size_t)result
						     : size - 1] = '\0';
	return result;
}

long net_open(const char *host, int port)
{
	char reply[16];
	long number, result = net_request(reply, sizeof(reply), "OPEN %s %d",
					  host, port);

	if (result < 0)
		return result;
	return parse_number(reply, &number) ? number : -E_IO;
}

long net_send(long connection, const void *data, size_t length)
{
	char request[MESSAGE_MAX];
	size_t header, part;
	long result = 0;

	header = format(request, 30, "SEND %ld\n", connection);
	while (length > 0 && result >= 0) {
		part = length < NET_DATA_MAX ? length : NET_DATA_MAX;
		memcpy(request + header, data, part);
		result = call_service(SERVICE, request, header + part, NULL, 0);
		data = (const char *)data + part;
		length -= part;
	}
	return result;
}

long net_close(long connection)
{
	char reply[2];

	return net_request(reply, sizeof(reply), "CLOSE %ld", connection);
}

long net_receive_start(long connection, struct net_receive *r)
{
	char line[30];
	struct call_request request = {
		.service = SERVICE, .data = line,
		.reply = r->data, .reply_size = sizeof(r->data),
		.ecb = &r->ecb,
	};

	request.length = format(line, sizeof(line), "RECEIVE %ld",
				connection);
	return SVC(SVC_CALL, &request, 0, 0);
}

static long result_of(uint32_t ecb)
{
	uint32_t code = ecb & ECB_CODE;

	return code & CALL_FAILED ? -(long)(code & ~CALL_FAILED) : (long)code;
}

long net_receive_result(const struct net_receive *r)
{
	return result_of(r->ecb);
}

long net_send_start(long connection, struct net_sending *s, const void *data,
		    size_t length)
{
	struct call_request request = {
		.service = SERVICE, .data = s->request, .ecb = &s->ecb,
	};
	size_t header = format(s->request, 30, "SEND %ld\n", connection);

	if (length > NET_DATA_MAX)
		return -E_ARGUMENT;
	memcpy(s->request + header, data, length);
	request.length = header + length;
	return SVC(SVC_CALL, &request, 0, 0);
}

long net_send_result(const struct net_sending *s)
{
	return result_of(s->ecb);
}

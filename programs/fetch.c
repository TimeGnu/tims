/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * FETCH url dataset [TEXT]: get a file from a web server, with https so
 * that nobody on the way can read or change it, or with http.
 *
 * The dataset gets the file as it is, in STREAM format, or with TEXT its
 * lines as VARIABLE records. It appears only once the file is complete.
 */
#include <tims/channel.h>

#define REDIRECTS_MAX	5
#define HEADER_MAX	4096

struct url {
	char host[128], path[600];
	long port;
	bool secure;
};

#define PATIENCE	60		/* seconds */

static char in[NET_DATA_MAX];
static long at, length;			/* what is left of it */

static int out;				/* the dataset */
static bool as_text;
static char line[RECORD_MAX];
static size_t line_length;
static unsigned long total;

static int fail(const char *why)
{
	say("FETCH: %s", why);
	return 8;
}

/* ---- Input ------------------------------------------------------------ */

/* Make sure that there is data. Returns 0 at the end, or an error. */
static long fill(void)
{
	if (at < length)
		return length - at;
	at = 0;
	length = channel_receive(in, sizeof(in), PATIENCE);
	return length;
}

/* Read a line, without its end. False if the data ends first. */
static bool read_header(char *to, size_t size)
{
	size_t used = 0;

	while (fill() > 0) {
		char c = in[at++];

		if (c == '\n') {
			if (used > 0 && to[used - 1] == '\r')
				used--;
			to[used] = '\0';
			return true;
		}
		if (used + 1 < size)
			to[used++] = c;
	}
	return false;
}

/* ---- Output ----------------------------------------------------------- */

static long write_out(const char *data, long size)
{
	long result = 0;

	total += (unsigned long)size;
	if (!as_text)
		return put_record(out, data, (size_t)size);
	for (long i = 0; i < size && result >= 0; i++) {
		if (data[i] == '\n') {
			if (line_length > 0 && line[line_length - 1] == '\r')
				line_length--;
		} else {
			line[line_length++] = data[i];
			if (line_length < sizeof(line))
				continue;
		}
		result = put_record(out, line, line_length);
		line_length = 0;
	}
	return result;
}

/* Copy a number of bytes, or all there are if it is negative. */
static long copy(long size)
{
	long result, part;

	while (size != 0) {
		part = fill();
		if (part == 0)
			return size < 0 ? 0 : -E_CLOSED;
		if (part < 0)
			return part;
		if (size > 0 && part > size)
			part = size;
		result = write_out(in + at, part);
		if (result < 0)
			return result;
		at += part;
		if (size > 0)
			size -= part;
	}
	return 0;
}

/* A length in hexadecimal before each piece, and 0 after the last */
static long copy_chunks(void)
{
	char header[64];
	long size, result;

	for (;;) {
		if (!read_header(header, sizeof(header)))
			return -E_CLOSED;
		size = 0;
		for (char *p = header; ; p++) {
			char c = upper(*p);

			if (c >= '0' && c <= '9')
				size = size * 16 + c - '0';
			else if (c >= 'A' && c <= 'F')
				size = size * 16 + c - 'A' + 10;
			else if (p == header)
				return -E_ARGUMENT;
			else
				break;
			if (size > 1L << 40)
				return -E_ARGUMENT;
		}
		if (size == 0)
			return 0;
		result = copy(size);
		if (result < 0)
			return result;
		if (!read_header(header, sizeof(header)))
			return -E_CLOSED;
	}
}

/* ---- Addresses -------------------------------------------------------- */

static bool starts(const char *text, const char *with)
{
	for (; *with; text++, with++)
		if (upper(*text) != upper(*with))
			return false;
	return true;
}

/* Returns NULL, or what is wrong with it. */
static const char *parse_url(const char *text, struct url *url)
{
	char port[8];
	size_t used = 0;

	if (starts(text, "/"))
		goto path;		/* the same server again */
	if (starts(text, "https://")) {
		text += 8;
		url->secure = true;
	} else {
		if (url->secure)
			return "the server wants us to go on without "
			       "encryption";
		if (starts(text, "http://"))
			text += 7;
	}
	url->port = url->secure ? 443 : 80;
	for (; *text && *text != '/' && *text != ':'; text++)
		if (used + 1 < sizeof(url->host))
			url->host[used++] = *text;
	url->host[used] = '\0';
	if (*text == ':') {
		used = 0;
		for (text++; *text && *text != '/'; text++)
			if (used + 1 < sizeof(port))
				port[used++] = *text;
		port[used] = '\0';
		if (!parse_number(port, &url->port))
			return "not a port number";
	}
	if (!url->host[0])
		return "there is no host in the address";
path:
	if (strlen(text) >= sizeof(url->path))
		return "the address is too long";
	format(url->path, sizeof(url->path), "%s", *text ? text : "/");
	return NULL;
}

/* ---- One request ------------------------------------------------------ */

enum outcome { DONE, REDIRECTED, FAILED };

static const char *header_value(const char *header, const char *name)
{
	if (!starts(header, name) || header[strlen(name)] != ':')
		return NULL;
	for (header += strlen(name) + 1; *header == ' '; header++)
		;
	return header;
}

static enum outcome get(struct url *url, const char *dataset)
{
	char header[HEADER_MAX], request[900], target[700] = "";
	const char *value;
	bool chunked = false;
	long size = -1, result, status = 0;

	if (channel_open(url->host, (int)url->port, url->secure,
			 PATIENCE) < 0) {
		say("FETCH: %s: %s", url->host, channel_text());
		return FAILED;
	}
	at = length = 0;
	format(request, sizeof(request), "GET %s HTTP/1.1\r\nHost: %s",
	       url->path, url->host);
	if (url->port != (url->secure ? 443 : 80))
		format(request + strlen(request), 10, ":%ld", url->port);
	format(request + strlen(request), sizeof(request) - strlen(request),
	       "\r\nUser-Agent: TIMS\r\nAccept: */*\r\n"
	       "Connection: close\r\n\r\n");
	channel_send(request, strlen(request), PATIENCE);

	/* HTTP/1.1 200 OK; but skip any 1xx that come before. */
	do {
		if (!read_header(header, sizeof(header)) ||
		    !starts(header, "HTTP/1.")) {
			fail("the server's answer makes no sense");
			return FAILED;
		}
		for (value = header; *value && *value != ' '; value++)
			;
		for (status = 0, value += *value == ' ';
		     *value >= '0' && *value <= '9' && status < 1000; value++)
			status = status * 10 + *value - '0';
		format(request, sizeof(request), "%s", header);
		while (read_header(header, sizeof(header)) && header[0]) {
			value = header_value(header, "Content-Length");
			if (value && !parse_number(value, &size))
				size = -1;
			value = header_value(header, "Transfer-Encoding");
			if (value && starts(value, "chunked"))
				chunked = true;
			value = header_value(header, "Location");
			if (value)
				format(target, sizeof(target), "%s", value);
		}
	} while (status >= 100 && status < 200);

	if (status >= 301 && status <= 308 && status != 304 && target[0]) {
		channel_close();
		say("Moved to %s", target);
		value = parse_url(target, url);
		if (value) {
			fail(value);
			return FAILED;
		}
		return REDIRECTED;
	}
	if (status != 200) {
		say("FETCH: the server says: %s", request);
		return FAILED;
	}

	out = dataset_open(dataset, OPEN_OUTPUT,
			   as_text ? FORMAT_VARIABLE : FORMAT_STREAM, 0);
	if (out < 0) {
		say("%s: %s", dataset, error_text(out));
		return FAILED;
	}
	result = chunked ? copy_chunks() : copy(size);
	if (result >= 0 && line_length > 0)
		result = put_record(out, line, line_length);
	if (result >= 0) {
		result = dataset_close(out, true);
	} else {
		dataset_close(out, false);
		say("FETCH: after %lu bytes: %s", total,
		    result == -E_CLOSED || result == -E_SECURE ||
		    result == -E_TIMEOUT ? "the file is not complete"
					 : error_text(result));
		return FAILED;
	}
	channel_close();
	if (result < 0) {
		say("%s: %s", dataset, error_text(result));
		return FAILED;
	}
	return DONE;
}

/* ---- Start ------------------------------------------------------------ */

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
	char address[PARAMETER_SIZE], typed[PARAMETER_SIZE], word[8];
	char dataset[FULL_NAME_SIZE], user[9];
	static struct url url;
	const char *wrong;
	unsigned long start = clock_now(), took;
	enum outcome outcome = REDIRECTED;
	size_t name;

	take(&parameter, address, sizeof(address));
	take(&parameter, typed, sizeof(typed));
	take(&parameter, word, sizeof(word));
	make_upper(typed);
	make_upper(word);
	if (!typed[0] || (word[0] && strcmp(word, "TEXT") != 0)) {
		say("Usage: FETCH https://host/file dataset [TEXT]");
		return 8;
	}
	as_text = word[0];

	/* We can write only to datasets of our own, or perhaps SYSTEM. */
	session_user(user);
	name = strlen(user);
	if ((memcmp(typed, user, name) == 0 && typed[name] == '.') ||
	    memcmp(typed, "SYSTEM.", 7) == 0)
		name = 0;
	if (strlen(typed) + name + 1 >= sizeof(dataset))
		return fail("the dataset name is too long");
	if (name)
		format(dataset, sizeof(dataset), "%s.%s", user, typed);
	else
		format(dataset, sizeof(dataset), "%s", typed);

	wrong = parse_url(address, &url);
	if (wrong)
		return fail(wrong);
	for (int i = 0; outcome == REDIRECTED; i++) {
		if (i > REDIRECTS_MAX)
			return fail("the server sends us round in circles");
		outcome = get(&url, dataset);
	}
	if (outcome == FAILED)
		return 8;
	took = (clock_now() - start) / (CLOCK_SECOND / 1000) + 1;
	say("%lu bytes written to %s, %lu KB/s", total, dataset,
	    total * 1000 / took / 1024);
	return 0;
}

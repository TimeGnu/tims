/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include <tims/tims.h>

char upper(char c)
{
	return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

void make_upper(char *s)
{
	for (; *s; s++)
		*s = upper(*s);
}

bool parse_number(const char *s, long *value)
{
	bool minus = *s == '-';
	long n = 0;
	int digits;

	if (minus)
		s++;
	for (digits = 0; *s >= '0' && *s <= '9'; s++, digits++)
		n = n * 10 + (*s - '0');
	*value = minus ? -n : n;
	return digits > 0 && digits < 19 && *s == '\0';
}

long read_line(char *buffer, size_t size)
{
	ecb_t ecb = 0;
	long length;

	while ((length = tget(buffer, size - 1, &ecb)) == -E_WAIT)
		wait_for(&ecb);
	if (length < 0) {
		buffer[0] = '\0';
		return length;
	}
	if ((size_t)length > size - 1)
		length = (long)size - 1;
	buffer[length] = '\0';
	return length;
}

long read_password(char *buffer, size_t size)
{
	tmode(TMODE_HIDDEN);
	return read_line(buffer, size);
}

static bool is_leap(unsigned long year)
{
	return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

void format_time(char *to, unsigned long clock)
{
	static const unsigned char month_days[12] = {
		31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
	};
	unsigned long seconds = clock / CLOCK_SECOND, days = seconds / 86400;
	unsigned long year = 1900, month = 0, length;

	while (days >= (length = is_leap(year) ? 366 : 365)) {
		days -= length;
		year++;
	}
	while (days >= (length = month_days[month] +
				 (month == 1 && is_leap(year)))) {
		days -= length;
		month++;
	}
	format(to, 20, "%04lu-%02lu-%02lu %02lu:%02lu:%02lu", year, month + 1,
	       days + 1, seconds / 3600 % 24, seconds / 60 % 60, seconds % 60);
}

long call_service(const char *service, const void *data, size_t length,
		  void *reply, size_t reply_size)
{
	ecb_t ecb;
	struct call_request request = {
		.data = data, .length = length,
		.reply = reply, .reply_size = reply_size, .ecb = &ecb,
	};
	uint32_t code;
	long result;

	if (strlen(service) >= sizeof(request.service))
		return -E_NAME;
	memcpy(request.service, service, strlen(service) + 1);
	result = SVC(SVC_CALL, &request, 0, 0);
	if (result < 0)
		return result;
	code = wait_for(&ecb);
	return code & CALL_FAILED ? -(long)(code & ~CALL_FAILED) : (long)code;
}

const char *error_text(long error)
{
	switch (-error) {
	case E_ARGUMENT: return "that cannot be done with this";
	case E_ADDRESS: return "bad storage address";
	case E_NOT_FOUND: return "not found";
	case E_LIMIT: return "a system limit was reached";
	case E_NOT_PROGRAM: return "not a program";
	case E_NAME: return "not a valid name";
	case E_BUSY: return "in use";
	case E_EXISTS: return "already exists or is not empty";
	case E_END: return "no more data";
	case E_SPACE: return "the disk is full";
	case E_IO: return "disk error";
	case E_ACCESS: return "you are not allowed to do that";
	case E_SERVICE: return "that service is not running";
	case E_NETWORK: return "there is no network";
	case E_HOST: return "no such host is known";
	case E_REFUSED: return "the other side refused";
	case E_TIMEOUT: return "no answer";
	case E_CLOSED: return "the connection has ended";
	case E_SECURE: return "no safe connection is possible";
	default: return "unknown error";
	}
}

int stream_open(struct stream *stream, const char *logical, int mode)
{
	char dataset[FULL_NAME_SIZE];

	stream->dataset = 0;
	if (assigned(logical, dataset) < 0)
		return 0;
	stream->dataset = dataset_open(dataset, mode, 0, 0);
	return stream->dataset < 0 ? stream->dataset : 0;
}

long stream_get(struct stream *stream, char *buffer, size_t size)
{
	long length;

	if (stream->dataset)
		return get_record(stream->dataset, buffer, size);
	length = read_line(buffer, size);
	return length == 0 ? -E_END : length;
}

long stream_put(struct stream *stream, const char *text, size_t length)
{
	if (stream->dataset)
		return put_record(stream->dataset, text, length);
	return tput(text, length < 120 ? length : 120);
}

long stream_close(struct stream *stream, bool keep)
{
	return stream->dataset ? dataset_close(stream->dataset, keep) : 0;
}

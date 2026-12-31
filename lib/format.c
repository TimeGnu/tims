/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include <stdarg.h>

#include <tims/tims.h>

struct out {
	char *to;
	size_t size, length;
};

static void put(struct out *out, char c)
{
	if (out->length + 1 < out->size)
		out->to[out->length++] = c;
}

/* %s %c %d %u %x with l, zero or space padding, and - for left-justify */
static size_t format_list(char *to, size_t size, const char *f, va_list args)
{
	struct out out = { to, size, 0 };

	for (; *f; f++) {
		char digits[24], pad = ' ';
		const char *text = digits;
		size_t width = 0, length = 0;
		bool left = false, wide = false, minus = false;
		unsigned long value, base = 10;

		if (*f != '%') {
			put(&out, *f);
			continue;
		}
		f++;
		if (*f == '-') {
			left = true;
			f++;
		}
		if (*f == '0')
			pad = '0';
		while (*f >= '0' && *f <= '9')
			width = width * 10 + (size_t)(*f++ - '0');
		if (*f == 'l' || *f == 'z') {
			wide = true;
			f++;
		}
		switch (*f) {
		case 's':
			text = va_arg(args, const char *);
			length = strlen(text);
			break;
		case 'c':
			digits[0] = (char)va_arg(args, int);
			length = 1;
			break;
		case 'd':
		case 'u':
		case 'x':
			if (wide)
				value = va_arg(args, unsigned long);
			else if (*f == 'd')
				value = (unsigned long)(long)va_arg(args, int);
			else
				value = va_arg(args, unsigned int);
			if (*f == 'x')
				base = 16;
			if (*f == 'd' && (long)value < 0) {
				minus = true;
				value = -value;
			}
			length = sizeof(digits);
			do {
				digits[--length] =
					"0123456789ABCDEF"[value % base];
				value /= base;
			} while (value);
			if (minus)
				digits[--length] = '-';
			text = digits + length;
			length = sizeof(digits) - length;
			break;
		default:
			digits[0] = *f;
			length = 1;
			break;
		}
		if (!left)
			for (size_t i = length; i < width; i++)
				put(&out, pad);
		for (size_t i = 0; i < length; i++)
			put(&out, text[i]);
		if (left)
			for (size_t i = length; i < width; i++)
				put(&out, ' ');
	}
	if (size > 0)
		to[out.length] = '\0';
	return out.length;
}

size_t format(char *to, size_t size, const char *f, ...)
{
	va_list args;
	size_t length;

	va_start(args, f);
	length = format_list(to, size, f, args);
	va_end(args);
	return length;
}

void say(const char *f, ...)
{
	char line[121];
	va_list args;
	size_t length;

	va_start(args, f);
	length = format_list(line, sizeof(line), f, args);
	va_end(args);
	tput(line, length);
}

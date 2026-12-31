/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Operator console: a 3215 (or the older 1052) in line mode.
 */
#include <stdarg.h>

#include "console.h"
#include "cpu.h"
#include "ebcdic.h"
#include "io.h"
#include "storage.h"
#include "terminal.h"
#include "waitcode.h"

#define CCW_WRITE_LINE	0x09		/* write, then carrier return */
#define CCW_READ_LINE	0x0a
#define LINE_MAX	120

static u32 console_subchannel;
static u16 console_number;

static bool is_console(u32 subchannel)
{
	static u8 id[8] __attribute__((aligned(8)));
	struct ccw sense_id = {
		.command = CCW_SENSE_ID,
		.flags = CCW_SUPPRESS_LENGTH,
		.count = 7,
		.address = (u32)(uintptr_t)id,
	};
	u16 type;

	if (io_enable(subchannel) != IO_OK ||
	    io_run(subchannel, &sense_id) != IO_OK)
		return false;
	type = (u16)(id[1] << 8 | id[2]);
	return id[0] == 0xff && (type == 0x3215 || type == 0x1052);
}

void console_init(void)
{
	u32 subchannel;
	u16 device;
	bool valid;

	for (subchannel = FIRST_SUBCHANNEL;
	     subchannel <= LAST_SUBCHANNEL &&
	     io_probe(subchannel, &valid, &device); subchannel++) {
		if (valid && is_console(subchannel)) {
			console_subchannel = subchannel;
			console_number = device;
			return;
		}
	}
	stop(WAIT_NO_CONSOLE);
}

u16 console_device(void)
{
	return console_number;
}

/* The operator has typed a line. */
static void console_attention(void)
{
	static u8 buffer[LINE_MAX + 1] __attribute__((aligned(8)));
	static bool abandoned;
	char text[LINE_MAX + 1];
	struct ccw read = {
		.command = CCW_READ_LINE,
		.flags = CCW_SUPPRESS_LENGTH,
		.count = LINE_MAX,
		.address = (u32)(uintptr_t)buffer,
	};
	size_t length = LINE_MAX;

	/*
	 * For an empty line there is nothing to read, and the device waits
	 * for the next one. So do not wait long; and if a read is given up,
	 * expect the next line to turn up in the buffer all the same.
	 * Zeros mark the end, since they cannot be typed.
	 */
	if (!abandoned || buffer[0] == 0) {
		memset(buffer, 0, sizeof(buffer));
		abandoned = io_run_for(console_subchannel, &read,
				       TOD_SECOND / 5) != IO_OK;
	} else {
		abandoned = false;
	}
	while (length > 0 && buffer[length - 1] == 0)
		length--;
	ebcdic_to_utf8(text, buffer, length);
	text[length] = '\0';
	terminal_input(&console_terminal, text, length);
}

void console_accept_input(void)
{
	io_on_attention(console_subchannel, console_attention);
}

struct line {
	char text[LINE_MAX];
	size_t length;
};

static void put(struct line *line, char c)
{
	if (line->length < LINE_MAX)
		line->text[line->length++] = c;
}

static void put_number(struct line *line, u64 value, unsigned int base,
		       int min_digits)
{
	char digits[20];
	int count = 0;

	do {
		digits[count++] = "0123456789ABCDEF"[value % base];
		value /= base;
	} while (value != 0 ||
		 (count < min_digits && count < (int)sizeof(digits)));
	while (count > 0)
		put(line, digits[--count]);
}

void console_line(const char *format, ...)
{
	static u8 buffer[LINE_MAX];
	struct line line = { .length = 0 };
	struct ccw write;
	const char *s;
	va_list args;
	int width;

	if (console_subchannel == 0)	/* too early to say anything */
		return;

	va_start(args, format);
	for (; *format; format++) {
		if (*format != '%') {
			put(&line, *format);
			continue;
		}
		width = 0;
		while (*++format >= '0' && *format <= '9')
			width = width * 10 + *format - '0';
		switch (*format) {
		case 's':
			for (s = va_arg(args, const char *); *s; s++)
				put(&line, *s);
			break;
		case 'u':
			put_number(&line, va_arg(args, u64), 10, width);
			break;
		case 'x':
			put_number(&line, va_arg(args, u64), 16, width);
			break;
		default:
			put(&line, '?');
			break;
		}
	}
	va_end(args);

	if (line.length == 0)		/* a CCW count may not be zero */
		put(&line, ' ');

	write = (struct ccw) {
		.command = CCW_WRITE_LINE,
		.flags = CCW_SUPPRESS_LENGTH,
		.count = (u16)utf8_to_ebcdic(buffer, line.text, line.length),
		.address = (u32)(uintptr_t)buffer,
	};
	if (io_run(console_subchannel, &write) != IO_OK)
		stop(WAIT_CONSOLE_ERROR);
}

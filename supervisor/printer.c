/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "printer.h"
#include "console.h"
#include "ebcdic.h"
#include "io.h"
#include "task.h"

#define CCW_WRITE_SPACE		0x09
#define CCW_SKIP_TO_TOP		0x8b

/*
 * Old printers cannot say what they are, so take one that will not say
 * if it is at the customary address.
 */
#define CUSTOMARY_DEVICE	0x000e

static u32 printer;			/* subchannel, or 0 */
static struct lock printer_lock;

void printer_init(void)
{
	u32 subchannel;
	u16 device;
	bool valid;
	u8 id[8];

	for (subchannel = FIRST_SUBCHANNEL;
	     subchannel <= LAST_SUBCHANNEL && !printer &&
	     io_probe(subchannel, &valid, &device); subchannel++)
		if (valid && (io_identify(subchannel, id)
			      ? (id[4] == 0x14 && id[5] == 0x03) ||
				(id[4] == 0x32 && id[5] == 0x11)
			      : device == CUSTOMARY_DEVICE)) {
			printer = subchannel;
			console_line("Printer %04x", (u64)device);
		}
}

int printer_line(const char *text, u64 length, bool new_page)
{
	static u8 buffer[PRINTER_COLUMNS] __attribute__((aligned(8)));
	static struct ccw program[2];
	enum io_result result;
	int i = 0;

	if (!printer)
		return -E_NOT_FOUND;
	lock_get(&printer_lock);
	length = utf8_to_ebcdic(buffer, text, length);
	if (length == 0)
		buffer[length++] = 0x40;
	if (new_page)
		program[i++] = (struct ccw) {
			CCW_SKIP_TO_TOP,
			CCW_CHAIN_COMMAND | CCW_SUPPRESS_LENGTH, 1,
			(u32)(u64)buffer };
	program[i] = (struct ccw) { CCW_WRITE_SPACE, CCW_SUPPRESS_LENGTH,
				    (u16)length, (u32)(u64)buffer };
	result = io_wait(printer, program);
	lock_put(&printer_lock);
	return result == IO_OK ? 0 : -E_IO;
}

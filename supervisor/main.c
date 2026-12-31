/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "console.h"
#include "cpu.h"
#include "io.h"
#include "waitcode.h"

void __attribute__((noreturn)) supervisor_main(u32 ipl_subchannel);

void supervisor_main(u32 ipl_subchannel)
{
	u64 id = cpu_id();
	u16 ipl_device = 0;
	bool valid;

	console_init();
	io_probe(ipl_subchannel, &valid, &ipl_device);

	console_line("TIMS " TIMS_VERSION);
	console_line("Time-sharing Interactive Multi-user System");
	console_line("Free software: GPL-3.0-or-later, with no warranty.");
	console_line(" ");
	console_line("Loaded from device %x, console %x",
		     (u64)ipl_device, (u64)console_device());
	console_line("CPU type %x, main storage %u MB",
		     id >> 16 & 0xffff, storage_size() >> 20);
	console_line("Hello from the supervisor. Nothing more to run yet.");
	stop(WAIT_NORMAL);
}

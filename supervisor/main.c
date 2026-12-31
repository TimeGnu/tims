/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "clock.h"
#include "console.h"
#include "cpu.h"
#include "interrupt.h"
#include "io.h"

void __attribute__((noreturn)) supervisor_main(u32 ipl_subchannel);

static void greet(u32 ipl_subchannel)
{
	u64 id = cpu_id();
	u16 ipl_device = 0;
	bool valid;

	io_probe(ipl_subchannel, &valid, &ipl_device);

	console_line("TIMS " TIMS_VERSION);
	console_line("Time-sharing Interactive Multi-user System");
	console_line("Free software: GPL-3.0-or-later, with no warranty.");
	console_line(" ");
	console_line("Loaded from device %04x, console %04x",
		     (u64)ipl_device, (u64)console_device());
	console_line("CPU type %04x, main storage %u MB",
		     id >> 16 & 0xffff, storage_size() >> 20);
}

/* Let the clock run for a second and compare it with the time of day. */
static void check_clock(void)
{
	u64 start = tod_clock();
	u64 milliseconds;

	clock_init();
	while (clock_ticks() < TICKS_PER_SECOND)
		interrupt_wait();
	milliseconds = (tod_clock() - start) / (TOD_SECOND / 1000);
	console_line("Clock: %u ticks in %u.%03u seconds", clock_ticks(),
		     milliseconds / 1000, milliseconds % 1000);
}

static void show_time(void)
{
	struct date_time now = clock_date(tod_clock());

	console_line("%04u-%02u-%02u %02u:%02u:%02u UTC, up %u seconds",
		     now.year, now.month, now.day, now.hour, now.minute,
		     now.second, clock_uptime());
}

/* Deliberate failures, built only by "make check" */
static void __attribute__((noinline)) test_failures(void)
{
#ifdef TEST_FAULT
	asm volatile(".globl test_fault\ntest_fault: .short 0");
#endif
#ifdef TEST_BAD_STACK
	asm volatile("lghi %r15,-8\n.short 0");
#endif
	asm volatile("");
}

void supervisor_main(u32 ipl_subchannel)
{
	console_init();
	interrupt_init();
	greet(ipl_subchannel);
	check_clock();
	show_time();
	test_failures();
	console_line("TIMS is ready.");

	for (;;) {
		if (interrupt_key_pressed())
			show_time();
		interrupt_wait();
	}
}

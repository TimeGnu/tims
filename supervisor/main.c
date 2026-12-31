/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "clock.h"
#include "console.h"
#include "cpu.h"
#include "interrupt.h"
#include "io.h"
#include "storage.h"
#include "task.h"
#include "volume.h"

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

static void test_large(void)
{
#ifdef TEST_LARGE
	extern const u64 large_marker;

	if (large_marker == 0x54494d53c0dec0de)
		console_line("Large supervisor is complete");
#endif
}

/* Check protection and time-sharing; also only for "make check" */
static void test_sessions(void)
{
#ifdef TEST_DISK
	struct session *d = session_start("DISKTEST", SESSION_INTERACTIVE,
					  "DISKTEST", TEST_DISK, KEY_COMMAND);

	if (d) {
		d->privileges = PRIVILEGE_STORAGE;
		console_line("Session ended with code %x",
			     (u64)session_finish(d));
	}
#endif
#ifdef TEST_SESSIONS
	struct session *a, *b;
	u64 before = storage_free_frames();

	a = session_start("ALICE", SESSION_INTERACTIVE, "COUNT", "ALICE",
			  KEY_COMMAND);
	b = session_start("BOB", SESSION_INTERACTIVE, "COUNT", "BOB",
			  KEY_COMMAND);
	session_finish(a);
	session_finish(b);
	a = session_start("SELFTEST", SESSION_INTERACTIVE, "SELFTEST", "",
			  KEY_COMMAND);
	console_line("Session ended with code %x", (u64)session_finish(a));
	console_line("Frames lost: %u", before - storage_free_frames());
#endif
}

void supervisor_main(u32 ipl_subchannel)
{
	console_init();
	interrupt_init();
	storage_init();
	task_init();
	greet(ipl_subchannel);
	check_clock();
	show_time();
	test_failures();
	volume_init(ipl_subchannel);
	console_line("TIMS is ready.");
	test_large();
	test_sessions();

	for (;;) {
		if (interrupt_key_pressed())
			show_time();
		task_block();
	}
}

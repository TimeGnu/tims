/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "clock.h"
#include "console.h"
#include "cpu.h"
#include "display.h"
#include "interrupt.h"
#include "io.h"
#include "storage.h"
#include "terminal.h"
#include "task.h"
#include "volume.h"
#include "waitcode.h"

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
					  "DISKTEST", TEST_DISK, KEY_COMMAND, &console_terminal);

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
			  KEY_COMMAND, &console_terminal);
	b = session_start("BOB", SESSION_INTERACTIVE, "COUNT", "BOB",
			  KEY_COMMAND, &console_terminal);
	session_finish(a);
	session_finish(b);
	a = session_start("SELFTEST", SESSION_INTERACTIVE, "SELFTEST", "",
			  KEY_COMMAND, &console_terminal);
	console_line("Session ended with code %x", (u64)session_finish(a));
	console_line("Frames lost: %u", before - storage_free_frames());
#endif
}

#define FAILURES_MAX	3
#define FAILURE_PERIOD	(5 * 60 * TOD_SECOND)

static bool shutting_down;

void supervisor_shut_down(void)
{
	shutting_down = true;
	task_wake(&supervisor_task);
}

/* Has something happened to a terminal that is not dealt with yet? */
static bool sessions_need_attention(void)
{
	struct terminal *t;

	for (t = terminals; t < terminals + terminal_count; t++)
		if (t->ended ||
		    (t->connected && !t->session && !t->given_up))
			return true;
	return false;
}

static void session_failed(struct terminal *t, u32 code)
{
	console_line("The session on %04x failed, code %x", (u64)t->device,
		     (u64)code);
	/* Is this the last of too many failures in a short time? */
	t->failure = (t->failure + 1) % FAILURES_MAX;
	if (t->failed_at[t->failure] &&
	    tod_clock() - t->failed_at[t->failure] < FAILURE_PERIOD) {
		t->given_up = true;
		console_line("It will not be started again");
	}
	t->failed_at[t->failure] = tod_clock();
}

static void start_session(struct terminal *t)
{
	static const char *const welcome[] = {
		"TIMS " TIMS_VERSION,
		"Time-sharing Interactive Multi-user System",
		"Free software: GPL-3.0-or-later, with no warranty.",
		"",
	};
	size_t i;

	if (t->display) {
		display_clear(t);
		for (i = 0; i < sizeof(welcome) / sizeof(welcome[0]); i++)
			display_append(t, welcome[i], strlen(welcome[i]));
	}
	if (!session_start(t->display ? "TERMINAL" : "CONSOLE",
			   SESSION_INTERACTIVE, "COMMAND", "", KEY_COMMAND,
			   t)) {
		t->given_up = true;
		console_line("COMMAND cannot be started on %04x",
			     (u64)t->device);
	}
}

/*
 * Keep a command session on every connected terminal until the system
 * shuts down. The session table and the terminals change only while this
 * task waits, so it looks at everything again each time it wakes.
 */
static void run_sessions(void)
{
	struct terminal *t;
	u32 code;

#if defined(TEST_SESSIONS) || defined(TEST_DISK)
	console_terminal.given_up = true;	/* the tests have no users */
#endif
	while (!shutting_down) {
		if (interrupt_key_pressed())
			show_time();
		for (t = terminals; t < terminals + terminal_count; t++) {
			if (t->ended) {
				code = session_finish(t->ended);
				t->ended = NULL;
				/* 222: we ended it, as the user had gone */
				if (code & ECB_ABENDED &&
				    SYSTEM_CODE(code) != 0x222)
					session_failed(t, code);
			}
			if (t->connected && !t->session && !t->given_up)
				start_session(t);
			/* It may have gone while the session was starting. */
			if (!t->connected && t->session && t->session->root)
				task_kill(t->session->root,
					  ECB_ABENDED | 0x222U << 12);
		}
		if (!sessions_need_attention() && !shutting_down)
			task_block();
	}
	for (t = terminals; t < terminals + terminal_count; t++) {
		if (t->display && t->session)
			display_append(t, "TIMS is shutting down", 21);
		if (t->session && t->session->root)
			task_kill(t->session->root,
				  ECB_ABENDED | 0x222U << 12);
	}
	for (t = terminals; t < terminals + terminal_count; t++) {
		while (t->session)
			task_block();
		if (t->ended)
			session_finish(t->ended);
	}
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
	console_accept_input();
	terminal_init();
	run_sessions();

	console_line("TIMS has shut down. It is safe to stop the machine.");
	stop(WAIT_NORMAL);
}

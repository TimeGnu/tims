/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "clock.h"
#include "console.h"
#include "cpu.h"
#include "display.h"
#include "interrupt.h"
#include "io.h"
#include "link.h"
#include "lowcore.h"
#include "printer.h"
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
#ifdef TEST_SVC
	asm volatile("svc 5");
#endif
#ifdef TEST_MACHINE
	/* There is no way to break the hardware, so pretend that it did. */
	LOWCORE->machine_code = 0x8000000000000000;
	LOWCORE->old_psw[INTERRUPT_MACHINE].mask = PSW_SUPERVISOR;
	LOWCORE->old_psw[INTERRUPT_MACHINE].address = (u64)test_failures;
	asm volatile("lpswe %0" : :
		     "Q" (LOWCORE->new_psw[INTERRUPT_MACHINE]) : "memory");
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

/* The tests that run without users need no services either. */
#if defined(TEST_SESSIONS) || defined(TEST_DISK)
#define NORMAL_SYSTEM	false
#else
#define NORMAL_SYSTEM	true
#endif

static bool shutting_down;

/* When something last failed; see failed_too_often(). */
struct failures {
	u64 at[FAILURES_MAX];
	int last;
};

/* Services, in the order they start */
static struct {
	const char *name, *program;
	struct session *session;
	struct failures failures;
	bool given_up;
} services[] = {
	{ .name = "SPOOL", .program = "SPOOL" },
	{ .name = "MAIL", .program = "MAILER" },
	{ .name = "NETWORK", .program = "NETWORK" },
	{ .name = "POST", .program = "POST" },
};

#define SERVICES ((int)(sizeof(services) / sizeof(services[0])))

static struct failures terminal_failures[TERMINALS_MAX];

void supervisor_shut_down(void)
{
	shutting_down = true;
	task_wake(&supervisor_task);
}

bool supervisor_restart(const char *service)
{
	for (int i = 0; i < SERVICES; i++) {
		if (memcmp(services[i].name, service, strlen(service) + 1))
			continue;
		if (services[i].session && services[i].session->root)
			task_kill(services[i].session->root,
				  ECB_ABENDED | 0x222U << 12);
		services[i].given_up = false;
		task_wake(&supervisor_task);
		return true;
	}
	return false;
}

/* Record a failure. Is it one too many within a short time? */
static bool failed_too_often(struct failures *f)
{
	u64 now = tod_clock(), oldest;

	f->last = (f->last + 1) % FAILURES_MAX;
	f->at[f->last] = now;
	oldest = f->at[(f->last + 1) % FAILURES_MAX];
	return oldest && now - oldest < FAILURE_PERIOD;
}

/* Has something happened to a session that is not dealt with yet? */
static bool sessions_need_attention(void)
{
	struct terminal *t;

	for (int i = 0; NORMAL_SYSTEM && i < SERVICES; i++)
		if (services[i].session ? services[i].session->ended
					: !services[i].given_up)
			return true;
	for (t = terminals; t < terminals + terminal_count; t++)
		if (t->ended ||
		    (t->connected && !t->session && !t->given_up))
			return true;
	return false;
}

/* Start services, and start them again when they fail. */
static void run_services(void)
{
	for (int i = 0; i < SERVICES; i++) {
		struct session *s = services[i].session;
		u32 code;

		if (s && s->ended) {
			code = session_finish(s);
			console_line("Service %s ended, code %x",
				     services[i].name, (u64)code);
			services[i].session = NULL;
			/* 222: someone meant it to */
			if (SYSTEM_CODE(code) != 0x222 &&
			    failed_too_often(&services[i].failures)) {
				services[i].given_up = true;
				console_line("It will not be started again");
			}
		}
		if (services[i].session || services[i].given_up)
			continue;
		s = session_start(services[i].name, SESSION_SERVICE,
				  services[i].program, "", KEY_SERVICE, NULL);
		if (!s) {
			console_line("Service %s cannot be started",
				     services[i].name);
			services[i].given_up = true;
			continue;
		}
		memcpy(s->user, "SYSTEM", 7);
		services[i].session = s;
	}
}

static void session_failed(struct terminal *t, u32 code)
{
	console_line("The session on %04x failed, code %x", (u64)t->device,
		     (u64)code);
	if (failed_too_often(&terminal_failures[t - terminals])) {
		t->given_up = true;
		console_line("It will not be started again");
	}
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

	console_terminal.given_up = !NORMAL_SYSTEM;
	while (!shutting_down) {
		if (NORMAL_SYSTEM)
			run_services();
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
	for (t = terminals; t < terminals + terminal_count; t++)
		if (t->display && t->session)
			display_append(t, "TIMS is shutting down", 21);
	session_end_all(false);
	session_end_all(true);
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
	link_init();
	printer_init();		/* before terminals begin I/O of their own */
	terminal_init();
	run_sessions();

	console_line("TIMS has shut down. It is safe to stop the machine.");
	stop(WAIT_NORMAL);
}

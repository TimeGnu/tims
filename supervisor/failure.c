/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "failure.h"
#include "console.h"
#include "waitcode.h"

#define PER_EVENT	0x0080
#define MAX_CALLERS	12
#define SAVED_R14	112		/* offset in a stack frame */

extern const char __text_start[], __text_end[], __bss_start[], __bss_end[];

static const char *program_check_name(u16 code)
{
	switch (code) {
	case 0x01: return "operation";
	case 0x02: return "privileged operation";
	case 0x03: return "execute";
	case 0x04: return "protection";
	case 0x05: return "addressing";
	case 0x06: return "specification";
	case 0x07: return "data";
	case 0x08: return "fixed-point overflow";
	case 0x09: return "fixed-point divide";
	case 0x10: return "segment translation";
	case 0x11: return "page translation";
	case 0x12: return "translation specification";
	case 0x13: return "special operation";
	case 0x15: return "operand";
	case 0x38: return "ASCE type";
	case 0x39: return "region first translation";
	case 0x3a: return "region second translation";
	case 0x3b: return "region third translation";
	default: return "other";
	}
}

/* These leave the PSW at the failing instruction; the rest go past it. */
static bool is_translation(u16 code)
{
	return code == 0x10 || code == 0x11 || (code >= 0x38 && code <= 0x3b);
}

static bool in_text(u64 address)
{
	return address >= (u64)__text_start && address < (u64)__text_end;
}

/* All supervisor stacks are in .bss. Trust nothing that is not. */
static bool is_stack(u64 address)
{
	return address % 8 == 0 && address >= (u64)__bss_start &&
	       address <= (u64)__bss_end - 160;
}

static void show_callers(u64 frame)
{
	u64 caller, address;
	int i;

	for (i = 0; i < MAX_CALLERS && is_stack(frame); i++) {
		caller = *(const u64 *)frame;
		if (caller <= frame || !is_stack(caller))
			break;
		address = *(const u64 *)(caller + SAVED_R14);
		if (!in_text(address))
			break;
		console_line("  called from %016x", address);
		frame = caller;
	}
}

static void __attribute__((noreturn))
report(const struct interrupt_frame *frame, u64 wait_code)
{
	int i;

	console_line("  PSW     %016x %016x",
		     frame->psw.mask, frame->psw.address);
	for (i = 0; i < 16; i += 4)
		console_line("  R%02u-%02u  %016x %016x %016x %016x",
			     (u64)i, (u64)i + 3, frame->gr[i],
			     frame->gr[i + 1], frame->gr[i + 2],
			     frame->gr[i + 3]);
	/* A function that calls nothing keeps its caller only in R14. */
	if (in_text(frame->gr[14]))
		console_line("  last return address %016x", frame->gr[14]);
	show_callers(frame->gr[15]);
	console_line("TIMS cannot continue. Wait code %03x.", wait_code);
	stop(wait_code);
}

void fail(const struct interrupt_frame *frame, u64 wait_code,
	  const char *reason, u64 value)
{
	console_line("*** SUPERVISOR FAILURE ***");
	console_line(reason, value);
	report(frame, wait_code);
}

void fail_program_check(const struct interrupt_frame *frame, u16 code,
			u16 length)
{
	u64 address = frame->psw.address;

	code &= (u16)~PER_EVENT;
	if (!is_translation(code))
		address -= length;
	console_line("*** SUPERVISOR FAILURE ***");
	console_line("program check %04x (%s) at %016x",
		     (u64)code, program_check_name(code), address);
	report(frame, WAIT_PROGRAM_CHECK);
}

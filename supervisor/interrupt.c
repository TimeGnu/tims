/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "interrupt.h"
#include "clock.h"
#include "console.h"
#include "failure.h"
#include "io.h"
#include "lowcore.h"
#include "storage.h"
#include "task.h"
#include "terminal.h"
#include "waitcode.h"

#define EXTERNAL_KEY			0x0040
#define EXTERNAL_CLOCK_COMPARATOR	0x1004
#define EXTERNAL_CPU_TIMER		0x1005
#define EXTERNAL_SERVICE		0x2401

/* Control register 0: which external interrupts to accept */
#define CR0_CLOCK_COMPARATOR		0x800ULL
#define CR0_KEY				0x040ULL
#define CR0_CPU_TIMER			0x400ULL
#define CR0_SERVICE			0x200ULL
#define CR0_ALL_FLOATING_POINT		0x40000ULL

void restart_entry(void);
void external_entry(void);
void svc_entry(void);
void program_entry(void);
void machine_entry(void);
void io_entry(void);

/* Called from entry.S */
void restart_interrupt(struct interrupt_frame *frame);
void external_interrupt(struct interrupt_frame *frame);
void svc_interrupt(struct interrupt_frame *frame);
void program_interrupt(struct interrupt_frame *frame);
void machine_interrupt(struct interrupt_frame *frame);
void io_interrupt(struct interrupt_frame *frame);

static volatile bool key_pressed;
static volatile bool service_done;

void interrupt_init(void)
{
	static void (*const entries[INTERRUPT_CLASSES])(void) = {
		[INTERRUPT_RESTART] = restart_entry,
		[INTERRUPT_EXTERNAL] = external_entry,
		[INTERRUPT_SVC] = svc_entry,
		[INTERRUPT_PROGRAM] = program_entry,
		[INTERRUPT_MACHINE] = machine_entry,
		[INTERRUPT_IO] = io_entry,
	};
	u64 cr0 = CR0_CLOCK_COMPARATOR | CR0_KEY | CR0_CPU_TIMER |
		  CR0_SERVICE | CR0_ALL_FLOATING_POINT;
	u64 cr6 = 0xff000000, zero = 0;	/* all I/O interrupt classes */
	int i;

	for (i = 0; i < INTERRUPT_CLASSES; i++) {
		LOWCORE->new_psw[i].mask = PSW_SUPERVISOR;
		LOWCORE->new_psw[i].address = (u64)entries[i];
	}
	asm volatile("lctlg 0,0,%0" : : "Q" (cr0) : "memory");
	asm volatile("lctlg 6,6,%0" : : "Q" (cr6) : "memory");
	/* A zero key mask here means that no program can change its key. */
	asm volatile("lctlg 3,3,%0" : : "Q" (zero) : "memory");
}

void interrupt_wait(void)
{
	struct psw psw = {
		PSW_SUPERVISOR | PSW_IO | PSW_EXTERNAL | PSW_MACHINE |
		PSW_WAIT, 0
	};
	u64 scratch;
	u8 old_mask;

	asm volatile(
		"	larl	%[scratch],1f\n"
		"	stg	%[scratch],%[address]\n"
		"	lpswe	%[psw]\n"
		"1:	stnsm	%[old],0xfc\n"	/* mask I/O and external */
		: [scratch] "=&d" (scratch), [address] "=Q" (psw.address),
		  [old] "=Q" (old_mask)
		: [psw] "Q" (psw)
		: "cc", "memory");
}

void interrupt_wait_service(void)
{
	while (!service_done)
		interrupt_wait();
	service_done = false;
}

bool interrupt_key_pressed(void)
{
	bool pressed = key_pressed;

	key_pressed = false;
	return pressed;
}

/* The operator's restart key asks for an orderly stop. */
void restart_interrupt(struct interrupt_frame *frame)
{
	(void)frame;
	console_line("TIMS stopped by the operator.");
	stop(WAIT_NORMAL);
}

void external_interrupt(struct interrupt_frame *frame)
{
	static u64 next_check;
	u16 code = LOWCORE->external_code;

	switch (code) {
	case EXTERNAL_CLOCK_COMPARATOR:
		clock_interrupt();
		timer_check();
		/* Several ticks may be counted at once: do not test for one. */
		if (clock_ticks() >= next_check) {
			next_check = clock_ticks() + 2 * TICKS_PER_SECOND;
			terminal_check();
		}
		break;
	case EXTERNAL_CPU_TIMER:
		task_slice_over();
		break;
	case EXTERNAL_SERVICE:
		service_done = true;
		break;
	case EXTERNAL_KEY:
		key_pressed = true;
		task_wake(&supervisor_task);
		break;
	default:
		console_line("Unexpected external interrupt %04x ignored",
			     (u64)code);
		break;
	}
	/* If the CPU was waiting, let it look for work. */
	frame->psw.mask &= ~PSW_WAIT;
}

/* A program broke a rule. Bring in a missing page, or end the task. */
static void program_check(u16 code)
{
	switch (code & 0x7f) {
	case 0x04:			/* protection */
		task_abend(0x0c4);
	case 0x10:			/* segment translation */
	case 0x11:			/* page translation */
		if (!space_fault(&current->session->space,
				 LOWCORE->translation_address & PAGE_MASK))
			task_abend(0x0c4);
		break;
	case 0x38:			/* beyond the address space */
	case 0x39:
	case 0x3a:
	case 0x3b:
		task_abend(0x0c4);
	default:
		task_abend(0x0c0 + (code & 0x7f));
	}
}

void program_interrupt(struct interrupt_frame *frame)
{
	if (frame->psw.mask & PSW_PROBLEM) {
		program_check(LOWCORE->program_code);
		return;
	}

	/* A second program check in here must not loop. */
	LOWCORE->new_psw[INTERRUPT_PROGRAM].address = WAIT_PROGRAM_CHECK;
	LOWCORE->new_psw[INTERRUPT_PROGRAM].mask = PSW_WAIT_DISABLED;

	fail_program_check(frame, LOWCORE->program_code,
			   LOWCORE->program_length);
}

void machine_interrupt(struct interrupt_frame *frame)
{
	fail(frame, WAIT_MACHINE_CHECK, "machine check, code %016x",
	     LOWCORE->machine_code);
}

void svc_interrupt(struct interrupt_frame *frame)
{
	if (frame->psw.mask & PSW_PROBLEM) {
		svc_dispatch(frame, LOWCORE->svc_code);
		return;
	}
	fail(frame, WAIT_UNEXPECTED, "unexpected SVC %u",
	     (u64)LOWCORE->svc_code);
}

void io_interrupt(struct interrupt_frame *frame)
{
	io_interrupt_from(LOWCORE->io_subchannel);
	frame->psw.mask &= ~PSW_WAIT;
}

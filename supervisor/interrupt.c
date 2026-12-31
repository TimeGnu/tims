/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "interrupt.h"
#include "clock.h"
#include "console.h"
#include "failure.h"
#include "lowcore.h"
#include "waitcode.h"

#define EXTERNAL_KEY			0x0040
#define EXTERNAL_CLOCK_COMPARATOR	0x1004

/* Control register 0: which external interrupts to accept */
#define CR0_CLOCK_COMPARATOR		0x800ULL
#define CR0_KEY				0x040ULL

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
	u64 cr0 = CR0_CLOCK_COMPARATOR | CR0_KEY;
	int i;

	for (i = 0; i < INTERRUPT_CLASSES; i++) {
		LOWCORE->new_psw[i].mask = PSW_SUPERVISOR;
		LOWCORE->new_psw[i].address = (u64)entries[i];
	}
	asm volatile("lctlg 0,0,%0" : : "Q" (cr0) : "memory");
}

void interrupt_wait(void)
{
	struct psw psw = {
		PSW_SUPERVISOR | PSW_EXTERNAL | PSW_MACHINE | PSW_WAIT, 0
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
	u16 code = LOWCORE->external_code;

	switch (code) {
	case EXTERNAL_CLOCK_COMPARATOR:
		clock_interrupt();
		break;
	case EXTERNAL_KEY:
		key_pressed = true;
		break;
	default:
		console_line("Unexpected external interrupt %04x ignored",
			     (u64)code);
		break;
	}
	/* If the CPU was waiting, let it look for work. */
	frame->psw.mask &= ~PSW_WAIT;
}

void program_interrupt(struct interrupt_frame *frame)
{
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

/* Nothing issues SVCs or enables I/O interrupts yet. */
void svc_interrupt(struct interrupt_frame *frame)
{
	fail(frame, WAIT_UNEXPECTED, "unexpected SVC %u",
	     (u64)LOWCORE->svc_code);
}

void io_interrupt(struct interrupt_frame *frame)
{
	fail(frame, WAIT_UNEXPECTED, "unexpected I/O interrupt from %08x",
	     (u64)LOWCORE->io_subchannel);
}

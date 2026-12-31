/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Interrupt entry points.
 *
 * Every class has its own stack, so a program check inside another
 * handler still has somewhere to run, even if the stack it interrupted
 * is damaged. Handlers run with interrupts masked, so no class can
 * interrupt itself; the program check handler takes care of the one
 * exception by arming a wait PSW before it does anything else.
 */
#include "lowcore.h"

#define STACK_SIZE	4096
#define FRAME_PSW	160		/* struct interrupt_frame */
#define FRAME_GR	176
#define FRAME_SIZE	304

	.machine "z10"

	.macro	ENTRY number, name, old
	.set	save, LC_SAVE + LC_SAVE_SIZE * \number
	.globl	\name\()_entry
\name\()_entry:
	stg	%r15, save(%r0)
	larl	%r15, \name\()_stack + STACK_SIZE - FRAME_SIZE
	stmg	%r0, %r14, FRAME_GR(%r15)
	mvc	FRAME_GR+120(8,%r15), save(%r0)
	mvc	FRAME_PSW(16,%r15), \old(%r0)
	xc	0(8,%r15), 0(%r15)
	la	%r2, FRAME_PSW(%r15)
	brasl	%r14, \name\()_interrupt
	mvc	save+16(16,%r0), FRAME_PSW(%r15)
	lmg	%r0, %r15, FRAME_GR(%r15)
	lpswe	save+16(%r0)

	.pushsection .bss
	.balign	8
\name\()_stack:
	.skip	STACK_SIZE
	.popsection
	.endm

	.text
	ENTRY	0, restart, LC_RESTART_OLD
	ENTRY	1, external, LC_EXTERNAL_OLD
	ENTRY	2, svc, LC_SVC_OLD
	ENTRY	3, program, LC_PROGRAM_OLD
	ENTRY	4, machine, LC_MACHINE_OLD
	ENTRY	5, io, LC_IO_OLD

	.section .note.GNU-stack, "", @progbits

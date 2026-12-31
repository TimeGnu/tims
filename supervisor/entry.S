/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Interrupt entry points.
 *
 * An interrupt from a program uses the supervisor stack of its task, so
 * that the task can wait in the middle of a service. For an interrupt
 * from the supervisor itself, every class has its own stack. A program
 * check inside another handler then still has somewhere to run, even if
 * the stack it interrupted is damaged. Handlers run with interrupts masked, so no class can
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
	tm	\old+1(%r0), 0x01	/* problem state? */
	jz	1f
	lg	%r15, LC_TASK_STACK(%r0)
	aghi	%r15, -FRAME_SIZE
	j	2f
1:	larl	%r15, \name\()_stack + STACK_SIZE - FRAME_SIZE
2:	stmg	%r0, %r14, FRAME_GR(%r15)
	mvc	FRAME_GR+120(8,%r15), save(%r0)
	mvc	FRAME_PSW(16,%r15), \old(%r0)
	xc	0(8,%r15), 0(%r15)
	la	%r2, FRAME_PSW(%r15)
	brasl	%r14, \name\()_interrupt
	tm	FRAME_PSW+1(%r15), 0x01
	jnz	program_return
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

/* Go back to a program, unless another task should run first. */
	.set	program_save, LC_SAVE + LC_SAVE_SIZE * 6
	.globl	task_first_run
task_first_run:				/* a new task arrives here */
	brasl	%r14, task_switched
program_return:
	la	%r2, FRAME_PSW(%r15)
	brasl	%r14, task_leaving
	mvc	program_save(16,%r0), FRAME_PSW(%r15)
	lmg	%r0, %r15, FRAME_GR(%r15)
	lpswe	program_save(%r0)

/* void switch_context(u64 *old_sp, u64 new_sp) */
	.globl	switch_context
switch_context:
	stmg	%r6, %r15, 48(%r15)
	stg	%r15, 0(%r2)
	lgr	%r15, %r3
	lmg	%r6, %r15, 48(%r15)
	br	%r14

	.section .note.GNU-stack, "", @progbits

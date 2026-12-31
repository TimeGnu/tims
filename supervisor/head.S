/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Supervisor entry point.
 *
 * The IPL channel program has loaded us at 0x10000. We arrive disabled,
 * with DAT off, in 31-bit addressing mode. The CPU may still be in
 * ESA/390 mode, so only ESA/390 instructions are safe until SIGP has
 * switched it to z/Architecture.
 */
#include "waitcode.h"

	.machine "z10"

	.section .head, "ax"
	.globl	_start
_start:
	basr	%r13, 0
0:	l	%r12, 0xb8		/* subchannel we were loaded from */
	mvc	0x68(8,%r0), esa_pgm_new-0b(%r13)

	/* Switch to z/Architecture mode (SIGP order 0x12, parameter 1). */
	lhi	%r1, 1
	slr	%r3, %r3
	sigp	%r1, %r3, 0x12
	bras	%r13, 1f
	.fill	16, 4, 0
1:	lmh	%r0, %r15, 0(%r13)	/* zero the high register halves */
	sam64

	/* Any program check from here on stops with a known code. */
	larl	%r1, z_pgm_new
	mvc	0x1d0(16,%r0), 0(%r1)

	/* TIMS is compiled for z10: require its facility, bit 34. */
	stfl	0
	tm	200, 0x01		/* bit 7: STFLE installed */
	jz	old_cpu
	lghi	%r0, 0
	larl	%r2, facilities
	stfle	0(%r2)
	tm	4(%r2), 0x20
	jz	old_cpu

	/* Clear .bss, which also holds the stack. */
	larl	%r2, __bss_start
	larl	%r3, __bss_end
	slgr	%r3, %r2
	lghi	%r4, 0
	lghi	%r5, 0
2:	mvcle	%r2, %r4, 0
	jo	2b

	larl	%r15, stack_end - 160
	xc	0(8,%r15), 0(%r15)
	llgfr	%r2, %r12
	brasl	%r14, supervisor_main
	/* supervisor_main() does not return. */

old_cpu:
	larl	%r1, z_old_cpu
	lpswe	0(%r1)

	.balign	8
esa_pgm_new:
	.long	0x000a0000, 0x80000000 + WAIT_NOT_ZARCH
z_pgm_new:
	.quad	0x0002000180000000, WAIT_PROGRAM_CHECK
z_old_cpu:
	.quad	0x0002000180000000, WAIT_OLD_CPU
facilities:
	.quad	0

	.section .bss
	.balign	8
stack:
	.skip	16384
stack_end:

	.section .note.GNU-stack, "", @progbits

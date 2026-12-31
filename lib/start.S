/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* Where every program begins: register 2 points to its parameter. */
#include <tims/svc.h>

	.text
	.globl	_start
	.type	_start, @function
_start:
	xc	0(8,%r15), 0(%r15)
	brasl	%r14, program
	svc	SVC_EXIT

	.section .note.GNU-stack, "", @progbits

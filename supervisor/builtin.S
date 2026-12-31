/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* Programs carried inside the supervisor, for tests that have no disk */
	.section .rodata
	.macro	PROGRAM name, file
	.pushsection .rodata.programs
	.balign	8
1:	.ascii	"\name"
	.org	1b + 16
	.quad	2f, 3f - 2f
	.popsection
	.balign	8
2:	.incbin	"\file"
3:
	.endm

	.pushsection .rodata.programs
	.globl	builtin_programs
	.balign	8
builtin_programs:
	.popsection
#ifdef TEST_SESSIONS
	PROGRAM	"COUNT", "build/programs/count"
	PROGRAM	"VICTIM", "build/programs/victim"
	PROGRAM	"SELFTEST", "build/programs/selftest"
#endif
	.pushsection .rodata.programs
	.quad	0, 0, 0, 0
	.popsection
#ifdef TEST_LARGE
	.section .rodata
	.globl	large_marker
	.skip	200000
	.balign	8
large_marker:
	.quad	0x54494d53c0dec0de
#endif
	.section .note.GNU-stack, "", @progbits

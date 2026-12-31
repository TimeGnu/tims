/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "random.h"
#include "cpu.h"

/* Function 114 of PERFORM RANDOM NUMBER OPERATION: true random numbers */
#define FUNCTION_QUERY	0
#define FUNCTION_TRUE	114
#define FACILITY_PRNO	57

static bool have_generator(void)
{
	static u8 facilities[32] __attribute__((aligned(8)));
	static u8 functions[16] __attribute__((aligned(8)));
	static bool known, have;
	register u64 r0 asm("0") = sizeof(facilities) / 8 - 1;
	register u64 r1 asm("1");

	if (known)
		return have;
	known = true;
	asm volatile("stfle %0" : "=Q" (facilities), "+d" (r0) : : "cc");
	if (!(facilities[FACILITY_PRNO / 8] & 0x80 >> FACILITY_PRNO % 8))
		return false;
	r0 = FUNCTION_QUERY;
	r1 = (u64)functions;
	asm volatile(".insn rre,0xb93c0000,2,4"
		     : : "d" (r0), "a" (r1) : "cc", "memory");
	have = functions[FUNCTION_TRUE / 8] & 0x80 >> FUNCTION_TRUE % 8;
	return have;
}

bool random_fill(u8 *to, u64 length)
{
	static u64 state;

	if (have_generator()) {
		register u64 r0 asm("0") = FUNCTION_TRUE;
		register u64 raw asm("2") = 0;
		register u64 raw_length asm("3") = 0;
		register u64 address asm("4") = (u64)to;
		register u64 left asm("5") = length;

		/* It may stop early to take interrupts; then go on. */
		asm volatile("0:	.insn	rre,0xb93c0000,2,4\n"
			     "	jo	0b"
			     : "+d" (raw), "+d" (raw_length), "+a" (address),
			       "+d" (left)
			     : "d" (r0) : "cc", "memory");
		return true;
	}
	while (length-- > 0) {
		state = (state ^ tod_clock()) * 0x5851f42d4c957f2dUL +
			0x14057b7ef767814fUL;
		*to++ = (u8)(state >> 56);
	}
	return false;
}

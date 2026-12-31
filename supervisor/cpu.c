/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "cpu.h"
#include "interrupt.h"
#include "lowcore.h"

#define MEGABYTE	0x100000ULL

/*
 * Touch an address and report whether storage exists there. A missing
 * address causes a program check, so for the length of one load, point
 * the program check new PSW just past it.
 */
static bool storage_exists(u64 address)
{
	volatile struct psw *new_psw = &LOWCORE->new_psw[INTERRUPT_PROGRAM];
	u64 saved_mask = new_psw->mask;
	u64 saved_address = new_psw->address;
	u64 present, scratch;

	new_psw->mask = PSW_SUPERVISOR;
	asm volatile(
		"	larl	%[scratch],1f\n"
		"	stg	%[scratch],%[resume]\n"
		"	lghi	%[present],0\n"
		"	lg	%[scratch],0(%[address])\n"
		"	lghi	%[present],1\n"
		"1:\n"
		: [present] "=&d" (present), [scratch] "=&d" (scratch),
		  [resume] "=T" (new_psw->address)
		: [address] "a" (address)
		: "cc", "memory");
	new_psw->mask = saved_mask;
	new_psw->address = saved_address;
	return present;
}

/* Bytes of contiguous main storage, counted in whole megabytes. */
u64 storage_size(void)
{
	u64 size = MEGABYTE;

	while (storage_exists(size))
		size += MEGABYTE;
	return size;
}

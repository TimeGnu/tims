/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "cpu.h"
#include "waitcode.h"

#define MEGABYTE	0x100000ULL

/*
 * Touch an address and report whether storage exists there. A missing
 * address causes a program check, so point the program-check new PSW
 * (at 0x1d0) just past the load while we try it.
 */
static bool storage_exists(u64 address)
{
	u64 present, scratch;

	asm volatile(
		"	stg	%[run],0x1d0(%%r0)\n"
		"	larl	%[scratch],1f\n"
		"	stg	%[scratch],0x1d8(%%r0)\n"
		"	lghi	%[present],0\n"
		"	lg	%[scratch],0(%[address])\n"
		"	lghi	%[present],1\n"
		"1:	stg	%[wait],0x1d0(%%r0)\n"
		"	stg	%[code],0x1d8(%%r0)\n"
		: [present] "=&d" (present), [scratch] "=&a" (scratch)
		: [address] "a" (address),
		  [run] "d" (PSW_SUPERVISOR),
		  [wait] "d" (PSW_WAIT_DISABLED),
		  [code] "d" ((u64)WAIT_PROGRAM_CHECK)
		: "cc", "memory");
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

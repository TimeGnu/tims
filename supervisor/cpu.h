/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_CPU_H
#define TIMS_CPU_H

#include "types.h"

#define PSW_TRANSLATION		0x0400000000000000ULL
#define PSW_IO			0x0200000000000000ULL	/* accept I/O */
#define PSW_EXTERNAL		0x0100000000000000ULL	/* accept external */
#define PSW_MACHINE		0x0004000000000000ULL	/* accept machine check */
#define PSW_WAIT		0x0002000000000000ULL
#define PSW_PROBLEM		0x0001000000000000ULL	/* not privileged */
#define PSW_KEY_SHIFT		52
#define PSW_WAIT_DISABLED	0x0002000180000000ULL
#define PSW_SUPERVISOR		0x0000000180000000ULL	/* 64-bit, disabled */

#define PSW_PROGRAM		(PSW_SUPERVISOR | PSW_TRANSLATION | PSW_IO | \
				 PSW_EXTERNAL | PSW_MACHINE | PSW_PROBLEM)

/* The time-of-day clock advances 4096 units per microsecond. */
#define TOD_SECOND		4096000000ULL

struct psw {
	u64 mask;
	u64 address;
} __attribute__((aligned(8)));

static inline u64 tod_clock(void)
{
	u64 tod;

	asm volatile("stck %0" : "=Q" (tod) : : "cc");
	return tod;
}

static inline u64 cpu_id(void)
{
	u64 id;

	asm volatile("stidp %0" : "=Q" (id));
	return id;
}

/* Stop the CPU for good, leaving a wait code for the operator. */
static inline void __attribute__((noreturn)) stop(u64 code)
{
	struct psw psw = { PSW_WAIT_DISABLED, code };

	asm volatile("lpswe %0" : : "Q" (psw) : "cc", "memory");
	__builtin_unreachable();
}

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_CLOCK_H
#define TIMS_CLOCK_H

#include "types.h"

#define TICKS_PER_SECOND	100

struct date_time {
	u64 year, month, day, hour, minute, second;
};

/* Start ticking. Interrupts must already be routed. */
void clock_init(void);

/* Called at each clock comparator interrupt. */
void clock_interrupt(void);

/* Ticks since clock_init() */
u64 clock_ticks(void);

/* Whole seconds since clock_init() */
u64 clock_uptime(void);

/* Convert a time-of-day clock value to a UTC date and time. */
struct date_time clock_date(u64 tod);

#endif

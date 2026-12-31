/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * The interval clock, driven by the clock comparator: the CPU interrupts
 * us whenever the time-of-day clock is later than the value we set.
 *
 * The time of day counts from 1 January 1900 and its 64 bits run out on
 * 17 September 2042. Before then we must move to the extended format.
 */
#include "clock.h"
#include "cpu.h"

#define TICK	(TOD_SECOND / TICKS_PER_SECOND)

static u64 started;
static u64 next_tick;
static volatile u64 ticks;

static void set_comparator(u64 tod)
{
	asm volatile("sckc %0" : : "Q" (tod));
}

void clock_init(void)
{
	started = tod_clock();
	next_tick = started + TICK;
	ticks = 0;
	set_comparator(next_tick);
}

void clock_interrupt(void)
{
	u64 late;

	/* The comparator starts at zero, which is always in the past. */
	if (!started) {
		set_comparator(~0UL);
		return;
	}
	late = tod_clock() - next_tick;
	/* Count every tick, including any we were held up for. */
	ticks += 1 + late / TICK;
	next_tick += (1 + late / TICK) * TICK;
	set_comparator(next_tick);
}

u64 clock_ticks(void)
{
	return ticks;
}

u64 clock_uptime(void)
{
	return (tod_clock() - started) / TOD_SECOND;
}

static bool is_leap(u64 year)
{
	return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

struct date_time clock_date(u64 tod)
{
	static const u8 month_days[12] = {
		31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
	};
	u64 seconds = tod / TOD_SECOND;
	u64 days = seconds / 86400;
	struct date_time date = {
		.year = 1900,
		.month = 1,
		.hour = seconds / 3600 % 24,
		.minute = seconds / 60 % 60,
		.second = seconds % 60,
	};
	u64 length;

	while (days >= (length = is_leap(date.year) ? 366 : 365)) {
		days -= length;
		date.year++;
	}
	for (;;) {
		length = month_days[date.month - 1];
		if (date.month == 2 && is_leap(date.year))
			length++;
		if (days < length)
			break;
		days -= length;
		date.month++;
	}
	date.day = days + 1;
	return date;
}

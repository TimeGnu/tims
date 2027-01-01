/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* Mbed TLS includes this; lib/channel.c has the functions. */
#ifndef PORT_TIME_H
#define PORT_TIME_H

typedef long time_t;			/* seconds since 1970 began */

struct tm {
	int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year;
	int tm_wday, tm_yday, tm_isdst;
};

time_t time(time_t *now);

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* COUNT: use the CPU without ever waiting, to test preemption. */
#include <tims/tims.h>

int program(const char *parameter)
{
	volatile unsigned long work;
	int i;

	for (i = 1; i <= 4; i++) {
		for (work = 0; work < 6000000; work++)
			;
		say("%s counts %d", parameter, i);
	}
	return 0;
}

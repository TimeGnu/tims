/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* VICTIM: do one forbidden thing, chosen by the parameter. */
#include <tims/tims.h>

static int global = 42;
static int *pointer = &global;		/* needs relocation */
static char large[300000];		/* must start out zero */

int program(const char *parameter)
{
	unsigned long address = 0;
	const char *p;
	ecb_t ecb = 0;

	for (p = parameter + 1; *p; p++)
		address = address * 16 + (unsigned long)
			(*p <= '9' ? *p - '0' : *p - 'A' + 10);

	switch (*parameter) {
	case 'S':			/* store at an address */
		*(volatile char *)address = 'X';
		return 0;
	case 'F':			/* fetch from an address */
		return *(volatile char *)address;
	case 'P':			/* privileged instruction */
		asm volatile("ssm 0(%r15)");
		return 0;
	case 'K':			/* change our own storage key */
		asm volatile("spka 0");
		return 0;
	case 'A':			/* leave the primary address space */
		asm volatile("sac 512");
		return 0;
	case 'V':			/* supervisor call that does not exist */
		SVC(200, 0, 0, 0);
		return 0;
	case 'T':			/* have the supervisor read for us */
		return (int)-tput((const char *)address, 8);
	case 'W':			/* have the supervisor write for us */
		return (int)-post((ecb_t *)address, 0);
	case 'L':			/* loop for ever */
		for (;;)
			;
	case 'D':			/* leave a subtask looping behind */
		if (task_attach("VICTIM", "L", &ecb) < 0)
			return 1;
		return 7;
	case 'R':			/* recurse until the stack runs out */
		return program(parameter) + (int)strlen(parameter);
	case 'G':			/* behave, and return a code */
		return large[299999] == 0 && *pointer == 42 ? 5 : 1;
	}
	return 99;
}

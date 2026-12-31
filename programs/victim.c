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

	for (p = parameter + 1; *p && *parameter != 'Z' && *parameter != 'M'; p++)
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
	case 'Z':			/* crash a service, and see what we get */
		return (int)-call_service(parameter + 1, "CRASH", 5, large, 10);
	case 'M': {			/* ask the mail service directly */
		char text[100], answer[200];
		size_t length = format(text, sizeof(text), "SEND %s",
				       parameter + 1);
		long result;

		make_upper(text);
		result = call_service("MAIL", text, length, answer,
				      sizeof(answer) - 1);
		if (result <= 0)
			return result < 0 ? 99 : 0;
		answer[result] = '\0';
		say("%s", answer);
		return 1;
	}
	case 'H':			/* use up all the storage we may have */
		for (char *q; (q = getmain(1 << 20)); )
			for (int i = 0; i < 1 << 20; i += 4096)
				q[i] = 1;
		return 3;
	case 'G':			/* behave, and return a code */
		return large[299999] == 0 && *pointer == 42 ? 5 : 1;
	}
	return 99;
}

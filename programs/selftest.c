/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * SELFTEST: check from inside a session that the supervisor keeps its
 * promises. Runs with the command processor's key, so its storage must
 * be safe from VICTIM, which runs with the ordinary program key.
 */
#include <tims/tims.h>

static int failures;

static void check(const char *what, unsigned long got, unsigned long wanted)
{
	if (got == wanted) {
		say("ok %s", what);
	} else {
		say("FAILED %s: got %lx, wanted %lx", what, got, wanted);
		failures++;
	}
}

/* Run VICTIM and return its completion code. */
static uint32_t victim(char what, unsigned long address)
{
	char parameter[32];
	ecb_t ecb;
	long task;

	format(parameter, sizeof(parameter), "%c%lx", what, address);
	task = task_attach("VICTIM", parameter, &ecb);
	return task < 0 ? (uint32_t)task : wait_for(&ecb);
}

#define ABEND(system) (ECB_ABENDED | 0x##system << 12)

int program(const char *parameter)
{
	char *mine = getmain(10000);
	unsigned long address = (unsigned long)mine;
	ecb_t never = 0, timer, ended;
	ecb_t *const both[2] = { &never, &timer };
	long task;
	int i, bad = 0;

	(void)parameter;
	mine[5000] = 'M';
	check("program returns its code", victim('G', 0), 5);
	check("store into a protected page", victim('S', address + 5000),
	      ABEND(0C4));
	check("protected page is unchanged", mine[5000], 'M');
	check("store at address zero", victim('S', 0), ABEND(0C4));
	check("store at the supervisor's address", victim('S', 0x10000),
	      ABEND(0C4));
	check("fetch beyond the address space", victim('F', 0x100000000),
	      ABEND(0C4));
	check("privileged instruction", victim('P', 0), ABEND(0C2));
	check("set own storage key to zero", victim('K', 0), ABEND(0C2));
	check("access register mode", victim('A', 0), ABEND(0D3));
	check("unknown supervisor call", victim('V', 0), ABEND(FC8));
	check("stack overflow", victim('R', 0), ABEND(0C4));
	check("a program that uses too much storage", victim('H', 0),
	      ABEND(0C4));
	check("leaves enough for the next", victim('G', 0), 5);
	check("supervisor will not read low storage for a program",
	      victim('T', 0), E_ADDRESS);
	check("supervisor will not write a protected page for a program",
	      victim('W', address + 5000), E_ADDRESS);
	check("protected page is still unchanged", mine[5000], 'M');
	check("ending a task ends its subtasks", victim('D', 0), 7);

	timer_start(&timer, 30);
	check("wait for the first of two events", wait_any(both, 2), 1);

	task = task_attach("VICTIM", "L", &ended);
	timer_start(&timer, 10);
	wait_for(&timer);
	check("detach a looping subtask", task_detach(task), 0);
	check("detached subtask was abended", wait_for(&ended), ABEND(13E));

	check("random numbers are strong", SVC(SVC_RANDOM, mine, 32, 0), 0);
	SVC(SVC_RANDOM, mine + 32, 32, 0);
	check("and never the same", memcmp(mine, mine + 32, 32) == 0, 0);

	check("give storage back", freemain(mine), 0);
	check("cannot give it back twice", freemain(mine), -E_ARGUMENT);
	check("attach a missing program",
	      task_attach("NOSUCH", "", &ended), -E_NOT_FOUND);
	for (i = 0; i < 300; i++)
		if (victim('G', 0) != 5)
			bad++;
	check("run 300 programs in turn", bad, 0);
	say("SELFTEST ended with %d failures", failures);
	return failures ? 8 : 0;
}

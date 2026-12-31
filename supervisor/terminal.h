/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_TERMINAL_H
#define TIMS_TERMINAL_H

#include "types.h"

#define TERMINAL_LINE_MAX	120
#define TYPE_AHEAD		8

struct session;

/* A terminal and the lines typed there that nobody has read yet */
struct terminal {
	struct session *session;	/* who is using it */
	u64 ecb;			/* to post when a line comes */
	int waiting;			/* number of lines */
	struct {
		u16 length;
		char text[TERMINAL_LINE_MAX];
	} lines[TYPE_AHEAD];
};

extern struct terminal console_terminal;

/* A line has been typed. */
void terminal_input(struct terminal *terminal, const char *text,
		    size_t length);

/*
 * Take the oldest line. Without one, returns -E_WAIT and remembers to
 * post the ECB when it comes.
 */
s64 terminal_get(struct terminal *terminal, u64 buffer, u64 size, u64 ecb);

#endif

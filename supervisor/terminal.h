/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_TERMINAL_H
#define TIMS_TERMINAL_H

#include "types.h"

#define TERMINAL_LINE_MAX	158	/* what a 3270 input area holds */
#define TYPE_AHEAD		8
#define TERMINALS_MAX		33	/* the console and 32 displays */

struct session;
struct display;

/* A terminal and the lines typed there that nobody has read yet */
struct terminal {
	u16 device;
	bool connected;
	struct display *display;	/* NULL for the console */
	struct session *session;	/* who is using it */
	struct session *ended;		/* who was, until main.c sees it */
	u64 ecb;			/* to post when a line comes */
	u8 mode;			/* TMODE_... */
	int waiting;			/* number of lines */
	struct {
		u16 length;
		char text[TERMINAL_LINE_MAX];
	} lines[TYPE_AHEAD];

	/* For run_sessions() in main.c */
	u64 failed_at[3];
	int failure;
	bool given_up;
};

extern struct terminal terminals[TERMINALS_MAX];
extern int terminal_count;
#define console_terminal (terminals[0])

/* Find the 3270s. Call after console_init(). */
void terminal_init(void);

/* A line has been typed. */
void terminal_input(struct terminal *terminal, const char *text,
		    size_t length);

/* End whatever the session's command processor has started. */
bool terminal_cancel(struct terminal *terminal);

/*
 * Take the oldest line. Without one, returns -E_WAIT and remembers to
 * post the ECB when it comes.
 */
s64 terminal_get(struct terminal *terminal, u64 buffer, u64 size, u64 ecb);

/* Write a line. May wait until the user has read what came before. */
void terminal_put(struct terminal *terminal, const char *text, size_t length);

/* A task gives up any full screen it had; a session gives up all. */
void terminal_task_ended(struct terminal *terminal, int task);
void terminal_leave(struct terminal *terminal);

/* Called about every two seconds */
void terminal_check(void);

#endif

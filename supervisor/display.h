/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_DISPLAY_H
#define TIMS_DISPLAY_H

#include "terminal.h"

/* Set up a 3270 of 24 lines by 80. False if storage has run out. */
bool display_init(struct terminal *terminal, u32 subchannel);

/* Start with an empty screen. */
void display_clear(struct terminal *terminal);

/* Add a line at the bottom; the first may wait, the second never does. */
void display_put(struct terminal *terminal, const char *text, size_t length);
void display_append(struct terminal *terminal, const char *text,
		    size_t length);

/* A program is waiting for a line. */
void display_wants_input(struct terminal *terminal);

/*
 * Full-screen programs exchange 3270 data streams with the terminal: see
 * include/tims/screen.h. Buffers are in the running task's space.
 */
#define SCREEN_DATA_MAX	8000

s64 display_program_put(struct terminal *terminal, u64 data, u64 length,
			bool erase);
s64 display_program_get(struct terminal *terminal, u64 buffer, u64 size,
			u64 ecb);
void display_task_ended(struct terminal *terminal, int task);

/* Find out if it is still connected. */
void display_check(struct terminal *terminal);

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_CONSOLE_H
#define TIMS_CONSOLE_H

#include "types.h"

/* Find the operator console. Stops the system if there is none. */
void console_init(void);

/* Pass what the operator types to console_terminal from now on. */
void console_accept_input(void);

/* The console's device number. */
u16 console_device(void);

/*
 * Write one line of UTF-8 to the operator. Understands only %s, %u and
 * %x, where numbers are always u64 and may have a zero-padded width, as
 * in %04x.
 */
void console_line(const char *format, ...);

#endif

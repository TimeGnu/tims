/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_CONSOLE_H
#define TIMS_CONSOLE_H

#include "types.h"

/* Find the operator console. Stops the system if there is none. */
void console_init(void);

/* The console's device number. */
u16 console_device(void);

/*
 * Write one line of UTF-8 to the operator. Understands %s (string),
 * %u (u64, decimal) and %x (u64, at least 4 hex digits) only.
 */
void console_line(const char *format, ...);

#endif

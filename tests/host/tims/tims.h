/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* As much of <tims/tims.h> as lib/mime.c and lib/encode.c need, on the host */
#ifndef TIMS_TIMS_H
#define TIMS_TIMS_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define getmain		malloc
#define freemain	free

static inline char upper(char c)
{
	return c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
}

/* Like ours, this returns what was really written. */
static inline size_t __attribute__((format(printf, 3, 4)))
format(char *to, size_t size, const char *f, ...)
{
	va_list args;
	int n;

	va_start(args, f);
	n = vsnprintf(to, size, f, args);
	va_end(args);
	return (size_t)n < size ? (size_t)n : size - 1;
}

#endif

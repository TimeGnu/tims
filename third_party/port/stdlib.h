/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* lwIP and Mbed TLS include this; what it needs from it is here. */
#include <tims/tims.h>

int strncmp(const char *a, const char *b, size_t length);
char *strcpy(char *to, const char *from);
int atoi(const char *s);
char *strchr(const char *s, int c);
void __attribute__((noreturn)) exit(int code);

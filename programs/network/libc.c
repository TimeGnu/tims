/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* The few library functions that lwIP and Mbed TLS use and we do not have */
#include <string.h>

int strncmp(const char *a, const char *b, size_t length)
{
	for (; length > 0; a++, b++, length--)
		if (*a != *b || !*a)
			return (unsigned char)*a - (unsigned char)*b;
	return 0;
}

char *strcpy(char *to, const char *from)
{
	memcpy(to, from, strlen(from) + 1);
	return to;
}

int atoi(const char *s)
{
	int n = 0;

	while (*s >= '0' && *s <= '9')
		n = n * 10 + *s++ - '0';
	return n;
}

char *strchr(const char *s, int c)
{
	for (; *s != (char)c; s++)
		if (!*s)
			return NULL;
	return (char *)(unsigned long)s;
}

/* Only when the heap of Mbed TLS has been damaged */
void exit(int code)
{
	task_abend(code);
}

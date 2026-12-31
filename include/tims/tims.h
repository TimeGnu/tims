/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* What a program needs to talk to the supervisor */
#ifndef TIMS_TIMS_H
#define TIMS_TIMS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <tims/dataset.h>
#include <tims/svc.h>

typedef volatile uint32_t ecb_t;

/* Every program provides this. The result is its return code. */
int program(const char *parameter);

/*
 * A macro rather than a function, so that the SVC number reaches the
 * instruction as a constant at any optimization level.
 */
#define SVC(number, a, b, c) __extension__ ({				\
	register unsigned long svc_r2 asm("2");				\
	register unsigned long svc_r3 asm("3");				\
	register unsigned long svc_r4 asm("4");				\
	unsigned long svc_a = (unsigned long)(a);			\
	unsigned long svc_b = (unsigned long)(b);			\
	unsigned long svc_c = (unsigned long)(c);			\
	svc_r2 = svc_a;							\
	svc_r3 = svc_b;							\
	svc_r4 = svc_c;							\
	asm volatile("svc %1" : "+d" (svc_r2)				\
		     : "i" (number), "d" (svc_r3), "d" (svc_r4)		\
		     : "memory");					\
	(long)svc_r2; })

static inline void __attribute__((noreturn)) task_abend(int code)
{
	SVC(SVC_ABEND, code, 0, 0);
	__builtin_unreachable();
}

/* Start a program as a subtask. Returns a task ID or an error. */
static inline long task_attach(const char *name, const char *parameter,
			       ecb_t *ecb)
{
	return SVC(SVC_ATTACH, name, parameter, ecb);
}

static inline long task_detach(long task)
{
	return SVC(SVC_DETACH, task, 0, 0);
}

/* Wait until one of several ECBs is posted; returns which. */
static inline long wait_any(ecb_t *const *list, unsigned long count)
{
	return SVC(SVC_WAIT, list, count, 0);
}

static inline uint32_t wait_for(ecb_t *ecb)
{
	ecb_t *const list[1] = { ecb };

	wait_any(list, 1);
	return *ecb & ECB_CODE;
}

static inline long post(ecb_t *ecb, uint32_t code)
{
	return SVC(SVC_POST, ecb, code, 0);
}

static inline long timer_start(ecb_t *ecb, unsigned long hundredths)
{
	return SVC(SVC_TIMER, ecb, hundredths, 0);
}

static inline void *getmain(unsigned long size)
{
	long address = SVC(SVC_GETMAIN, size, 0, 0);

	return address < 0 ? NULL : (void *)address;
}

static inline long freemain(void *address)
{
	return SVC(SVC_FREEMAIN, address, 0, 0);
}

/* Write one line to the terminal. */
static inline long tput(const char *text, unsigned long length)
{
	return SVC(SVC_TPUT, text, length, 0);
}

/*
 * Datasets. Opening returns a number for the other calls, or an error.
 * Closing with keep false abandons output.
 */
int dataset_open(const char *name, int mode, int format, int record_length);

static inline long dataset_close(long dataset, bool keep)
{
	return SVC(SVC_CLOSE, dataset, keep, 0);
}

/* Returns the record's full length, even if it was cut to fit size. */
static inline long get_record(long dataset, void *buffer, size_t size)
{
	return SVC(SVC_GET, dataset, buffer, size);
}

static inline long put_record(long dataset, const void *buffer, size_t length)
{
	return SVC(SVC_PUT, dataset, buffer, length);
}

static inline long dataset_info(const char *name, struct dataset_info *info)
{
	return SVC(SVC_INFO, name, info, 0);
}

/* The next dataset, in order of name, that the caller may see */
static inline long dataset_next(const char *after, struct dataset_info *info)
{
	return SVC(SVC_NEXT, after, info, 0);
}

static inline long dataset_delete(const char *name)
{
	return SVC(SVC_DELETE, name, 0, 0);
}

static inline long dataset_rename(const char *from, const char *to)
{
	return SVC(SVC_RENAME, from, to, 0);
}

/* lib/ */
void *memset(void *to, int value, size_t length);
void *memcpy(void *to, const void *from, size_t length);
void *memmove(void *to, const void *from, size_t length);
int memcmp(const void *a, const void *b, size_t length);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);

/* Format one line and write it to the terminal: %s %d %u %x %c, widths */
void say(const char *format, ...) __attribute__((format(printf, 1, 2)));
size_t format(char *to, size_t size, const char *format, ...)
	__attribute__((format(printf, 3, 4)));

#endif

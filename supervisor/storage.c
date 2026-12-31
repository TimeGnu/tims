/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "storage.h"
#include "interrupt.h"

/* Service call: the control block for "read SCP information" */
struct sccb {
	u16 length;
	u8 function;
	u8 control[3];
	u16 response;
	u16 increments;
	u8 increment_mb;
	u8 reserved[100 - 11];
	u32 large_increment_mb;
	u64 large_increments;
	u8 rest[4096 - 112];
} __attribute__((packed, aligned(4096)));

#define SERVICE_READ_INFORMATION	0x00020001
#define SERVICE_COMPLETE		0x0010

extern char __bss_end[];

static u64 size;
static u64 total_frames;
static u64 free_frames;
static u64 *used;		/* one bit per frame */

/* Ask the machine how much storage it has. */
static u64 ask_size(void)
{
	static struct sccb sccb;
	u64 increment, count;
	int cc;

	sccb.length = sizeof(sccb);
	asm volatile(
		"	.insn	rre,0xb2200000,%[command],%[sccb]\n"
		"	ipm	%[cc]\n"
		"	srl	%[cc],28\n"
		: [cc] "=d" (cc)
		: [command] "d" (SERVICE_READ_INFORMATION),
		  [sccb] "a" (&sccb)
		: "cc", "memory");
	if (cc == 0)
		interrupt_wait_service();
	if (cc != 0 || sccb.response != SERVICE_COMPLETE)
		return 0;
	increment = sccb.increment_mb ? sccb.increment_mb
				      : sccb.large_increment_mb;
	count = sccb.increments ? sccb.increments : sccb.large_increments;
	return increment * count << 20;
}

void storage_init(void)
{
	u64 map_bytes, first_free, i;

	size = ask_size();
	total_frames = size / PAGE_SIZE;
	map_bytes = (total_frames + 63) / 64 * 8;
	used = (u64 *)(((u64)__bss_end + 7) & ~7UL);
	memset(used, 0, map_bytes);

	first_free = ((u64)used + map_bytes + PAGE_SIZE - 1) / PAGE_SIZE;
	for (i = 0; i < first_free; i++)
		used[i / 64] |= 1UL << i % 64;
	free_frames = total_frames - first_free;
}

u64 storage_size(void)
{
	return size;
}

u64 storage_free_frames(void)
{
	return free_frames;
}

u64 frames_get(u64 count)
{
	static u64 hint;
	u64 run = 0, looked, i = hint, j;

	if (count == 0 || count > free_frames)
		return 0;
	for (looked = 0; looked < total_frames + count; looked++, i++) {
		if (i >= total_frames) {
			i = 0;
			run = 0;
		}
		run = used[i / 64] >> i % 64 & 1 ? 0 : run + 1;
		if (run == count) {
			hint = i + 1;
			i -= count - 1;
			for (j = i; j < i + count; j++)
				used[j / 64] |= 1UL << j % 64;
			free_frames -= count;
			memset((void *)(i * PAGE_SIZE), 0, count * PAGE_SIZE);
			return i * PAGE_SIZE;
		}
	}
	return 0;
}

void frames_put(u64 address, u64 count)
{
	u64 i = address / PAGE_SIZE;

	for (free_frames += count; count > 0; count--, i++)
		used[i / 64] &= ~(1UL << i % 64);
}

void *memset(void *to, int value, size_t length)
{
	register u64 a asm("2") = (u64)to;
	register u64 l asm("3") = length;
	register u64 from asm("4") = 0;
	register u64 none asm("5") = 0;

	asm volatile("0:	mvcle	%0,%2,0(%4)\n	jo	0b"
		     : "+d" (a), "+d" (l), "+d" (from), "+d" (none)
		     : "a" ((u64)(value & 0xff)) : "cc", "memory");
	return to;
}

void *memcpy(void *to, const void *from, size_t length)
{
	register u64 a asm("2") = (u64)to;
	register u64 al asm("3") = length;
	register u64 b asm("4") = (u64)from;
	register u64 bl asm("5") = length;

	asm volatile("0:	mvcle	%0,%2,0\n	jo	0b"
		     : "+d" (a), "+d" (al), "+d" (b), "+d" (bl)
		     : : "cc", "memory");
	return to;
}

int memcmp(const void *a, const void *b, size_t length)
{
	const u8 *x = a, *y = b;

	for (; length > 0; length--, x++, y++)
		if (*x != *y)
			return *x - *y;
	return 0;
}

size_t strlen(const char *s)
{
	size_t length = 0;

	while (s[length])
		length++;
	return length;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_STORAGE_H
#define TIMS_STORAGE_H

#include "types.h"

#define PAGE_SIZE	4096UL
#define PAGE_MASK	(~(PAGE_SIZE - 1))

/* Main storage is handed out in 4 KB frames, by real address. */
void storage_init(void);
u64 storage_size(void);
u64 storage_free_frames(void);

/* Returns a zeroed, contiguous run of frames, or 0 if there is none. */
u64 frames_get(u64 count);
void frames_put(u64 address, u64 count);

void *memset(void *to, int value, size_t length);
void *memcpy(void *to, const void *from, size_t length);
int memcmp(const void *a, const void *b, size_t length);
size_t strlen(const char *s);

#endif

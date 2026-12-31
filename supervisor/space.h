/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_SPACE_H
#define TIMS_SPACE_H

#include "types.h"

#define SPACE_SIZE	0x80000000UL	/* 2 GB */
#define SPACE_LOWEST	0x00100000UL	/* below this nothing is mapped */
#define AREAS_MAX	128

/* Storage keys */
#define KEY_SUPERVISOR	0
#define KEY_COMMAND	1
#define KEY_SERVICE	2
#define KEY_PROGRAM	8

/* A range that may be used. Frames arrive when it is first touched. */
struct area {
	u64 start, end;		/* end is 0 if the slot is unused */
	int owner;		/* task to release it with */
	u8 key;
};

struct space {
	u64 *segments;
	u64 control;		/* for control register 1 */
	u64 frames, frame_limit;
	struct area areas[AREAS_MAX];
};

enum access { ACCESS_FETCH, ACCESS_STORE };

bool space_create(struct space *space, u64 frame_limit);
void space_destroy(struct space *space);

/* Reserve address range; returns its start, or 0. */
u64 space_reserve(struct space *space, u64 size, u8 key, int owner);

/* Give up one range by its start, or all that a task owns. */
bool space_release(struct space *space, u64 start, u8 key);
void space_release_owner(struct space *space, int owner);

/* Handle a missing page. False if the address is not in any area. */
bool space_fault(struct space *space, u64 address);

/*
 * Copy between the supervisor and a program, on behalf of a caller with
 * the given storage key. False if that caller could not have done it.
 */
bool space_read(struct space *space, void *to, u64 from, u64 length, u8 key);
bool space_write(struct space *space, u64 to, const void *from, u64 length,
		 u8 key);

/* Copy a string of less than size bytes, including its final zero. */
bool space_read_string(struct space *space, char *to, u64 from, u64 size,
		       u8 key);

#endif

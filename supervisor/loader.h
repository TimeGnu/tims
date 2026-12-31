/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_LOADER_H
#define TIMS_LOADER_H

#include "space.h"

/*
 * Load a position-independent ELF program into a space. Returns 0 and
 * the entry address, or a negative error.
 */
int program_load(struct space *space, const u8 *image, u64 size, u8 key,
		 int owner, u64 *entry);

struct program {
	const u8 *image;
	u64 size;
	u64 frames;		/* to give back; 0 for a built-in program */
};

/*
 * Get a program's image into the supervisor's storage. The name is that
 * of a dataset, or of a member of SYSTEM.PROGRAMS.
 */
int program_get(const char *name, struct program *program);
void program_put(struct program *program);

#endif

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

/* Find a program by name. */
bool program_find(const char *name, const u8 **image, u64 *size);

#endif

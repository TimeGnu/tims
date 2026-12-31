/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_RANDOM_H
#define TIMS_RANDOM_H

#include "types.h"

/*
 * Fill storage with random bytes. False if the CPU has no generator: the
 * bytes then only look random, and must not protect a secret.
 */
bool random_fill(u8 *to, u64 length);

#endif

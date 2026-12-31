/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_LINK_H
#define TIMS_LINK_H

#include "types.h"

/*
 * The network link: a channel-to-channel adapter with two subchannels,
 * one for each direction. Data goes in blocks of IP packets, which only
 * the network service looks into.
 */
#define LINK_BLOCK_MAX	20480

void link_init(void);

/* For the running task, as the system calls of the same names */
s64 link_read(u64 buffer, u64 size, u64 ecb);
s64 link_write(u64 data, u64 length);

/* The task that reads may have ended. */
void link_task_ended(int task);

#endif

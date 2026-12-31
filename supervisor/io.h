/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_IO_H
#define TIMS_IO_H

#include "types.h"

/* Format-1 channel command word */
struct ccw {
	u8 command;
	u8 flags;
	u16 count;
	u32 address;
} __attribute__((aligned(8)));

#define CCW_CHAIN_COMMAND	0x40
#define CCW_SUPPRESS_LENGTH	0x20

#define CCW_SENSE_ID		0xe4

enum io_result {
	IO_OK,
	IO_NOT_OPERATIONAL,	/* nothing answers there */
	IO_ERROR,		/* the device or channel reported a problem */
	IO_TIMEOUT
};

/* Subchannel IDs run upwards from this one. */
#define FIRST_SUBCHANNEL	0x00010000U
#define LAST_SUBCHANNEL		0x0001ffffU

/*
 * Find the device behind a subchannel. Returns false once we are past
 * the last subchannel. *valid is false for a subchannel with no device.
 */
bool io_probe(u32 subchannel, bool *valid, u16 *device);

/* Allow I/O on a subchannel. */
enum io_result io_enable(u32 subchannel);

/* Run a channel program and wait for it, without using interrupts. */
enum io_result io_run(u32 subchannel, struct ccw *program);

#endif

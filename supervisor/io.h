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

/* The same, giving up after a limit in time-of-day clock units */
enum io_result io_run_for(u32 subchannel, struct ccw *program, u64 limit);

/*
 * Run a channel program while other tasks use the CPU. Only one task at
 * a time may use a subchannel; the caller sees to that.
 */
enum io_result io_wait(u32 subchannel, struct ccw *program);

/*
 * Start a channel program and have a function called when it is done.
 * The function runs with interrupts masked and must not wait. If the
 * result is not IO_OK, nothing was started and it will not be called.
 */
typedef void io_done(void *context, enum io_result result, u16 residual);
enum io_result io_start(u32 subchannel, struct ccw *program, io_done *done,
			void *context);

/* Have a function called when a device presents status on its own. */
#define DEVICE_ATTENTION	0x80
#define DEVICE_END		0x04

typedef void io_attention(void *context, u8 status);
void io_on_attention(u32 subchannel, io_attention *handler, void *context);

/* Ask a device what it is. Fills 7 bytes; false if it does not say. */
bool io_identify(u32 subchannel, u8 id[8]);

/* Called at each I/O interrupt */
void io_interrupt_from(u32 subchannel);

#endif

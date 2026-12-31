/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "link.h"
#include "console.h"
#include "io.h"
#include "storage.h"
#include "task.h"

#define CCW_WRITE	0x01
#define CCW_READ	0x02
#define FRAMES		(LINK_BLOCK_MAX / PAGE_SIZE + 1)

static u32 read_subchannel, write_subchannel;
static u8 *in, *out;
static struct ccw read_program, write_program;
static bool reading;			/* a read is under way */
static bool failed;
static u64 available;			/* bytes in the read buffer */
static struct task *reader;
static u64 reader_ecb;
static struct lock write_lock;

void link_init(void)
{
	u32 subchannel;
	u16 device;
	bool valid;
	u8 id[8];

	for (subchannel = FIRST_SUBCHANNEL;
	     subchannel < LAST_SUBCHANNEL &&
	     io_probe(subchannel, &valid, &device); subchannel++)
		if (valid && io_identify(subchannel, id) &&
		    id[1] == 0x30 && id[2] == 0x88) {
			/* The one after it is for writing. */
			if (!io_identify(subchannel + 1, id) ||
			    id[1] != 0x30 || id[2] != 0x88)
				return;
			in = (u8 *)frames_get(FRAMES);
			out = (u8 *)frames_get(FRAMES);
			if (!in || !out)
				return;
			read_subchannel = subchannel;
			write_subchannel = subchannel + 1;
			console_line("Network link %04x", (u64)device);
			return;
		}
}

static void read_done(void *context, enum io_result result, u16 residual)
{
	u64 ecb = reader_ecb;

	(void)context;
	reading = false;
	if (result == IO_OK)
		available = LINK_BLOCK_MAX - residual;
	else
		failed = true;
	reader_ecb = 0;
	if (ecb && reader)
		ecb_post(reader->session, ecb, 0, 0);
}

s64 link_read(u64 buffer, u64 size, u64 ecb)
{
	struct space *space = &current->session->space;
	u32 zero = 0;
	u64 length = available;

	if (!read_subchannel)
		return -E_NOT_FOUND;
	if (failed) {
		failed = false;
		return -E_IO;
	}
	if (length) {
		if (!space_write(space, buffer, in,
				 length < size ? length : size, current->key))
			return -E_ADDRESS;
		available = 0;
		return (s64)length;
	}
	if (!ecb || ecb % 4 != 0 ||
	    !space_write(space, ecb, &zero, 4, current->key))
		return -E_ADDRESS;
	reader = current;
	reader_ecb = ecb;
	if (!reading) {
		read_program = (struct ccw) { CCW_READ, CCW_SUPPRESS_LENGTH,
					      LINK_BLOCK_MAX,
					      (u32)(u64)in };
		reading = true;
		if (io_start(read_subchannel, &read_program, read_done,
			     NULL) != IO_OK) {
			reading = false;
			return -E_IO;
		}
	}
	return -E_WAIT;
}

s64 link_write(u64 data, u64 length)
{
	enum io_result result = IO_ERROR;
	bool copied;

	if (!write_subchannel)
		return -E_NOT_FOUND;
	if (length == 0 || length > LINK_BLOCK_MAX)
		return -E_ARGUMENT;
	lock_get(&write_lock);
	copied = space_read(&current->session->space, out, data, length,
			    current->key);
	if (copied) {
		write_program = (struct ccw) { CCW_WRITE, CCW_SUPPRESS_LENGTH,
					       (u16)length, (u32)(u64)out };
		result = io_wait(write_subchannel, &write_program);
	}
	lock_put(&write_lock);
	return !copied ? -E_ADDRESS : result == IO_OK ? 0 : -E_IO;
}

void link_task_ended(int task)
{
	if (reader && reader->id == task) {
		reader = NULL;
		reader_ecb = 0;
	}
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Channel I/O, in two styles. Polled I/O works at any time, even while
 * reporting a failure. I/O with interrupts lets other tasks run.
 */
#include "io.h"
#include "cpu.h"
#include "storage.h"
#include "task.h"

/* Subchannel information block */
struct schib {
	u32 parameter;
	u8 flags0;
	u8 flags1;
	u16 device;
	u32 path[5];
	u32 status[3];
	u32 model[3];
} __attribute__((aligned(8)));

#define SCHIB_ENABLED		0x80	/* flags1 */
#define SCHIB_DEVICE_VALID	0x01	/* flags1 */

/* Operation request block */
struct orb {
	u32 parameter;
	u32 flags;
	u32 program;
	u32 extension[5];
} __attribute__((aligned(8)));

#define ORB_FORMAT_1		0x00800000U
#define ORB_ALL_PATHS		0x0000ff00U

/* Interruption response block */
struct irb {
	u32 control;
	u32 ccw;
	u8 device_status;
	u8 channel_status;
	u16 residual;
	u32 rest[21];
} __attribute__((aligned(8)));

#define IRB_DEFERRED_CC		0x03000000U
#define IRB_START_FUNCTION	0x00004000U
#define IRB_SECONDARY		0x00000002U
#define IRB_ALERT		0x00000010U

#define DEVICE_ENDED		0x0c	/* channel end and device end */


/* The channel subsystem takes the subchannel ID in register 1. */
#define SUBCHANNEL_OP(name, instruction, type, access)			\
static inline int name(u32 subchannel, type *block)			\
{									\
	register u64 r1 asm("1") = subchannel;				\
	int cc;								\
									\
	asm volatile(							\
		"	" instruction "	%1\n"				\
		"	ipm	%0\n"					\
		"	srl	%0,28\n"				\
		: "=d" (cc), access (*block)				\
		: "d" (r1)						\
		: "cc", "memory");					\
	return cc;							\
}

SUBCHANNEL_OP(store_subchannel, "stsch", struct schib, "=Q")
SUBCHANNEL_OP(modify_subchannel, "msch", struct schib, "+Q")
SUBCHANNEL_OP(start_subchannel, "ssch", struct orb, "+Q")
SUBCHANNEL_OP(test_subchannel, "tsch", struct irb, "=Q")

/* Requests under way and attention handlers */
#define SLOTS 64

static struct {
	u32 subchannel;			/* 0 if unused */
	io_done *done;
	void *context;
} requests[SLOTS];

static struct {
	u32 subchannel;
	io_attention *handler;
	void *context;
	u8 status;			/* not yet handed over */
} attentions[SLOTS];

static void note_status(u32 subchannel, u8 status)
{
	for (int i = 0; i < SLOTS; i++)
		if (attentions[i].subchannel == subchannel)
			attentions[i].status |= status;
}

/* Status that came while we were busy with something else */
static void note_attention(u32 subchannel, const struct irb *irb)
{
	if (!(irb->control & IRB_START_FUNCTION))
		note_status(subchannel, irb->device_status);
	else if (irb->device_status & DEVICE_ATTENTION)
		note_status(subchannel, DEVICE_ATTENTION);
}

/*
 * Handlers do I/O of their own, so call them only when no channel
 * program is being polled.
 */
static void run_attentions(void)
{
	static bool running;

	if (running)
		return;
	running = true;
	for (int i = 0; i < SLOTS; i++)
		while (attentions[i].status) {
			u8 status = attentions[i].status;

			attentions[i].status = 0;
			attentions[i].handler(attentions[i].context, status);
		}
	running = false;
}

void io_on_attention(u32 subchannel, io_attention *handler, void *context)
{
	for (int i = 0; i < SLOTS; i++)
		if (!attentions[i].subchannel) {
			attentions[i].subchannel = subchannel;
			attentions[i].handler = handler;
			attentions[i].context = context;
			return;
		}
}

static enum io_result judge(const struct irb *irb)
{
	if (irb->control & IRB_DEFERRED_CC)
		return IO_NOT_OPERATIONAL;
	if ((irb->device_status & ~DEVICE_ATTENTION) != DEVICE_ENDED ||
	    irb->channel_status != 0)
		return IO_ERROR;
	return IO_OK;
}

void io_interrupt_from(u32 subchannel)
{
	struct irb irb;
	bool expected = false;

	if (test_subchannel(subchannel, &irb) != 0)
		return;
	if (irb.control & IRB_START_FUNCTION &&
	    irb.control & (IRB_SECONDARY | IRB_ALERT))
		for (int i = 0; i < SLOTS; i++)
			if (requests[i].subchannel == subchannel) {
				requests[i].subchannel = 0;
				requests[i].done(requests[i].context,
						 judge(&irb), irb.residual);
				expected = true;
				break;
			}
	if (expected)
		note_attention(subchannel, &irb);
	else	/* including the end of something we gave up on */
		note_status(subchannel, irb.device_status);
	run_attentions();
}

enum io_result io_start(u32 subchannel, struct ccw *program, io_done *done,
			void *context)
{
	struct orb orb = {
		.flags = ORB_FORMAT_1 | ORB_ALL_PATHS,
		.program = (u32)(uintptr_t)program,
	};
	struct irb irb;
	u64 start = tod_clock();
	int cc, slot;

	for (slot = 0; requests[slot].subchannel; slot++)
		if (slot == SLOTS - 1)
			return IO_ERROR;
	while ((cc = start_subchannel(subchannel, &orb)) != 0) {
		if (cc == 3)
			return IO_NOT_OPERATIONAL;
		if (tod_clock() - start > TOD_SECOND)
			return IO_TIMEOUT;
		if (test_subchannel(subchannel, &irb) == 0)
			note_attention(subchannel, &irb);
	}
	requests[slot].subchannel = subchannel;
	requests[slot].done = done;
	requests[slot].context = context;
	return IO_OK;
}

struct waiter {
	struct task *task;
	bool finished;
	enum io_result result;
};

static void wake_waiter(void *context, enum io_result result, u16 residual)
{
	struct waiter *waiter = context;

	(void)residual;
	waiter->result = result;
	waiter->finished = true;
	task_wake(waiter->task);
}

enum io_result io_wait(u32 subchannel, struct ccw *program)
{
	struct waiter waiter = { .task = current };
	enum io_result result = io_start(subchannel, program, wake_waiter,
					 &waiter);

	if (result != IO_OK)
		return result;
	while (!waiter.finished)
		task_block();
	return waiter.result;
}

bool io_identify(u32 subchannel, u8 id[8])
{
	static u8 buffer[8] __attribute__((aligned(8)));
	struct ccw sense_id = {
		.command = CCW_SENSE_ID,
		.flags = CCW_SUPPRESS_LENGTH,
		.count = 7,
		.address = (u32)(uintptr_t)buffer,
	};

	if (io_enable(subchannel) != IO_OK ||
	    io_run(subchannel, &sense_id) != IO_OK || buffer[0] != 0xff)
		return false;
	memcpy(id, buffer, sizeof(buffer));
	return true;
}

bool io_probe(u32 subchannel, bool *valid, u16 *device)
{
	struct schib schib;

	if (store_subchannel(subchannel, &schib) != 0)
		return false;
	*valid = schib.flags1 & SCHIB_DEVICE_VALID;
	*device = schib.device;
	return true;
}

enum io_result io_enable(u32 subchannel)
{
	struct schib schib;
	struct irb irb;
	int tries;

	for (tries = 0; tries < 5; tries++) {
		if (store_subchannel(subchannel, &schib) != 0)
			return IO_NOT_OPERATIONAL;
		if (schib.flags1 & SCHIB_ENABLED)
			return IO_OK;
		schib.flags1 |= SCHIB_ENABLED;
		switch (modify_subchannel(subchannel, &schib)) {
		case 0:			/* done: loop round to verify */
			break;
		case 1:			/* old status in the way: clear it */
			test_subchannel(subchannel, &irb);
			break;
		case 3:
			return IO_NOT_OPERATIONAL;
		}
	}
	return IO_ERROR;
}

/* Make a subchannel forget what it was doing. */
static void clear_subchannel(u32 subchannel)
{
	register u64 r1 asm("1") = subchannel;
	struct irb irb;
	u64 start = tod_clock();

	asm volatile("csch" : : "d" (r1) : "cc", "memory");
	while (test_subchannel(subchannel, &irb) != 0 &&
	       tod_clock() - start < TOD_SECOND)
		;
}

enum io_result io_run_for(u32 subchannel, struct ccw *program, u64 limit)
{
	struct orb orb = {
		.flags = ORB_FORMAT_1 | ORB_ALL_PATHS,
		.program = (u32)(uintptr_t)program,
	};
	struct irb irb;
	u64 start = tod_clock();
	int cc;

	/* cc 1 is leftover status and cc 2 is busy: clear it, try again. */
	while ((cc = start_subchannel(subchannel, &orb)) != 0) {
		if (cc == 3)
			return IO_NOT_OPERATIONAL;
		if (test_subchannel(subchannel, &irb) == 0)
			note_attention(subchannel, &irb);
		if (tod_clock() - start > limit)
			return IO_TIMEOUT;
	}

	for (;;) {
		if (tod_clock() - start > limit) {
			clear_subchannel(subchannel);
			return IO_TIMEOUT;
		}
		cc = test_subchannel(subchannel, &irb);
		if (cc == 3)
			return IO_NOT_OPERATIONAL;
		if (cc != 0)
			continue;
		note_attention(subchannel, &irb);
		if (!(irb.control & IRB_START_FUNCTION))
			continue;	/* unsolicited, such as attention */
		if (irb.control & (IRB_DEFERRED_CC | IRB_SECONDARY | IRB_ALERT))
			break;
	}
	run_attentions();
	return judge(&irb);
}

enum io_result io_run(u32 subchannel, struct ccw *program)
{
	return io_run_for(subchannel, program, 5 * TOD_SECOND);
}

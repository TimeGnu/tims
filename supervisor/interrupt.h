/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_INTERRUPT_H
#define TIMS_INTERRUPT_H

#include "cpu.h"

/* The interrupt classes, in the order of their PSWs in storage */
enum interrupt_class {
	INTERRUPT_RESTART,
	INTERRUPT_EXTERNAL,
	INTERRUPT_SVC,
	INTERRUPT_PROGRAM,
	INTERRUPT_MACHINE,
	INTERRUPT_IO,
	INTERRUPT_CLASSES
};

/* What was running when the interrupt came. Laid out by entry.S. */
struct interrupt_frame {
	struct psw psw;
	u64 gr[16];
};

/* Route all interrupts to their handlers. */
void interrupt_init(void);

/*
 * Wait for an external or I/O interrupt, then return with interrupts masked
 * again. Check for work with interrupts masked before calling: an
 * interrupt that is already pending is taken at once and never missed.
 */
void interrupt_wait(void);

/* Wait for the answer to a service call. */
void interrupt_wait_service(void);

/* True once each time the operator presses the external interrupt key. */
bool interrupt_key_pressed(void);

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_FAILURE_H
#define TIMS_FAILURE_H

#include "interrupt.h"

/*
 * Report a failure of the supervisor itself to the operator, with the
 * registers and call chain, and stop. The reason is a console_line()
 * format with one value.
 */
void __attribute__((noreturn))
fail(const struct interrupt_frame *frame, u64 wait_code,
     const char *reason, u64 value);

void __attribute__((noreturn))
fail_program_check(const struct interrupt_frame *frame, u16 code, u16 length);

#endif

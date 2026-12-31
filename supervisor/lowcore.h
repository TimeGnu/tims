/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * The start of storage, where the CPU itself reads and writes when an
 * interrupt occurs. Offsets are fixed by z/Architecture up to 0x200;
 * the save area after that is ours. Shared with assembler.
 */
#ifndef TIMS_LOWCORE_H
#define TIMS_LOWCORE_H

#define LC_RESTART_OLD		0x120
#define LC_EXTERNAL_OLD		0x130
#define LC_SVC_OLD		0x140
#define LC_PROGRAM_OLD		0x150
#define LC_MACHINE_OLD		0x160
#define LC_IO_OLD		0x170
#define LC_NEW_MINUS_OLD	0x080	/* new PSWs are this much later */

/* One 32-byte save area per interrupt class, in the order above */
#define LC_SAVE			0x200
#define LC_SAVE_SIZE		32

/* Supervisor stack of the running task */
#define LC_TASK_STACK		0x300

#ifndef __ASSEMBLER__
#include "cpu.h"

struct lowcore {
	u8 reserved1[0x086];
	u16 external_code;		/* 0x086 */
	u16 svc_length;			/* 0x088 */
	u16 svc_code;			/* 0x08a */
	u16 program_length;		/* 0x08c */
	u16 program_code;		/* 0x08e */
	u8 reserved2[0x0a8 - 0x090];
	u64 translation_address;	/* 0x0a8 */
	u8 reserved3[0x0b8 - 0x0b0];
	u32 io_subchannel;		/* 0x0b8 */
	u8 reserved4[0x0e8 - 0x0bc];
	u64 machine_code;		/* 0x0e8 */
	u8 reserved5[0x120 - 0x0f0];
	struct psw old_psw[6];		/* 0x120 */
	u8 reserved6[0x1a0 - 0x180];
	struct psw new_psw[6];		/* 0x1a0 */
	u8 save[0x300 - 0x200];
	u64 task_stack;			/* 0x300 */
};

_Static_assert(offsetof(struct lowcore, program_code) == 0x08e, "lowcore");
_Static_assert(offsetof(struct lowcore, io_subchannel) == 0x0b8, "lowcore");
_Static_assert(offsetof(struct lowcore, machine_code) == 0x0e8, "lowcore");
_Static_assert(offsetof(struct lowcore, old_psw) == 0x120, "lowcore");
_Static_assert(offsetof(struct lowcore, new_psw) == 0x1a0, "lowcore");

_Static_assert(offsetof(struct lowcore, task_stack) == LC_TASK_STACK,
	       "lowcore");

#define LOWCORE ((volatile struct lowcore *)0)
#endif

#endif

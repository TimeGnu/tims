/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Disabled wait codes: the last thing TIMS can say when it stops.
 * The code appears in the address half of the wait PSW.
 * Shared with assembler, so only plain #defines here.
 */
#ifndef TIMS_WAITCODE_H
#define TIMS_WAITCODE_H

#define WAIT_NORMAL		0x000	/* orderly stop */
#define WAIT_NOT_ZARCH		0xe01	/* CPU has no z/Architecture mode */
#define WAIT_OLD_CPU		0xe02	/* CPU is older than z10 */
#define WAIT_NO_CONSOLE		0xe03	/* no 3215 or 1052 console found */
#define WAIT_CONSOLE_ERROR	0xe04	/* console found but not writable */
#define WAIT_PROGRAM_CHECK	0xe05	/* unexpected program check */
#define WAIT_MACHINE_CHECK	0xe06	/* the hardware reported a fault */
#define WAIT_UNEXPECTED		0xe07	/* interrupt nobody asked for */
#define WAIT_NO_VOLUME		0xe08	/* the system disk is not usable */

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Supervisor call numbers. Arguments go in registers 2 to 6 and the
 * result comes back in register 2. Negative results are errors.
 */
#ifndef TIMS_SVC_H
#define TIMS_SVC_H

#define SVC_EXIT	1	/* (code) */
#define SVC_ABEND	2	/* (code) */
#define SVC_ATTACH	3	/* (program, parameter, ecb) -> task */
#define SVC_DETACH	4	/* (task) */
#define SVC_WAIT	5	/* (ecb list, count) -> index */
#define SVC_POST	6	/* (ecb, code) */
#define SVC_TIMER	7	/* (ecb, hundredths of a second) */
#define SVC_GETMAIN	8	/* (size) -> address */
#define SVC_FREEMAIN	9	/* (address) */
#define SVC_TPUT	10	/* (text, length) */

/* Errors */
#define E_ARGUMENT	1	/* an argument makes no sense */
#define E_ADDRESS	2	/* storage the caller may not use */
#define E_NOT_FOUND	3
#define E_LIMIT		4	/* a quota or table is full */
#define E_NOT_PROGRAM	5

/*
 * An event control block is a 32-bit word: a posted bit and a completion
 * code. Clear it before use. Task completion codes hold a system code
 * and a user code of 12 bits each; ABENDED marks an abnormal end.
 */
#define ECB_POSTED	0x40000000U
#define ECB_ABENDED	0x20000000U
#define ECB_CODE	0x3fffffffU
#define SYSTEM_CODE(c)	((c) >> 12 & 0xfff)
#define USER_CODE(c)	((c) & 0xfff)

#define WAIT_LIST_MAX	16

#endif

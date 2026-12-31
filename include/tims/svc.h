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
#define SVC_OPEN	11	/* (struct open_request) -> number */
#define SVC_CLOSE	12	/* (number, keep) */
#define SVC_GET		13	/* (number, buffer, size) -> length */
#define SVC_PUT		14	/* (number, buffer, length) */
#define SVC_INFO	15	/* (name, struct dataset_info) */
#define SVC_NEXT	16	/* (after name, struct dataset_info) */
#define SVC_DELETE	17	/* (name) */
#define SVC_RENAME	18	/* (old name, new name) */
#define SVC_TGET	19	/* (buffer, size, ecb) -> length */
#define SVC_ASSIGN	20	/* (logical name, dataset) */
#define SVC_ASSIGNED	21	/* (logical name, buffer) */
#define SVC_LOGON	22	/* (user, privileges); trusted only */
#define SVC_STATUS	23	/* (n, struct session_info) */
#define SVC_CLOCK	24	/* () -> time-of-day clock */
#define SVC_SHUTDOWN	25	/* (); operators only */
#define SVC_USER	26	/* (buffer) -> privileges */
#define SVC_TMODE	28	/* (TMODE_... for the next line read) */
#define SVC_SCREENPUT	29	/* (3270 data, length, erase) */
#define SVC_SCREENGET	30	/* (buffer, size, ecb) -> length */
#define SVC_SCREENEND	31	/* (); back to line by line */
#define SVC_USERLIST	27	/* (on); trusted only: reach SYSTEM.USERS */

#ifndef __ASSEMBLER__
struct session_info {
	char name[9], user[9];
	unsigned char kind;		/* 0 service, 1 interactive, 2 batch */
	unsigned char tasks;
	unsigned short terminal;	/* device number */
	unsigned int pages;		/* of 4 KB */
	unsigned long started, cpu;	/* time-of-day clock units */
};
#endif

#define TMODE_HIDDEN	1	/* do not show what is typed */
#define TMODE_COMMAND	2	/* function keys give commands */

/* Privileges */
#define PRIVILEGE_OPERATOR	1	/* manage the running system */
#define PRIVILEGE_USERADM	2	/* manage users */
#define PRIVILEGE_STORAGE	4	/* change SYSTEM datasets */
#define PRIVILEGE_AUDIT		8	/* read security records */

/* Errors */
#define E_ARGUMENT	1	/* an argument makes no sense */
#define E_ADDRESS	2	/* storage the caller may not use */
#define E_NOT_FOUND	3
#define E_LIMIT		4	/* a quota or table is full */
#define E_NOT_PROGRAM	5
#define E_NAME		6	/* not a valid name */
#define E_BUSY		7	/* in use by someone else */
#define E_EXISTS	8
#define E_END		9	/* no more records */
#define E_SPACE		10	/* the disk is full */
#define E_IO		11	/* the device reported an error */
#define E_ACCESS	12	/* not allowed */
#define E_WAIT		13	/* nothing yet; the ECB will be posted */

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

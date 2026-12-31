/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* COMMAND: the command processor. It logs users on and runs EXEC. */
#ifndef COMMAND_H
#define COMMAND_H

#include <tims/tims.h>

#define LINE_MAX	256
#define WORDS_MAX	20

#define RC_ERROR	8
#define RC_SEVERE	12

extern char user[9];
extern unsigned int privileges;
extern bool logged_off;

/* logon.c */
bool logon(void);
bool user_exists(const char *name);
int command_password(int count, char **word);
int command_adduser(int count, char **word);
int command_deluser(int count, char **word);
int command_users(int count, char **word);

/* names.c: turn what was typed into a full dataset name */
bool complete_name(const char *typed, char *full);
bool matches(const char *pattern, const char *name);

/* commands.c */
enum find { FIND_EXACT, FIND_SHORT };
bool find_builtin(const char *name, enum find how, int *number);
int run_builtin(int number, int count, char **word);

/* batch.c */
int run_batch(const char *parameter);
int command_submit(int count, char **word);
int command_jobs(int count, char **word);
int command_cancel(int count, char **word);
int command_print(int count, char **word);

/* exec.c */
int run_program(const char *dataset, const char *name,
		const char *parameter);
int run_line(const char *line);		/* as typed at the terminal */
int split_words(char *line, char **word, int max);

int fail(const char *what, long error);	/* say why; returns RC_ERROR */

#endif

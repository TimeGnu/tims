/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_SUPERVISOR_DATASET_H
#define TIMS_SUPERVISOR_DATASET_H

#include "task.h"
#include "volume.h"

/* Check a full name such as ALICE.SOURCE(HELLO) and make it a key. */
int dataset_key(const char *name, struct catalog_key *key);

/*
 * These act for the running task. Buffers are in its address space and
 * are reached with its storage key. All return a negative error, or
 * what include/tims/svc.h says.
 */
int dataset_open(const struct open_request *request);
int dataset_close(int number, bool keep);
int dataset_get(int number, u64 buffer, u64 size);
int dataset_put(int number, u64 buffer, u64 length);
int dataset_info(const char *name, struct dataset_info *info);
int dataset_next(const char *after, struct dataset_info *info);
int dataset_delete(const char *name);
int dataset_rename(const char *from, const char *to);

/*
 * Write a line that is in the supervisor's storage to the dataset that
 * the session's output goes to, whichever of its tasks opened it.
 */
int dataset_put_output(struct session *session, const char *text, u64 length);
void dataset_close_output(struct session *session);
bool dataset_is_open_output(int number);

/* Close what a task left open, keeping output only after a normal end. */
void dataset_task_ended(struct task *task, bool normal);

/*
 * Read a whole STREAM dataset into new frames for the loader. The caller
 * gives them back with frames_put().
 */
int dataset_read_all(const char *name, u64 *address, u64 *frames, u64 *size);

#endif

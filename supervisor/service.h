/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_SERVICE_H
#define TIMS_SERVICE_H

#include "task.h"

/* Messages between programs and services; see include/tims/svc.h. */
int service_register(const char *name, bool tell_ended);
s64 service_call(u64 request);
s64 service_receive(u64 request);
int service_reply(int message, u64 data, s64 length);

/* Drop what a task has asked for, and fail what it was asked. */
void service_task_ended(struct task *task);

#endif

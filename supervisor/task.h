/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_TASK_H
#define TIMS_TASK_H

#include <tims/dataset.h>
#include <tims/svc.h>

#include "interrupt.h"
#include "space.h"

#define NAME_MAX	8
#define PARAMETER_MAX	256
#define ASSIGNED_MAX	16

/* A lock that waits. Release it before returning to a program. */
struct lock {
	struct task *owner;
};

enum session_kind { SESSION_SERVICE, SESSION_INTERACTIVE, SESSION_BATCH };

struct session {
	bool in_use, ended;
	char name[NAME_MAX + 1];
	char user[NAME_MAX + 1];	/* empty until someone logs on */
	u32 privileges;
	enum session_kind kind;
	struct space space;
	struct task *root;
	struct terminal *terminal;
	int output;			/* dataset for TPUT, or 0 */
	struct lock output_lock;
	struct session *notify;		/* post this ECB there at the end; */
	u64 notify_ecb;			/* nobody waits for the session */
	u64 started, cpu;
	struct {			/* logical names; empty if unused */
		char name[NAME_MAX + 1];
		char dataset[FULL_NAME_SIZE];
	} assigned[ASSIGNED_MAX];
	u32 completion;
};

enum task_state { TASK_UNUSED, TASK_READY, TASK_RUNNING, TASK_BLOCKED };

struct task {
	enum task_state state;
	int id;
	struct session *session;	/* NULL for the supervisor's own */
	struct task *parent, *children, *sibling;
	struct task *next;		/* in a ready queue */
	int level, best_level, worst_level;
	u8 key;
	bool user_list;			/* may reach SYSTEM.USERS now */
	u32 called;			/* services, one bit each */
	char acting_for[NAME_MAX + 1];	/* a service, on a user's behalf */

	u64 kernel_stack, kernel_sp;
	u64 fp[16];
	u32 fp_control, access[16];

	u64 ecbs[WAIT_LIST_MAX];	/* what WAIT is waiting for */
	u64 ecb_count;
	u64 end_ecb;			/* posted in our session at the end */
	struct lock *wants;		/* lock we are waiting for */
	const void *waits_for;		/* see task_wait_for() */
	bool dying;			/* told to end with this code */
	u32 completion;
};

extern struct task *current;
extern struct task supervisor_task;

/* Adopt the running supervisor as the first task. */
void task_init(void);

/* Give up the CPU until task_wake(). Loop on the condition. */
void task_block(void);
void task_wake(struct task *task);

/* The running task's time slice is over. */
void task_slice_over(void);

/* End the running task. */
void __attribute__((noreturn)) task_end(u32 completion);
void __attribute__((noreturn)) task_abend(u32 system_code);

/* Tell a task to end, along with everything below it. */
void task_kill(struct task *task, u32 completion);
struct task *task_find(int id);

/*
 * Wait until task_wake_waiting() is called for the same thing, or until
 * the task is told to end. Loop on both conditions.
 */
void task_wait_for(const void *thing);
void task_wake_waiting(const void *thing);

void lock_get(struct lock *lock);
void lock_put(struct lock *lock);

/* Wait for one of the ECBs in the running task's list. */
void task_wait_ecbs(void);
bool ecb_post(struct session *session, u64 ecb, u32 code, u8 key);
bool timer_set(struct session *session, u64 ecb, u64 hundredths, u8 key);
void timer_check(void);

/*
 * Load a program and make a task for it. Returns a task ID or an error.
 * For the first task in a session, parent is NULL.
 */
int task_attach(struct session *session, struct task *parent,
		const char *program, const char *parameter, u8 key,
		u64 end_ecb);

/*
 * Start a session running a program. The terminal may be NULL. Returns
 * NULL if it cannot be done.
 */
struct session *session_start(const char *name, enum session_kind kind,
			      const char *program, const char *parameter,
			      u8 key, struct terminal *terminal);

/* Batch sessions, known by number. Started on behalf of current->session. */
int job_start(const struct job_request *request, const char *program,
	      const char *parameter);
bool job_kill(int number);

/* Take over a job whose service has gone. */
int job_watch(const char *name, u64 ecb);

/* Tell a user something, if they are logged on. */
bool session_notify_user(const char *user, const char *text);

/* End every session and wait until they are gone. */
void session_end_all(bool services);

/* Describe the nth session; false if there is none. */
bool session_describe(u64 n, struct session_info *info);

/* Does this user have another interactive session? */
bool session_user_active(const char *user);

/* Wait for a session to finish and free it. */
u32 session_finish(struct session *session);

/* Called from entry.S on the way back to a program */
void task_leaving(struct interrupt_frame *frame);
void task_switched(void);
void switch_context(u64 *old_sp, u64 new_sp);
void task_first_run(void);

/* End all sessions and stop; main.c */
void supervisor_shut_down(void);

/* End a service, which starts it again; or start one that was given up. */
bool supervisor_restart(const char *service);

/* Supervisor calls; svc.c */
void svc_dispatch(struct interrupt_frame *frame, u16 number);

#endif

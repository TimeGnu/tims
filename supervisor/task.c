/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Tasks, sessions and the scheduler.
 *
 * The supervisor is never preempted: it runs with interrupts masked and
 * gives up the CPU only in task_block(). Programs are preempted when
 * their time slice, measured by the CPU timer, runs out.
 */
#include "task.h"
#include "clock.h"
#include "dataset.h"
#include "service.h"
#include "console.h"
#include "display.h"
#include "link.h"
#include "loader.h"
#include "lowcore.h"
#include "storage.h"
#include "terminal.h"

#define TASKS_MAX		128
#define SESSIONS_MAX		32
#define TIMERS_MAX		128
#define KERNEL_STACK_FRAMES	4
#define PROGRAM_STACK_SIZE	0x20000UL
#define SESSION_FRAME_LIMIT	8192UL		/* 32 MB */
#define LEVELS			4
#define SLICE(level)		((20UL << (level)) * (TOD_SECOND / 1000))
#define NO_SLICE		0x7fffffffffffffffUL

/* What entry.S expects below an interrupt frame */
#define STACK_FRAME		160
#define SAVED_R14		112
#define SAVED_R15		120

/* Slot 0 is only a place holder, so that no task has ID 0. */
static struct task tasks[TASKS_MAX];
static struct session sessions[SESSIONS_MAX];
static struct { u64 when, ecb; struct session *session; } timers[TIMERS_MAX];
static struct task *ready_first[LEVELS], *ready_last[LEVELS];
static struct task *finished;		/* its stack can go once we leave it */
static bool reschedule;
static u64 dispatched;			/* when the running task got the CPU */

struct task supervisor_task;
struct task *current = &supervisor_task;

static void set_slice(u64 units)
{
	asm volatile("spt %0" : : "Q" (units));
}

void task_init(void)
{
	supervisor_task.state = TASK_RUNNING;
	supervisor_task.id = -1;	/* never the ID of a real task */
	set_slice(NO_SLICE);
}

static void make_ready(struct task *task)
{
	task->state = TASK_READY;
	task->next = NULL;
	if (ready_first[task->level])
		ready_last[task->level]->next = task;
	else
		ready_first[task->level] = task;
	ready_last[task->level] = task;
	if (current->state != TASK_RUNNING || task->level < current->level)
		reschedule = true;
}

static struct task *pick(void)
{
	struct task *task;
	int level;

	for (level = 0; level < LEVELS; level++) {
		task = ready_first[level];
		if (task) {
			ready_first[level] = task->next;
			return task;
		}
	}
	return NULL;
}

/* Registers that only programs use */
static void save_program_registers(struct task *t)
{
	asm volatile(
		"std 0,0(%0)\n std 1,8(%0)\n std 2,16(%0)\n std 3,24(%0)\n"
		"std 4,32(%0)\n std 5,40(%0)\n std 6,48(%0)\n std 7,56(%0)\n"
		"std 8,64(%0)\n std 9,72(%0)\n std 10,80(%0)\n"
		"std 11,88(%0)\n std 12,96(%0)\n std 13,104(%0)\n"
		"std 14,112(%0)\n std 15,120(%0)\n"
		"stfpc 0(%1)\n stam 0,15,0(%2)\n"
		: : "a" (t->fp), "a" (&t->fp_control), "a" (t->access)
		: "memory");
}

static void load_program_registers(const struct task *t)
{
	asm volatile(
		"ld 0,0(%0)\n ld 1,8(%0)\n ld 2,16(%0)\n ld 3,24(%0)\n"
		"ld 4,32(%0)\n ld 5,40(%0)\n ld 6,48(%0)\n ld 7,56(%0)\n"
		"ld 8,64(%0)\n ld 9,72(%0)\n ld 10,80(%0)\n"
		"ld 11,88(%0)\n ld 12,96(%0)\n ld 13,104(%0)\n"
		"ld 14,112(%0)\n ld 15,120(%0)\n"
		"lfpc 0(%1)\n lam 0,15,0(%2)\n"
		: : "a" (t->fp), "a" (&t->fp_control), "a" (t->access)
		: "memory");
}

void task_switched(void)
{
	if (finished) {
		frames_put(finished->kernel_stack, KERNEL_STACK_FRAMES);
		finished->state = TASK_UNUSED;
		finished = NULL;
	}
}

static void schedule(void)
{
	struct task *previous = current;
	struct task *next;

	if (previous->session)
		previous->session->cpu += tod_clock() - dispatched;
	while (!(next = pick())) {
		set_slice(NO_SLICE);
		interrupt_wait();
	}
	dispatched = tod_clock();
	reschedule = false;
	next->state = TASK_RUNNING;
	set_slice(next->session ? SLICE(next->level) : NO_SLICE);
	if (next == previous)
		return;

	save_program_registers(previous);
	load_program_registers(next);
	current = next;
	LOWCORE->task_stack = next->kernel_stack +
			      KERNEL_STACK_FRAMES * PAGE_SIZE;
	if (next->session)
		asm volatile("lctlg 1,1,%0" : :
			     "Q" (next->session->space.control) : "memory");
	switch_context(&previous->kernel_sp, next->kernel_sp);
	task_switched();
}

void task_block(void)
{
	current->state = TASK_BLOCKED;
	schedule();
}

void task_wake(struct task *task)
{
	if (task->state != TASK_BLOCKED)
		return;
	/* Work that waits for something outside deserves a quick reply. */
	task->level = task->best_level;
	make_ready(task);
}

void task_wait_for(const void *thing)
{
	current->waits_for = thing;
	task_block();
	current->waits_for = NULL;
}

void task_wake_waiting(const void *thing)
{
	for (int i = 1; i < TASKS_MAX; i++)
		if (tasks[i].waits_for == thing)
			task_wake(&tasks[i]);
}

void lock_get(struct lock *lock)
{
	while (lock->owner) {
		current->wants = lock;
		task_block();
	}
	current->wants = NULL;
	lock->owner = current;
}

void lock_put(struct lock *lock)
{
	lock->owner = NULL;
	if (supervisor_task.wants == lock)
		task_wake(&supervisor_task);
	for (int i = 1; i < TASKS_MAX; i++)
		if (tasks[i].wants == lock)
			task_wake(&tasks[i]);
}

void task_slice_over(void)
{
	set_slice(NO_SLICE);
	if (current->level < current->worst_level)
		current->level++;
	reschedule = true;
}

void task_leaving(struct interrupt_frame *frame)
{
	(void)frame;
	if (reschedule) {
		reschedule = false;
		make_ready(current);
		schedule();
	}
	if (current->dying)
		task_end(current->completion);
}

struct task *task_find(int id)
{
	if (id < 1 || id >= TASKS_MAX || tasks[id].state == TASK_UNUSED)
		return NULL;
	return &tasks[id];
}

void task_kill(struct task *task, u32 completion)
{
	if (task->dying)
		return;
	task->dying = true;
	task->completion = completion;
	/* Only these two kinds of wait can be cut short. */
	if (task->ecb_count > 0 || task->waits_for)
		task_wake(task);
}

void task_end(u32 completion)
{
	struct task *task = current, **link;
	struct session *session = task->session;

	task->dying = true;
	task->completion = completion;
	task->ecb_count = 0;

	/* A task takes everything below it along. */
	for (struct task *t = task->children; t; t = t->sibling)
		task_kill(t, ECB_ABENDED | 0x13eU << 12);
	while (task->children)
		task_block();

	terminal_task_ended(session->terminal, task->id);
	service_task_ended(task);
	link_task_ended(task->id);
	if (!task->parent)		/* output so far is worth keeping */
		dataset_close_output(session);
	dataset_task_ended(task, !(completion & ECB_ABENDED));
	space_release_owner(&session->space, task->id);
	if (task->parent) {
		for (link = &task->parent->children; *link != task;
		     link = &(*link)->sibling)
			;
		*link = task->sibling;
		if (task->end_ecb)
			ecb_post(session, task->end_ecb, completion, 0);
		if (task->parent->dying && task->parent->ecb_count == 0)
			task_wake(task->parent);
	} else {
		for (int i = 0; i < TIMERS_MAX; i++)
			if (timers[i].session == session)
				timers[i].session = NULL;
		if (session->terminal)
			terminal_leave(session->terminal);
		space_destroy(&session->space);
		session->completion = completion;
		session->ended = true;
		for (int i = 0; i < SESSIONS_MAX; i++)
			if (sessions[i].notify == session)
				sessions[i].notify = NULL;
		if (session->notify_ecb) {
			if (session->notify)
				ecb_post(session->notify, session->notify_ecb,
					 completion, 0);
			session->in_use = false;
		}
		task_wake(&supervisor_task);
	}
	finished = task;
	task->state = TASK_BLOCKED;
	schedule();
	__builtin_unreachable();
}

void task_abend(u32 system_code)
{
	task_end(ECB_ABENDED | system_code << 12);
}

void task_wait_ecbs(void)
{
	while (!current->dying) {
		for (u64 i = 0; i < current->ecb_count; i++) {
			u32 ecb;

			if (!space_read(&current->session->space, &ecb,
					current->ecbs[i], 4, current->key))
				task_abend(0x201);
			if (ecb & ECB_POSTED) {
				current->ecb_count = 0;
				return;
			}
		}
		task_block();
	}
}

bool ecb_post(struct session *session, u64 ecb, u32 code, u8 key)
{
	u32 value = ECB_POSTED | (code & ECB_CODE);
	int i;

	if (ecb % 4 != 0 || !space_write(&session->space, ecb, &value, 4, key))
		return false;
	for (i = 1; i < TASKS_MAX; i++) {
		struct task *t = &tasks[i];

		if (t->state != TASK_BLOCKED || t->session != session)
			continue;
		for (u64 j = 0; j < t->ecb_count; j++)
			if (t->ecbs[j] == ecb)
				task_wake(t);
	}
	return true;
}

bool timer_set(struct session *session, u64 ecb, u64 hundredths, u8 key)
{
	u32 zero = 0;
	int i;

	if (ecb % 4 != 0 || !space_write(&session->space, ecb, &zero, 4, key))
		return false;
	/* Setting a timer again for the same ECB replaces it. */
	for (i = 0; i < TIMERS_MAX; i++)
		if (timers[i].session == session && timers[i].ecb == ecb)
			break;
	if (i == TIMERS_MAX)
		for (i = 0; i < TIMERS_MAX && timers[i].session; i++)
			;
	if (i == TIMERS_MAX)
		return false;
	timers[i].session = session;
	timers[i].ecb = ecb;
	timers[i].when = tod_clock() + hundredths * (TOD_SECOND / 100);
	return true;
}

void timer_check(void)
{
	u64 now = tod_clock();
	int i;

	for (i = 0; i < TIMERS_MAX; i++)
		if (timers[i].session && timers[i].when <= now) {
			struct session *session = timers[i].session;

			timers[i].session = NULL;
			ecb_post(session, timers[i].ecb, 0, 0);
		}
}

int task_attach(struct session *session, struct task *parent,
		const char *program, const char *parameter, u8 key,
		u64 end_ecb)
{
	static const u8 levels[3][2] = {
		[SESSION_SERVICE] = { 0, 0 },
		[SESSION_INTERACTIVE] = { 1, 3 },
		[SESSION_BATCH] = { 2, 3 },
	};
	struct interrupt_frame *frame;
	struct task *task = NULL;
	struct program image;
	u64 entry, stack, sp, length = strlen(parameter) + 1;
	int i, error;

	error = program_get(program, &image);
	if (error < 0)
		return error;
	for (i = 1; i < TASKS_MAX && !task; i++)
		if (tasks[i].state == TASK_UNUSED)
			task = &tasks[i];
	if (!task) {
		program_put(&image);
		return -E_LIMIT;
	}
	memset(task, 0, sizeof(*task));
	task->id = (int)(task - tasks);
	task->session = session;
	task->key = key;
	task->end_ecb = end_ecb;
	task->best_level = task->level = levels[session->kind][0];
	task->worst_level = levels[session->kind][1];
	task->kernel_stack = frames_get(KERNEL_STACK_FRAMES);
	if (!task->kernel_stack) {
		program_put(&image);
		return -E_LIMIT;
	}

	error = program_load(&session->space, image.image, image.size, key,
			     task->id, &entry);
	program_put(&image);
	stack = space_reserve(&session->space, PROGRAM_STACK_SIZE, key,
			      task->id);
	sp = (stack + PROGRAM_STACK_SIZE - length) & ~7UL;
	if (error == 0 &&
	    (!stack || !space_write(&session->space, sp, parameter, length, 0)))
		error = -E_LIMIT;
	if (error) {
		space_release_owner(&session->space, task->id);
		frames_put(task->kernel_stack, KERNEL_STACK_FRAMES);
		return error;
	}

	/* Build the stack as if an interrupt had come from the program. */
	task->kernel_sp = task->kernel_stack +
		KERNEL_STACK_FRAMES * PAGE_SIZE - sizeof(*frame) - STACK_FRAME;
	frame = (struct interrupt_frame *)(task->kernel_sp + STACK_FRAME);
	frame->psw.mask = PSW_PROGRAM | (u64)key << PSW_KEY_SHIFT;
	frame->psw.address = entry;
	frame->gr[2] = sp;
	frame->gr[15] = sp - STACK_FRAME;
	*(u64 *)(task->kernel_sp - STACK_FRAME + SAVED_R14) =
		(u64)task_first_run;
	*(u64 *)(task->kernel_sp - STACK_FRAME + SAVED_R15) = task->kernel_sp;
	task->kernel_sp -= STACK_FRAME;

	task->parent = parent;
	if (parent) {
		task->sibling = parent->children;
		parent->children = task;
	} else {
		session->root = task;
	}
	make_ready(task);
	return task->id;
}

struct session *session_start(const char *name, enum session_kind kind,
			      const char *program, const char *parameter,
			      u8 key, struct terminal *terminal)
{
	struct session *session = NULL;
	int i;

	for (i = 0; i < SESSIONS_MAX && !session; i++)
		if (!sessions[i].in_use)
			session = &sessions[i];
	if (!session)
		return NULL;
	memset(session, 0, sizeof(*session));
	for (i = 0; i < NAME_MAX && name[i]; i++)
		session->name[i] = name[i];
	session->kind = kind;
	session->started = tod_clock();
	session->terminal = terminal;
	if (terminal) {
		terminal->session = session;
		terminal->mode = 0;
		terminal->waiting = 0;
	}
	if (!space_create(&session->space, SESSION_FRAME_LIMIT))
		return NULL;
	session->in_use = true;
	if (task_attach(session, NULL, program, parameter, key, 0) < 0) {
		space_destroy(&session->space);
		session->in_use = false;
		if (terminal)
			terminal->session = NULL;
		return NULL;
	}
	return session;
}

u32 session_finish(struct session *session)
{
	while (!session->ended)
		task_block();
	session->in_use = false;
	return session->completion;
}

bool session_user_active(const char *user)
{
	for (int i = 0; i < SESSIONS_MAX; i++)
		if (sessions[i].in_use && !sessions[i].ended &&
		    &sessions[i] != current->session &&
		    sessions[i].kind == SESSION_INTERACTIVE &&
		    memcmp(sessions[i].user, user, strlen(user) + 1) == 0)
			return true;
	return false;
}

bool session_describe(u64 n, struct session_info *info)
{
	struct session *s = NULL;
	int i;

	for (i = 0; i < SESSIONS_MAX; i++)
		if (sessions[i].in_use && !sessions[i].ended && n-- == 0) {
			s = &sessions[i];
			break;
		}
	if (!s)
		return false;
	memset(info, 0, sizeof(*info));
	memcpy(info->name, s->name, sizeof(s->name));
	memcpy(info->user, s->user, sizeof(s->user));
	info->kind = (u8)s->kind;
	info->pages = (u32)s->space.frames;
	info->started = s->started;
	info->cpu = s->cpu;
	info->terminal = s->terminal ? s->terminal->device : 0;
	for (i = 1; i < TASKS_MAX; i++)
		if (tasks[i].state != TASK_UNUSED && tasks[i].session == s)
			info->tasks++;
	return true;
}

int job_start(const struct job_request *request, const char *program,
	      const char *parameter)
{
	struct session *session;

	/* Only COMMAND is trusted with its key. */
	session = session_start(request->name, SESSION_BATCH,
				program ? program : "COMMAND", parameter,
				program ? KEY_PROGRAM : KEY_COMMAND, NULL);
	if (!session)
		return -E_LIMIT;
	/* It cannot have run yet: we have not given up the CPU since. */
	memcpy(session->user, request->user, sizeof(session->user));
	session->privileges = request->privileges;
	session->notify = current->session;
	session->notify_ecb = (u64)request->ecb;
	return (int)(session - sessions) + 1;
}

int job_watch(const char *name, u64 ecb)
{
	for (int i = 0; i < SESSIONS_MAX; i++) {
		struct session *s = &sessions[i];

		if (s->in_use && !s->ended && s->kind == SESSION_BATCH &&
		    memcmp(s->name, name, strlen(name) + 1) == 0) {
			s->notify = current->session;
			s->notify_ecb = ecb;
			return i + 1;
		}
	}
	return -E_NOT_FOUND;
}

bool job_kill(int number)
{
	struct session *s = &sessions[number - 1];

	if (number < 1 || number > SESSIONS_MAX || !s->in_use || s->ended ||
	    s->kind != SESSION_BATCH || !s->root)
		return false;
	task_kill(s->root, ECB_ABENDED | 0x13eU << 12);
	return true;
}

bool session_notify_user(const char *user, const char *text)
{
	for (int i = 0; i < SESSIONS_MAX; i++) {
		struct session *s = &sessions[i];

		if (!s->in_use || s->ended || !s->terminal ||
		    memcmp(s->user, user, strlen(user) + 1) != 0)
			continue;
		if (s->terminal->display)
			display_append(s->terminal, text, strlen(text));
		else
			console_line("%s", text);
		return true;
	}
	return false;
}

void session_end_all(bool services)
{
	bool any;

	do {
		any = false;
		for (int i = 0; i < SESSIONS_MAX; i++) {
			struct session *s = &sessions[i];

			if (!s->in_use || s->ended ||
			    (s->kind == SESSION_SERVICE) != services)
				continue;
			any = true;
			if (s->root)
				task_kill(s->root,
					  ECB_ABENDED | 0x222U << 12);
		}
		if (any)
			task_block();
	} while (any);
}

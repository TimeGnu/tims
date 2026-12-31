/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Messages. The supervisor keeps a copy of each request until the service
 * takes it, and writes the reply straight to the caller. Neither side
 * can reach the other's storage.
 */
#include "service.h"
#include "storage.h"

#define SERVICES_MAX	16
#define MESSAGES_MAX	64

struct service {
	char name[NAME_MAX + 1];	/* empty if unused */
	struct task *task;
	u64 ecb;			/* to post when a message comes */
	bool tell_ended;		/* it wants to know when callers end */
	u64 ended[2];			/* callers that have; a bit each */
};

struct message {
	enum { MESSAGE_FREE, MESSAGE_QUEUED, MESSAGE_TAKEN } state;
	u64 order;
	struct service *service;
	struct task *caller;		/* NULL once it has gone */
	u64 data, length;		/* one frame */
	u64 reply, reply_size, ecb;
};

static struct service services[SERVICES_MAX];
static struct message messages[MESSAGES_MAX];

static struct service *find_service(const char *name)
{
	for (int i = 0; i < SERVICES_MAX; i++)
		if (memcmp(services[i].name, name, strlen(name) + 1) == 0)
			return &services[i];
	return NULL;
}

int service_register(const char *name, bool tell_ended)
{
	struct service *s;

	if (!name[0])
		return -E_NAME;
	if (find_service(name))
		return -E_EXISTS;
	s = find_service("");
	if (!s)
		return -E_LIMIT;
	memcpy(s->name, name, strlen(name) + 1);
	s->task = current;
	s->tell_ended = tell_ended;
	s->ecb = 0;
	return 0;
}

static void release(struct message *m)
{
	if (m->data)
		frames_put(m->data, 1);
	m->data = 0;
	m->state = MESSAGE_FREE;
}

static void wake_service(struct service *s)
{
	u64 ecb = s->ecb;

	s->ecb = 0;
	if (ecb)
		ecb_post(s->task->session, ecb, 0, 0);
}

static void answer(struct message *m, u32 code)
{
	if (m->caller)
		ecb_post(m->caller->session, m->ecb, code, 0);
	release(m);
}

s64 service_call(u64 address)
{
	static u64 order;
	struct space *space = &current->session->space;
	struct call_request request;
	struct message *m = NULL;
	struct service *s;
	u32 zero = 0;
	u64 ecb;

	if (!space_read(space, &request, address, sizeof(request),
			current->key))
		return -E_ADDRESS;
	request.service[NAME_MAX] = '\0';
	ecb = (u64)request.ecb;
	if (request.length > MESSAGE_MAX)
		return -E_ARGUMENT;
	s = request.service[0] ? find_service(request.service) : NULL;
	if (!s)
		return -E_SERVICE;
	for (int i = 0; i < MESSAGES_MAX && !m; i++)
		if (messages[i].state == MESSAGE_FREE)
			m = &messages[i];
	if (!m)
		return -E_LIMIT;
	if (!ecb || ecb % 4 != 0 ||
	    !space_write(space, ecb, &zero, 4, current->key))
		return -E_ADDRESS;
	m->data = frames_get(1);
	if (!m->data)
		return -E_LIMIT;
	if (!space_read(space, (void *)m->data, (u64)request.data,
			request.length, current->key)) {
		release(m);
		return -E_ADDRESS;
	}
	m->state = MESSAGE_QUEUED;
	m->order = ++order;
	m->service = s;
	m->caller = current;
	m->length = request.length;
	m->reply = (u64)request.reply;
	m->reply_size = request.reply_size;
	m->ecb = ecb;
	if (s->tell_ended)
		current->called |= 1U << (s - services);
	wake_service(s);
	return 0;
}

s64 service_receive(u64 address)
{
	struct space *space = &current->session->space;
	struct message *m = NULL;
	struct service *s = NULL;
	struct received r;
	u32 zero = 0;

	for (int i = 0; i < SERVICES_MAX; i++)
		if (services[i].name[0] && services[i].task == current)
			s = &services[i];
	if (!s)
		return -E_SERVICE;
	if (!space_read(space, &r, address, sizeof(r), current->key))
		return -E_ADDRESS;
	/* These come first: a new task may have the same number. */
	for (int i = 0; i < 128; i++)
		if (s->ended[i / 64] >> i % 64 & 1) {
			s->ended[i / 64] &= ~(1UL << i % 64);
			return CALLER_ENDED + i;
		}
	for (int i = 0; i < MESSAGES_MAX; i++)
		if (messages[i].state == MESSAGE_QUEUED &&
		    messages[i].service == s &&
		    (!m || messages[i].order < m->order))
			m = &messages[i];
	if (!m) {
		u64 ecb = (u64)r.ecb;

		if (!ecb || ecb % 4 != 0 ||
		    !space_write(space, ecb, &zero, 4, current->key))
			return -E_ADDRESS;
		s->ecb = ecb;
		return -E_WAIT;
	}
	r.length = m->length;
	r.caller = m->caller->id;
	r.privileges = m->caller->session->privileges;
	memcpy(r.user, m->caller->session->user, sizeof(r.user));
	if (!space_write(space, (u64)r.buffer, (void *)m->data,
			 m->length < r.size ? m->length : r.size,
			 current->key) ||
	    !space_write(space, address, &r, sizeof(r), current->key))
		return -E_ADDRESS;
	frames_put(m->data, 1);
	m->data = 0;
	m->state = MESSAGE_TAKEN;
	return m - messages + 1;
}

int service_reply(int number, u64 data, s64 length)
{
	static u8 buffer[MESSAGE_MAX];
	struct message *m = &messages[number - 1];

	if (number < 1 || number > MESSAGES_MAX ||
	    m->state != MESSAGE_TAKEN || m->service->task != current)
		return -E_ARGUMENT;
	if (length < 0) {
		answer(m, CALL_FAILED | (u32)-length);
		return 0;
	}
	if (length > MESSAGE_MAX)
		return -E_ARGUMENT;
	if (!space_read(&current->session->space, buffer, data, (u64)length,
			current->key))
		return -E_ADDRESS;
	/* The caller's key decides where the reply may go. */
	if (m->caller &&
	    !space_write(&m->caller->session->space, m->reply, buffer,
			 (u64)length < m->reply_size ? (u64)length
						     : m->reply_size,
			 m->caller->key))
		answer(m, CALL_FAILED | E_ADDRESS);
	else
		answer(m, (u32)length);
	return 0;
}

void service_task_ended(struct task *task)
{
	for (int i = 0; i < MESSAGES_MAX; i++) {
		struct message *m = &messages[i];

		if (m->state == MESSAGE_FREE)
			continue;
		if (m->caller == task) {
			m->caller = NULL;
			if (m->state == MESSAGE_QUEUED)
				release(m);
		} else if (m->service->task == task) {
			answer(m, CALL_FAILED | E_SERVICE);
		}
	}
	for (int i = 0; i < SERVICES_MAX; i++) {
		struct service *s = &services[i];

		if (!s->name[0])
			continue;
		if (s->task == task) {
			memset(s, 0, sizeof(*s));
		} else if (task->called >> i & 1) {
			s->ended[task->id / 64] |= 1UL << task->id % 64;
			wake_service(s);
		}
	}
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Supervisor calls. Never trust an argument: reach the caller's storage
 * only through space_read() and space_write(), with the caller's key.
 */
#include "console.h"
#include "dataset.h"
#include "display.h"
#include "link.h"
#include "random.h"
#include "printer.h"
#include "service.h"
#include "storage.h"
#include "terminal.h"
#include "task.h"

#define TPUT_MAX	120

static s64 svc_attach(u64 program, u64 parameter, u64 ecb)
{
	struct space *space = &current->session->space;
	char name[FULL_NAME_SIZE], text[PARAMETER_MAX];
	u32 zero = 0;

	if (!space_read_string(space, name, program, sizeof(name),
			       current->key) ||
	    !space_read_string(space, text, parameter, sizeof(text),
			       current->key))
		return -E_ADDRESS;
	if (ecb && (ecb % 4 != 0 ||
		    !space_write(space, ecb, &zero, 4, current->key)))
		return -E_ADDRESS;
	return task_attach(current->session, current, name, text, KEY_PROGRAM,
			   ecb);
}

static s64 svc_detach(u64 id)
{
	struct task *task = task_find((int)id);

	if (!task || task->parent != current)
		return -E_NOT_FOUND;
	task_kill(task, ECB_ABENDED | 0x13eU << 12);
	return 0;
}

static s64 svc_wait(u64 list, u64 count)
{
	u32 ecb;
	u64 i;

	if (count == 0 || count > WAIT_LIST_MAX)
		return -E_ARGUMENT;
	if (!space_read(&current->session->space, current->ecbs, list,
			count * 8, current->key))
		return -E_ADDRESS;
	current->ecb_count = count;
	task_wait_ecbs();
	for (i = 0; i < count; i++)
		if (space_read(&current->session->space, &ecb,
			       current->ecbs[i], 4, current->key) &&
		    ecb & ECB_POSTED)
			return (s64)i;
	return -E_ARGUMENT;		/* ending: nobody will see this */
}

static s64 svc_tput(u64 text, u64 length)
{
	struct session *session = current->session;
	char line[TPUT_MAX + 1];

	if (length > TPUT_MAX)
		return -E_ARGUMENT;
	if (!space_read(&current->session->space, line, text, length,
			current->key))
		return -E_ADDRESS;
	line[length] = '\0';
	if (session->terminal)
		terminal_put(session->terminal, line, length);
	else if (session->output)
		return dataset_put_output(session, line, length);
	else if (session->kind == SESSION_SERVICE)
		console_line("%s: %s", session->name, line);
	return 0;
}

/* Fetch a dataset name, which must fit in FULL_NAME_SIZE. */
static bool get_name(char *name, u64 address)
{
	return space_read_string(&current->session->space, name, address,
				 FULL_NAME_SIZE, current->key);
}

static s64 svc_open(u64 address)
{
	struct open_request request;

	if (!space_read(&current->session->space, &request, address,
			sizeof(request), current->key))
		return -E_ADDRESS;
	request.name[FULL_NAME_SIZE - 1] = '\0';
	return dataset_open(&request);
}

static s64 svc_info(u64 name, u64 address, bool next)
{
	char full[FULL_NAME_SIZE];
	struct dataset_info info;
	int result;

	if (!get_name(full, name))
		return -E_ADDRESS;
	result = next ? dataset_next(full, &info) : dataset_info(full, &info);
	if (result == 0 &&
	    !space_write(&current->session->space, address, &info,
			 sizeof(info), current->key))
		return -E_ADDRESS;
	return result;
}

static s64 svc_delete(u64 name)
{
	char full[FULL_NAME_SIZE];

	return get_name(full, name) ? dataset_delete(full) : -E_ADDRESS;
}

static s64 svc_rename(u64 from, u64 to)
{
	char old[FULL_NAME_SIZE], new[FULL_NAME_SIZE];

	return get_name(old, from) && get_name(new, to)
		? dataset_rename(old, new) : -E_ADDRESS;
}

/* Point a logical name at a dataset, or remove it with an empty one. */
static s64 svc_assign(u64 name, u64 dataset)
{
	struct session *s = current->session;
	char logical[NAME_MAX + 1], full[FULL_NAME_SIZE];
	int i, slot = -1;

	if (!space_read_string(&s->space, logical, name, sizeof(logical),
			       current->key) || !get_name(full, dataset))
		return -E_ADDRESS;
	if (!logical[0])
		return -E_NAME;
	for (i = ASSIGNED_MAX - 1; i >= 0; i--) {
		if (memcmp(s->assigned[i].name, logical,
			   strlen(logical) + 1) == 0) {
			slot = i;
			break;
		}
		if (!s->assigned[i].name[0])
			slot = i;
	}
	if (!full[0]) {
		if (i >= 0)
			s->assigned[i].name[0] = '\0';
		return 0;
	}
	if (slot < 0)
		return -E_LIMIT;
	memcpy(s->assigned[slot].name, logical, strlen(logical) + 1);
	memcpy(s->assigned[slot].dataset, full, sizeof(full));
	return 0;
}

static s64 svc_assigned(u64 name, u64 buffer)
{
	struct session *s = current->session;
	char logical[NAME_MAX + 1];

	if (!space_read_string(&s->space, logical, name, sizeof(logical),
			       current->key))
		return -E_ADDRESS;
	for (int i = 0; i < ASSIGNED_MAX; i++)
		if (logical[0] && memcmp(s->assigned[i].name, logical,
					 strlen(logical) + 1) == 0)
			return space_write(&s->space, buffer,
					   s->assigned[i].dataset,
					   FULL_NAME_SIZE, current->key)
				? 0 : -E_ADDRESS;
	return -E_NOT_FOUND;
}

/* The command processor has checked a password. */
static s64 svc_logon(u64 user, u64 privileges)
{
	struct session *s = current->session;
	char name[NAME_MAX + 1];

	if (current->key >= KEY_PROGRAM)
		return -E_ACCESS;
	if (!space_read_string(&s->space, name, user, sizeof(name),
			       current->key))
		return -E_ADDRESS;
	if (session_user_active(name))
		return -E_BUSY;
	memcpy(s->user, name, sizeof(name));
	memcpy(s->name, name, sizeof(name));
	s->privileges = (u32)privileges;
	return 0;
}

static s64 svc_status(u64 n, u64 buffer)
{
	struct session_info info;

	if (!session_describe(n, &info))
		return -E_NOT_FOUND;
	return space_write(&current->session->space, buffer, &info,
			   sizeof(info), current->key) ? 0 : -E_ADDRESS;
}

/* Services and what only they may do; the caller has been checked. */
static s64 svc_service(int number, u64 a, u64 b, u64 c)
{
	struct space *space = &current->session->space;
	char name[NAME_MAX + 1], text[PARAMETER_MAX];
	char program[FULL_NAME_SIZE];
	struct job_request job;

	if (current->key >= KEY_PROGRAM)
		return -E_ACCESS;
	switch (number) {
	case SVC_SERVICE:
		if (!space_read_string(space, name, a, sizeof(name),
				       current->key))
			return -E_ADDRESS;
		return service_register(name, b != 0);
	case SVC_RECEIVE:
		return service_receive(a);
	case SVC_REPLY:
		return service_reply((int)a, b, (s64)c);
	case SVC_JOBSTART:
		if (!space_read(space, &job, a, sizeof(job), current->key) ||
		    !space_read_string(space, text, (u64)job.parameter,
				       sizeof(text), current->key) ||
		    (job.program &&
		     !space_read_string(space, program, (u64)job.program,
					sizeof(program), current->key)))
			return -E_ADDRESS;
		job.name[NAME_MAX] = job.user[NAME_MAX] = '\0';
		if (!job.ecb || (u64)job.ecb % 4 != 0)
			return -E_ADDRESS;
		return job_start(&job, job.program ? program : NULL, text);
	case SVC_LINKREAD:
	case SVC_LINKWRITE:
		if (current->session->kind != SESSION_SERVICE)
			return -E_ACCESS;
		return number == SVC_LINKREAD ? link_read(a, b, c)
					      : link_write(a, b);
	case SVC_ACTFOR:
		if (current->session->kind != SESSION_SERVICE)
			return -E_ACCESS;
		if (!space_read_string(space, name, a, sizeof(name),
				       current->key))
			return -E_ADDRESS;
		memcpy(current->acting_for, name, sizeof(name));
		return 0;
	case SVC_JOBWATCH:
		if (!space_read_string(space, name, a, sizeof(name),
				       current->key) || !b || b % 4 != 0)
			return -E_ADDRESS;
		return job_watch(name, b);
	case SVC_JOBKILL:
		return job_kill((int)a) ? 0 : -E_NOT_FOUND;
	case SVC_NOTIFY:
		if (!space_read_string(space, name, a, sizeof(name),
				       current->key) ||
		    !space_read_string(space, text, b, 121, current->key))
			return -E_ADDRESS;
		return session_notify_user(name, text) ? 0 : -E_NOT_FOUND;
	case SVC_PRINT:
		if (b > PRINTER_COLUMNS)
			return -E_ARGUMENT;
		if (!space_read(space, text, a, b, current->key))
			return -E_ADDRESS;
		return printer_line(text, b, c != 0);
	case SVC_OUTPUT:
		if (a && !dataset_is_open_output((int)a))
			return -E_ARGUMENT;
		current->session->output = (int)a;
		return 0;
	}
	return -E_ARGUMENT;
}

static s64 svc_getmain(u64 size)
{
	u64 start = space_reserve(&current->session->space, size, current->key,
				  current->id);

	return start ? (s64)start : -E_LIMIT;
}

void svc_dispatch(struct interrupt_frame *frame, u16 number)
{
	u64 a = frame->gr[2], b = frame->gr[3], c = frame->gr[4];
	struct session *session = current->session;
	s64 result;

	switch (number) {
	case SVC_EXIT:
		task_end((u32)a & 0xfff);
	case SVC_ABEND:
		task_end(ECB_ABENDED | ((u32)a & 0xfff));
	case SVC_ATTACH:
		result = svc_attach(a, b, c);
		break;
	case SVC_DETACH:
		result = svc_detach(a);
		break;
	case SVC_WAIT:
		result = svc_wait(a, b);
		break;
	case SVC_POST:
		result = ecb_post(session, a, (u32)b, current->key)
			? 0 : -E_ADDRESS;
		break;
	case SVC_TIMER:
		result = b > 8640000 ? -E_ARGUMENT :
			 timer_set(session, a, b, current->key) ? 0 : -E_LIMIT;
		break;
	case SVC_GETMAIN:
		result = svc_getmain(a);
		break;
	case SVC_FREEMAIN:
		result = space_release(&session->space, a, current->key)
			? 0 : -E_ARGUMENT;
		break;
	case SVC_TPUT:
		result = svc_tput(a, b);
		break;
	case SVC_OPEN:
		result = svc_open(a);
		break;
	case SVC_CLOSE:
		result = dataset_close((int)a, b != 0);
		break;
	case SVC_GET:
		result = dataset_get((int)a, b, c);
		break;
	case SVC_PUT:
		result = dataset_put((int)a, b, c);
		break;
	case SVC_INFO:
		result = svc_info(a, b, false);
		break;
	case SVC_NEXT:
		result = svc_info(a, b, true);
		break;
	case SVC_DELETE:
		result = svc_delete(a);
		break;
	case SVC_RENAME:
		result = svc_rename(a, b);
		break;
	case SVC_TGET:
		result = session->terminal
			? terminal_get(session->terminal, a, b, c)
			: -E_END;
		break;
	case SVC_ASSIGN:
		result = svc_assign(a, b);
		break;
	case SVC_ASSIGNED:
		result = svc_assigned(a, b);
		break;
	case SVC_LOGON:
		result = svc_logon(a, b);
		break;
	case SVC_STATUS:
		result = svc_status(a, b);
		break;
	case SVC_CLOCK:
		result = (s64)tod_clock();	/* any bit may be set */
		break;
	case SVC_SHUTDOWN:
		result = -E_ACCESS;
		if (session->privileges & PRIVILEGE_OPERATOR) {
			supervisor_shut_down();
			result = 0;
		}
		break;
	case SVC_TMODE:
		result = 0;
		if (session->terminal)
			session->terminal->mode = (u8)a;
		break;
	case SVC_SCREENPUT:
		result = session->terminal
			? display_program_put(session->terminal, a, b, c != 0)
			: -E_ARGUMENT;
		break;
	case SVC_SCREENGET:
		result = session->terminal
			? display_program_get(session->terminal, a, b, c)
			: -E_ARGUMENT;
		break;
	case SVC_SCREENEND:
		result = 0;
		terminal_task_ended(session->terminal, current->id);
		break;
	case SVC_RESTART: {
		char name[NAME_MAX + 1];

		if (!(session->privileges & PRIVILEGE_OPERATOR))
			result = -E_ACCESS;
		else if (!space_read_string(&session->space, name, a,
					    sizeof(name), current->key))
			result = -E_ADDRESS;
		else
			result = supervisor_restart(name) ? 0 : -E_NOT_FOUND;
		break;
	}
	case SVC_RANDOM: {
		u8 random[256];
		bool strong;

		result = -E_ARGUMENT;
		if (b > sizeof(random))
			break;
		strong = random_fill(random, b);
		result = !space_write(&session->space, a, random, b,
				      current->key) ? -E_ADDRESS : !strong;
		memset(random, 0, sizeof(random));
		break;
	}
	case SVC_CALL:
		result = service_call(a);
		break;
	case SVC_SERVICE:
	case SVC_RECEIVE:
	case SVC_REPLY:
	case SVC_JOBSTART:
	case SVC_LINKREAD:
	case SVC_LINKWRITE:
	case SVC_ACTFOR:
	case SVC_JOBWATCH:
	case SVC_JOBKILL:
	case SVC_NOTIFY:
	case SVC_PRINT:
	case SVC_OUTPUT:
		result = svc_service(number, a, b, c);
		break;
	case SVC_USERLIST:
		result = current->key < KEY_PROGRAM ? 0 : -E_ACCESS;
		current->user_list = result == 0 && a != 0;
		break;
	case SVC_USER:
		result = space_write(&session->space, a, session->user,
				     sizeof(session->user), current->key)
			? (s64)session->privileges : -E_ADDRESS;
		break;
	default:
		task_abend(0xf00 | (number & 0xff));	/* Fnn: invalid SVC */
	}
	frame->gr[2] = (u64)result;
}

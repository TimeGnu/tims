/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Supervisor calls. Never trust an argument: reach the caller's storage
 * only through space_read() and space_write(), with the caller's key.
 */
#include "console.h"
#include "dataset.h"
#include "storage.h"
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
	char line[TPUT_MAX + 1];

	if (length > TPUT_MAX)
		return -E_ARGUMENT;
	if (!space_read(&current->session->space, line, text, length,
			current->key))
		return -E_ADDRESS;
	line[length] = '\0';
	console_line("%s", line);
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
	default:
		task_abend(0xf00 | (number & 0xff));	/* Fnn: invalid SVC */
	}
	frame->gr[2] = (u64)result;
}

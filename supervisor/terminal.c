/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "terminal.h"
#include "console.h"
#include "storage.h"
#include "task.h"

struct terminal console_terminal;

/* CANCEL, typed while nothing is reading, ends the running programs. */
static bool cancel(struct terminal *terminal, const char *text, size_t length)
{
	static const char word[] = "CANCEL";
	struct task *task;
	size_t i;

	if (terminal->ecb || !terminal->session || !terminal->session->root ||
	    length != sizeof(word) - 1)
		return false;
	for (i = 0; i < length; i++)
		if ((text[i] & ~0x20) != word[i])
			return false;
	task = terminal->session->root->children;
	if (!task)
		return false;
	for (; task; task = task->sibling)
		task_kill(task, ECB_ABENDED | 0x13eU << 12);
	return true;
}

void terminal_input(struct terminal *terminal, const char *text, size_t length)
{
	u64 ecb = terminal->ecb;

	if (cancel(terminal, text, length))
		return;

	if (terminal->waiting == TYPE_AHEAD) {
		console_line("Input lost: nothing is reading it");
		return;
	}
	if (length > TERMINAL_LINE_MAX)
		length = TERMINAL_LINE_MAX;
	terminal->lines[terminal->waiting].length = (u16)length;
	memcpy(terminal->lines[terminal->waiting].text, text, length);
	terminal->waiting++;
	terminal->ecb = 0;
	if (terminal->session && ecb)
		ecb_post(terminal->session, ecb, 0, 0);
}

s64 terminal_get(struct terminal *terminal, u64 buffer, u64 size, u64 ecb)
{
	struct space *space = &current->session->space;
	u32 zero = 0;
	u64 length;
	int i;

	if (terminal->waiting == 0) {
		if (ecb % 4 != 0 ||
		    !space_write(space, ecb, &zero, 4, current->key))
			return -E_ADDRESS;
		terminal->ecb = ecb;
		return -E_WAIT;
	}
	length = terminal->lines[0].length;
	if (!space_write(space, buffer, terminal->lines[0].text,
			 length < size ? length : size, current->key))
		return -E_ADDRESS;
	terminal->waiting--;
	for (i = 0; i < terminal->waiting; i++)
		terminal->lines[i] = terminal->lines[i + 1];
	memset(&terminal->lines[i], 0, sizeof(terminal->lines[i]));
	return (s64)length;
}

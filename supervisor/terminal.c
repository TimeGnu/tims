/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "terminal.h"
#include "console.h"
#include "display.h"
#include "io.h"
#include "storage.h"
#include "task.h"

struct terminal terminals[TERMINALS_MAX];
int terminal_count = 1;

void terminal_init(void)
{
	u32 subchannel;
	u16 device;
	bool valid;
	u8 id[8];

	console_terminal.device = console_device();
	console_terminal.connected = true;
	for (subchannel = FIRST_SUBCHANNEL;
	     subchannel <= LAST_SUBCHANNEL && terminal_count < TERMINALS_MAX &&
	     io_probe(subchannel, &valid, &device); subchannel++) {
		if (!valid || device == console_device() ||
		    !io_identify(subchannel, id) ||
		    id[1] != 0x32 || id[2] != 0x74)
			continue;
		terminals[terminal_count].device = device;
		if (display_init(&terminals[terminal_count], subchannel))
			terminal_count++;
	}
}

bool terminal_cancel(struct terminal *terminal)
{
	struct task *task;

	if (!terminal->session || !terminal->session->root)
		return false;
	task = terminal->session->root->children;
	if (!task)
		return false;
	for (; task; task = task->sibling)
		task_kill(task, ECB_ABENDED | 0x13eU << 12);
	return true;
}

static bool is_cancel(const char *text, size_t length)
{
	static const char word[] = "CANCEL";

	if (length != sizeof(word) - 1)
		return false;
	for (size_t i = 0; i < length; i++)
		if ((text[i] & ~0x20) != word[i])
			return false;
	return true;
}

void terminal_input(struct terminal *terminal, const char *text, size_t length)
{
	u64 ecb = terminal->ecb;

	/* CANCEL, typed while nothing is reading, ends running programs. */
	if (!ecb && is_cancel(text, length) && terminal_cancel(terminal))
		return;
	if (!terminal->session)
		return;
	if (terminal->waiting == TYPE_AHEAD) {
		static const char lost[] = "Input lost: nothing is reading it";

		if (terminal->display)
			display_append(terminal, lost, sizeof(lost) - 1);
		else
			console_line("%s", lost);
		return;
	}
	if (length > TERMINAL_LINE_MAX)
		length = TERMINAL_LINE_MAX;
	terminal->lines[terminal->waiting].length = (u16)length;
	memcpy(terminal->lines[terminal->waiting].text, text, length);
	terminal->waiting++;
	terminal->ecb = 0;
	if (ecb)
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
		if (terminal->display)
			display_wants_input(terminal);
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
	terminal->mode = 0;
	return (s64)length;
}

void terminal_put(struct terminal *terminal, const char *text, size_t length)
{
	char line[121];

	if (terminal->display) {
		display_put(terminal, text, length);
		return;
	}
	if (length > sizeof(line) - 1)
		length = sizeof(line) - 1;
	memcpy(line, text, length);
	line[length] = '\0';
	console_line("%s", line);
}

void terminal_task_ended(struct terminal *terminal, int task)
{
	if (terminal && terminal->display)
		display_task_ended(terminal, task);
}

void terminal_leave(struct terminal *terminal)
{
	terminal->ended = terminal->session;
	terminal->session = NULL;
	terminal->ecb = 0;
	terminal->waiting = 0;
	memset(terminal->lines, 0, sizeof(terminal->lines));
}

void terminal_check(void)
{
	for (int i = 1; i < terminal_count; i++)
		display_check(&terminals[i]);
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * 3270 displays.
 *
 * Normally a display shows lines, like this:
 *     rows 0-20    output, scrolling up
 *     row 21       status: what is going on and what the keys do
 *     rows 22-23   the input area
 * A 3270 sends nothing while the user types, only when a key such as
 * Enter is pressed, and we may write to the rest of the screen meanwhile.
 *
 * A screenful of output waits for the user to press Enter before it can
 * scroll away. Older lines can be looked at with PF7 and PF8.
 *
 * A program may take over the screen and exchange 3270 data directly.
 *
 * All I/O here is asynchronous: at most one channel program at a time,
 * and what else needs doing is noted in flags for when it is finished.
 */
#include "display.h"
#include "console.h"
#include "ebcdic.h"
#include "io.h"
#include "storage.h"
#include "task.h"

#define COLUMNS		80
#define OUTPUT_ROWS	21
#define STATUS_ROW	21
#define INPUT_ROW	22
#define HISTORY		500		/* lines */
#define BUFFER_FRAMES	2
#define PAGE		(OUTPUT_ROWS - 1)

/* Channel commands */
#define CCW_WRITE		0x01
#define CCW_NO_OPERATION	0x03
#define CCW_ERASE_WRITE		0x05
#define CCW_READ_MODIFIED	0x06

/* Orders and write control characters */
#define ORDER_START_FIELD	0x1d
#define ORDER_SET_ADDRESS	0x11
#define ORDER_INSERT_CURSOR	0x13
#define WCC_OUTPUT_ONLY		0xc0
#define WCC_UNLOCK		0xc3	/* and forget what was typed */

/* Field attributes */
#define FIELD_OUTPUT		0x60	/* protected */
#define FIELD_STATUS		0xe8	/* protected, bright */
#define FIELD_INPUT		0x40
#define FIELD_HIDDEN		0x4c

/* Attention keys */
#define AID_NONE	0x60
#define AID_ENTER	0x7d
#define AID_CLEAR	0x6d
#define AID_PA1		0x6c
#define AID_PA2		0x6e
#define AID_PA3		0x6b
#define AID_PF1		0xf1
#define AID_PF3		0xf3
#define AID_PF7		0xf7
#define AID_PF8		0xf8
#define AID_PF12	0x7c

struct display {
	u32 subchannel;
	bool busy;			/* a channel program is running */
	bool read_wanted;
	bool output_changed, input_changed, all_changed;
	bool checking;
	bool hidden;			/* the input area is, right now */
	struct ccw ccw;
	u8 *out, *in;			/* BUFFER_FRAMES each */

	u8 (*history)[COLUMNS];		/* a ring, in EBCDIC */
	u64 written;			/* lines so far */
	u64 seen;			/* lines when a key was last pressed */
	u64 bottom;			/* the line below the last one shown */
	bool holding;			/* a task waits for the user */
	char last[TERMINAL_LINE_MAX];	/* for PF12 */
	size_t last_length;
	bool recall;			/* put it in the input area */

	int program;			/* the task that has the screen */
	bool program_out;		/* its data is waiting in out */
	u8 program_command;
	u64 program_length;
	u64 program_ecb;
	u64 in_length;			/* input that it has not read */
};

static void next_step(struct terminal *t);

/* ---- Building the screen --------------------------------------------- */

static u8 *address(u8 *to, int row, int column)
{
	static const u8 code[65] =
		"\x40\xc1\xc2\xc3\xc4\xc5\xc6\xc7\xc8\xc9\x4a\x4b\x4c\x4d\x4e\x4f"
		"\x50\xd1\xd2\xd3\xd4\xd5\xd6\xd7\xd8\xd9\x5a\x5b\x5c\x5d\x5e\x5f"
		"\x60\x61\xe2\xe3\xe4\xe5\xe6\xe7\xe8\xe9\x6a\x6b\x6c\x6d\x6e\x6f"
		"\xf0\xf1\xf2\xf3\xf4\xf5\xf6\xf7\xf8\xf9\x7a\x7b\x7c\x7d\x7e\x7f";
	int position = row * COLUMNS + column;

	*to++ = ORDER_SET_ADDRESS;
	*to++ = code[position / 64];
	*to++ = code[position % 64];
	return to;
}

static u8 *field(u8 *to, int row, int column, u8 attribute)
{
	to = address(to, row, column);
	*to++ = ORDER_START_FIELD;
	*to++ = attribute;
	return to;
}

static const char *state_text(const struct terminal *t)
{
	const struct display *d = t->display;

	if (d->holding)
		return "MORE     Enter for the next page";
	if (d->bottom < d->written)
		return "SCROLLED PF8 forward, Enter to return";
	if (t->ecb && t->mode & TMODE_HIDDEN)
		return "PASSWORD What you type is not shown";
	if (t->ecb && t->mode & TMODE_COMMAND)
		return "READY    PF1 Help  PF3 Logoff  PF7/PF8 Scroll  "
		       "PF12 Recall";
	if (t->ecb)
		return "INPUT    A program is waiting for a line";
	return "RUNNING  PA1 or CANCEL to stop it";
}

/* Returns the length. Row 23's last column holds the attribute that wraps
 * around to protect the output rows from column 0 on.
 */
static u64 build(struct terminal *t, bool input)
{
	struct display *d = t->display;
	u8 *to = d->out;
	u64 first = d->bottom > OUTPUT_ROWS ? d->bottom - OUTPUT_ROWS : 0;
	u8 status[COLUMNS];
	const char *text = state_text(t);
	size_t length;
	int row;

	*to++ = input ? WCC_UNLOCK : WCC_OUTPUT_ONLY;
	for (row = 0; row < OUTPUT_ROWS; row++) {
		to = address(to, row, 0);
		if (first + (u64)row < d->bottom)
			memcpy(to, d->history[(first + (u64)row) % HISTORY],
			       COLUMNS);
		else
			memset(to, 0x40, COLUMNS);
		to += COLUMNS;
	}
	to = field(to, STATUS_ROW, 0, FIELD_STATUS);
	memset(status, 0x40, sizeof(status));
	utf8_to_ebcdic(status, text, strlen(text));
	if (t->session)
		utf8_to_ebcdic(status + 69, t->session->user,
			       strlen(t->session->user));
	memcpy(to, status, COLUMNS - 1);
	to += COLUMNS - 1;
	if (input) {
		d->hidden = t->ecb && t->mode & TMODE_HIDDEN;
		to = field(to, INPUT_ROW, 0,
			   d->hidden ? FIELD_HIDDEN : FIELD_INPUT);
		length = 0;
		if (d->recall) {
			length = utf8_to_ebcdic(to, d->last, d->last_length);
			to += length;
		}
		*to++ = ORDER_INSERT_CURSOR;
		memset(to, 0, TERMINAL_LINE_MAX - length);
		to += TERMINAL_LINE_MAX - length;
		to = field(to, INPUT_ROW + 1, COLUMNS - 1, FIELD_OUTPUT);
		d->recall = false;
	}
	return (u64)(to - d->out);
}

/* ---- Input ----------------------------------------------------------- */

static void user_acted(struct display *d)
{
	d->seen = d->written;
	d->bottom = d->written;
	d->holding = false;
	d->output_changed = d->input_changed = true;
	task_wake_waiting(d);
}

/* Find the text of the input area in what the terminal sent. */
static size_t typed_text(const struct display *d, u64 length, char *to)
{
	size_t used = 0;

	/* The key, the cursor address, and an address before the text */
	for (u64 i = 6; i < length && used + 1 < TERMINAL_LINE_MAX;
	     i++) {
		if (d->in[i] == ORDER_SET_ADDRESS)
			break;
		if (d->in[i] != 0)
			used += ebcdic_character(to + used, d->in[i]);
	}
	while (used > 0 && to[used - 1] == ' ')
		used--;
	return used;
}

static void scroll(struct display *d, bool back)
{
	u64 oldest = d->written > HISTORY ? d->written - HISTORY : 0;

	if (back)
		d->bottom = d->bottom > oldest + OUTPUT_ROWS + PAGE
			? d->bottom - PAGE : oldest + OUTPUT_ROWS;
	else
		d->bottom += PAGE;
	if (d->bottom > d->written)
		d->bottom = d->written;
	d->output_changed = d->input_changed = true;
}

static void command_key(struct terminal *t, const char *command)
{
	if (!(t->ecb && t->mode & TMODE_COMMAND))
		return;
	display_append(t, command, strlen(command));
	terminal_input(t, command, strlen(command));
	t->display->output_changed = true;
}

static void key_pressed(struct terminal *t, u64 length)
{
	struct display *d = t->display;
	char text[TERMINAL_LINE_MAX];
	bool held = d->holding;
	size_t used;
	u8 key = length ? d->in[0] : AID_NONE;

	if (key == AID_PA1) {
		terminal_cancel(t);
		if (!d->program)
			user_acted(d);
		return;
	}
	if (d->program) {
		u64 ecb = d->program_ecb;

		d->in_length = length;
		d->program_ecb = 0;
		if (ecb && t->session)
			ecb_post(t->session, ecb, 0, 0);
		return;
	}
	if (key == AID_PF7 || key == AID_PF8) {
		scroll(d, key == AID_PF7);
		return;
	}
	user_acted(d);
	switch (key) {
	case AID_ENTER:
		used = typed_text(d, length, text);
		if (used == 0 && (held || !t->ecb))
			break;
		if (!(t->mode & TMODE_HIDDEN)) {
			display_append(t, text, used);
			if (used) {
				memcpy(d->last, text, used);
				d->last_length = used;
			}
			d->seen = d->written - 1;
		}
		terminal_input(t, text, used);
		d->output_changed = true;	/* the status is different now */
		memset(text, 0, sizeof(text));
		memset(d->in, 0, length);
		break;
	case AID_CLEAR:
		d->written = d->seen = d->bottom = 0;
		d->all_changed = true;
		break;
	case AID_PA2:
		d->all_changed = true;
		break;
	case AID_PF1:
		command_key(t, "HELP");
		break;
	case AID_PF3:
		command_key(t, "LOGOFF");
		break;
	case AID_PF12:
		d->recall = true;
		break;
	}
}

/* ---- Channel programs ------------------------------------------------ */

static void connect(struct terminal *t)
{
	t->connected = true;
	t->given_up = false;
	t->display->all_changed = true;
	task_wake(&supervisor_task);
}

static void disconnect(struct terminal *t)
{
	struct display *d = t->display;

	t->connected = false;
	d->read_wanted = d->program_out = false;
	if (t->session && t->session->root)
		task_kill(t->session->root, ECB_ABENDED | 0x222U << 12);
	task_wake_waiting(d);
	task_wake(&supervisor_task);
}

static void finished(void *context, enum io_result result, u16 residual)
{
	struct terminal *t = context;
	struct display *d = t->display;
	bool was_check = d->checking;

	d->busy = d->checking = false;
	if (result != IO_OK) {
		if (t->connected)
			disconnect(t);
		return;
	}
	if (!t->connected)
		connect(t);
	else if (!was_check && d->ccw.command == CCW_READ_MODIFIED)
		key_pressed(t, BUFFER_FRAMES * PAGE_SIZE - residual);
	task_wake_waiting(d);
	next_step(t);
}

static void start(struct terminal *t, u8 command, void *data, u64 length)
{
	struct display *d = t->display;

	d->ccw = (struct ccw) {
		.command = command,
		.flags = CCW_SUPPRESS_LENGTH,
		.count = (u16)length,
		.address = (u32)(u64)data,
	};
	d->busy = true;
	if (io_start(d->subchannel, &d->ccw, finished, t) != IO_OK) {
		d->busy = d->checking = false;
		if (t->connected)
			disconnect(t);
	}
}

/* If the terminal is idle, do the most urgent thing it needs. */
static void next_step(struct terminal *t)
{
	struct display *d = t->display;
	bool input;

	if (d->busy || !t->connected)
		return;
	if (d->read_wanted && !(d->program && d->in_length)) {
		d->read_wanted = false;
		start(t, CCW_READ_MODIFIED, d->in, BUFFER_FRAMES * PAGE_SIZE);
	} else if (d->program) {
		if (d->program_out) {
			d->program_out = false;
			start(t, d->program_command, d->out,
			      d->program_length);
		}
	} else if (d->output_changed || d->input_changed || d->all_changed) {
		u8 command = d->all_changed ? CCW_ERASE_WRITE : CCW_WRITE;

		input = d->all_changed || d->input_changed;
		d->output_changed = d->input_changed = d->all_changed = false;
		start(t, command, d->out, build(t, input));
	}
}

static void attention(void *context, u8 status)
{
	struct terminal *t = context;

	if (!t->connected) {
		connect(t);
	} else if (status & DEVICE_ATTENTION) {
		t->display->read_wanted = true;
	} else if (status & DEVICE_END && !t->display->busy) {
		/* It went away and came back before we noticed. */
		disconnect(t);
		return;
	}
	next_step(t);
}

void display_check(struct terminal *terminal)
{
	struct display *d = terminal->display;

	if (d->busy)
		return;
	d->checking = true;
	start(terminal, CCW_NO_OPERATION, d->out, 1);
}

bool display_init(struct terminal *terminal, u32 subchannel)
{
	u64 at = frames_get((sizeof(struct display) + PAGE_SIZE - 1) /
			    PAGE_SIZE);
	u64 history = frames_get((HISTORY * COLUMNS + PAGE_SIZE - 1) /
				 PAGE_SIZE);
	struct display *d = (struct display *)at;

	if (!at || !history)
		return false;
	d->out = (u8 *)frames_get(BUFFER_FRAMES);
	d->in = (u8 *)frames_get(BUFFER_FRAMES);
	if (!d->out || !d->in)
		return false;
	d->history = (void *)history;
	d->subchannel = subchannel;
	terminal->display = d;
	io_on_attention(subchannel, attention, terminal);
	display_check(terminal);
	return true;
}

/* ---- Lines ----------------------------------------------------------- */

void display_clear(struct terminal *terminal)
{
	struct display *d = terminal->display;

	d->written = d->seen = d->bottom = 0;
	d->last_length = 0;
	d->holding = d->recall = false;
	d->program = 0;
	d->all_changed = true;
	next_step(terminal);
}

void display_append(struct terminal *terminal, const char *text, size_t length)
{
	struct display *d = terminal->display;
	u8 line[256];
	size_t used, at = 0;
	bool at_bottom = d->bottom == d->written;

	if (length > sizeof(line))
		length = sizeof(line);
	used = utf8_to_ebcdic(line, text, length);
	do {
		size_t part = used - at < COLUMNS ? used - at : COLUMNS;
		u8 *to = d->history[d->written++ % HISTORY];

		memset(to, 0x40, COLUMNS);
		memcpy(to, line + at, part);
		at += part;
	} while (at < used);
	if (at_bottom)
		d->bottom = d->written;
	d->output_changed = true;
	next_step(terminal);
}

void display_put(struct terminal *terminal, const char *text, size_t length)
{
	struct display *d = terminal->display;

	while (!d->program && terminal->connected && !current->dying &&
	       d->written - d->seen >= OUTPUT_ROWS) {
		if (!d->holding) {
			d->holding = d->output_changed = true;
			next_step(terminal);
		}
		task_wait_for(d);
	}
	display_append(terminal, text, length);
}

void display_wants_input(struct terminal *terminal)
{
	struct display *d = terminal->display;

	/* Whoever asks for input shows by it that a new page begins. */
	d->output_changed = true;
	if (d->hidden != !!(terminal->mode & TMODE_HIDDEN))
		d->input_changed = true;
	next_step(terminal);
}

/* ---- Full screen ----------------------------------------------------- */

s64 display_program_put(struct terminal *terminal, u64 data, u64 length,
			bool erase)
{
	struct display *d = terminal->display;

	if (!d || length == 0 || length > SCREEN_DATA_MAX)
		return -E_ARGUMENT;
	if (d->program && d->program != current->id)
		return -E_BUSY;
	d->program = current->id;
	while ((d->busy || d->program_out) && terminal->connected &&
	       !current->dying)
		task_wait_for(d);
	if (!terminal->connected || current->dying)
		return -E_IO;
	if (!space_read(&current->session->space, d->out, data, length,
			current->key))
		return -E_ADDRESS;
	d->program_command = erase ? CCW_ERASE_WRITE : CCW_WRITE;
	d->program_length = length;
	d->program_out = true;
	next_step(terminal);
	return 0;
}

s64 display_program_get(struct terminal *terminal, u64 buffer, u64 size,
			u64 ecb)
{
	struct display *d = terminal->display;
	struct space *space = &current->session->space;
	u32 zero = 0;
	u64 length;

	if (!d || d->program != current->id)
		return -E_ARGUMENT;
	length = d->in_length;
	if (length == 0) {
		if (ecb % 4 != 0 ||
		    !space_write(space, ecb, &zero, 4, current->key))
			return -E_ADDRESS;
		d->program_ecb = ecb;
		return -E_WAIT;
	}
	if (!space_write(space, buffer, d->in, length < size ? length : size,
			 current->key))
		return -E_ADDRESS;
	d->in_length = 0;
	next_step(terminal);
	return (s64)length;
}

void display_task_ended(struct terminal *terminal, int task)
{
	struct display *d = terminal->display;

	if (!d->program || d->program != task)
		return;
	d->program = 0;
	d->program_out = false;
	d->program_ecb = 0;
	d->in_length = 0;
	d->seen = d->written;
	d->all_changed = true;
	next_step(terminal);
}

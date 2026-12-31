/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Full-screen programs on a 3270 of 24 rows by 80 columns.
 *
 * A screen is made of fields. The position before each field's text holds
 * its attribute and looks blank. The terminal sends nothing until a key
 * such as Enter or a function key is pressed, and then sends every field
 * that has changed.
 */
#ifndef TIMS_SCREEN_H
#define TIMS_SCREEN_H

#include <tims/tims.h>

#define ROWS		24
#define COLUMNS		80
#define SCREEN_SIZE	8000

#define FIELD_TEXT	0x60		/* cannot be typed in */
#define FIELD_BRIGHT	0xe8
#define FIELD_INPUT	0x40
#define FIELD_INPUT_BRIGHT 0xc8

enum key {
	KEY_NONE, KEY_ENTER, KEY_CLEAR, KEY_PA1, KEY_PA2, KEY_PA3,
	KEY_PF1 = 101, KEY_PF24 = 124
};
#define KEY_PF(n)	(KEY_PF1 + (n) - 1)

struct screen {
	bool update;
	size_t length;
	uint8_t data[SCREEN_SIZE];
};

struct screen_input {
	bool latin;			/* set it to get Latin-1, not ASCII */
	enum key key;
	int row, column;		/* of the cursor */
	size_t length, at;
	uint8_t data[SCREEN_SIZE];
};

/* Build a screen: begin, add fields and text, and show it. */
void screen_begin(struct screen *s);

/*
 * Or change only part of what is shown. Fields that are not rewritten keep
 * what the user has typed, and the cursor stays. Unlock the keyboard only
 * in answer to a key.
 */
void screen_update(struct screen *s, bool unlock, bool alarm);

/* Start a field whose attribute is at a position; text goes after it. */
void screen_field(struct screen *s, int row, int column, int attribute);

/*
 * Add text, then blanks and nulls up to width. A user can insert only
 * where there are nulls, but nulls in front of text are not sent. The
 * text is ASCII or Latin-1, one byte for each position.
 */
void screen_text(struct screen *s, const char *text, size_t length,
		 size_t blanks, size_t width);
void screen_cursor(struct screen *s, int row, int column);
long screen_show(struct screen *s);

/* Wait for a key. */
long screen_read(struct screen_input *in);

/* Take a key if there is one, or -E_WAIT: the ECB is posted when it comes. */
long screen_poll(struct screen_input *in, ecb_t *ecb);

/*
 * The next changed field: where its text starts, and the text. False
 * after the last one.
 */
bool screen_next(struct screen_input *in, int *row, int *column, char *text,
		 size_t size);

/* Go back to writing line by line. */
void screen_end(void);

/* Can the terminal show it? Everything that is not is shown as "?". */
bool screen_can_show(const char *text, size_t length);

#endif

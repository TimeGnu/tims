/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include <tims/screen.h>

#define SET_ADDRESS	0x11
#define START_FIELD	0x1d
#define INSERT_CURSOR	0x13
/* What a write does besides: nothing, or some of these */
#define CONTROL		0x40
#define FORGET_CHANGES	0x01		/* no field counts as changed */
#define UNLOCK		0x02		/* the keyboard */
#define ALARM		0x04

/* Printable ASCII, from space to tilde, in code page 1047 */
static const uint8_t ascii_to_ebcdic[96] =
	"\x40\x5a\x7f\x7b\x5b\x6c\x50\x7d\x4d\x5d\x5c\x4e\x6b\x60\x4b\x61"
	"\xf0\xf1\xf2\xf3\xf4\xf5\xf6\xf7\xf8\xf9\x7a\x5e\x4c\x7e\x6e\x6f"
	"\x7c\xc1\xc2\xc3\xc4\xc5\xc6\xc7\xc8\xc9\xd1\xd2\xd3\xd4\xd5\xd6"
	"\xd7\xd8\xd9\xe2\xe3\xe4\xe5\xe6\xe7\xe8\xe9\xad\xe0\xbd\x5f\x6d"
	"\x79\x81\x82\x83\x84\x85\x86\x87\x88\x89\x91\x92\x93\x94\x95\x96"
	"\x97\x98\x99\xa2\xa3\xa4\xa5\xa6\xa7\xa8\xa9\xc0\x4f\xd0\xa1";

/* The rest of Latin-1, from 0xa0 */
static const uint8_t latin_to_ebcdic[97] =
	"\x41\xaa\x4a\xb1\x9f\xb2\x6a\xb5\xbb\xb4\x9a\x8a\xb0\xca\xaf\xbc"
	"\x90\x8f\xea\xfa\xbe\xa0\xb6\xb3\x9d\xda\x9b\x8b\xb7\xb8\xb9\xab"
	"\x64\x65\x62\x66\x63\x67\x9e\x68\x74\x71\x72\x73\x78\x75\x76\x77"
	"\xac\x69\xed\xee\xeb\xef\xec\xbf\x80\xfd\xfe\xfb\xfc\xba\xae\x59"
	"\x44\x45\x42\x46\x43\x47\x9c\x48\x54\x51\x52\x53\x58\x55\x56\x57"
	"\x8c\x49\xcd\xce\xcb\xcf\xcc\xe1\x70\xdd\xde\xdb\xdc\x8d\x8e\xdf";

/* How the terminal writes a number from 0 to 63 in an address */
static const uint8_t address_code[65] =
	"\x40\xc1\xc2\xc3\xc4\xc5\xc6\xc7\xc8\xc9\x4a\x4b\x4c\x4d\x4e\x4f"
	"\x50\xd1\xd2\xd3\xd4\xd5\xd6\xd7\xd8\xd9\x5a\x5b\x5c\x5d\x5e\x5f"
	"\x60\x61\xe2\xe3\xe4\xe5\xe6\xe7\xe8\xe9\x6a\x6b\x6c\x6d\x6e\x6f"
	"\xf0\xf1\xf2\xf3\xf4\xf5\xf6\xf7\xf8\xf9\x7a\x7b\x7c\x7d\x7e\x7f";

static void put(struct screen *s, uint8_t byte)
{
	if (s->length < sizeof(s->data))
		s->data[s->length++] = byte;
}

static void put_address(struct screen *s, int row, int column)
{
	int position = (row * COLUMNS + column) % (ROWS * COLUMNS);

	put(s, SET_ADDRESS);
	put(s, address_code[position / 64]);
	put(s, address_code[position % 64]);
}

static int get_address(const uint8_t *from)
{
	/* Only the last six bits count, except in 14-bit addresses. */
	if (!(from[0] & 0xc0))
		return (from[0] << 8 | from[1]) % (ROWS * COLUMNS);
	return ((from[0] & 0x3f) << 6 | (from[1] & 0x3f)) % (ROWS * COLUMNS);
}

static char to_character(uint8_t c, bool latin)
{
	for (int i = 0; i < 95; i++)
		if (ascii_to_ebcdic[i] == c)
			return (char)(' ' + i);
	for (int i = 0; i < 96 && latin; i++)
		if (latin_to_ebcdic[i] == c)
			return (char)(0xa0 + i);
	return ' ';
}

void screen_begin(struct screen *s)
{
	s->length = 0;
	s->update = false;
	put(s, CONTROL | UNLOCK | FORGET_CHANGES);
}

void screen_update(struct screen *s, bool unlock, bool alarm)
{
	s->length = 0;
	s->update = true;
	put(s, (uint8_t)(CONTROL | (unlock ? UNLOCK : 0) |
			 (alarm ? ALARM : 0)));
}

void screen_field(struct screen *s, int row, int column, int attribute)
{
	put_address(s, row, column);
	put(s, START_FIELD);
	put(s, (uint8_t)attribute);
}

bool screen_can_show(const char *text, size_t length)
{
	for (size_t i = 0; i < length; i++)
		if (text[i] < ' ' || text[i] > '~')
			return false;
	return true;
}

void screen_text(struct screen *s, const char *text, size_t length,
		 size_t blanks, size_t width)
{
	for (size_t i = 0; i < width; i++) {
		uint8_t c = i < length ? (uint8_t)text[i] : 0;

		if (i >= length)
			put(s, i < length + blanks ? 0x40 : 0);
		else if (c >= ' ' && c <= '~')
			put(s, ascii_to_ebcdic[c - ' ']);
		else
			put(s, c >= 0xa0 ? latin_to_ebcdic[c - 0xa0] : 0x6f);
	}
}

void screen_cursor(struct screen *s, int row, int column)
{
	put_address(s, row, column);
	put(s, INSERT_CURSOR);
}

long screen_show(struct screen *s)
{
	return SVC(SVC_SCREENPUT, s->data, s->length, !s->update);
}

void screen_end(void)
{
	SVC(SVC_SCREENEND, 0, 0, 0);
}

static enum key which_key(uint8_t aid)
{
	static const uint8_t keys[24] =
		"\xf1\xf2\xf3\xf4\xf5\xf6\xf7\xf8\xf9\x7a\x7b\x7c"
		"\xc1\xc2\xc3\xc4\xc5\xc6\xc7\xc8\xc9\x4a\x4b\x4c";

	for (int i = 0; i < 24; i++)
		if (keys[i] == aid)
			return (enum key)KEY_PF(i + 1);
	switch (aid) {
	case 0x7d: return KEY_ENTER;
	case 0x6d: return KEY_CLEAR;
	case 0x6c: return KEY_PA1;
	case 0x6e: return KEY_PA2;
	case 0x6b: return KEY_PA3;
	default: return KEY_NONE;
	}
}

long screen_poll(struct screen_input *in, ecb_t *ecb)
{
	long length = SVC(SVC_SCREENGET, in->data, sizeof(in->data), ecb);

	if (length < 0)
		return length;
	in->length = (size_t)length;
	in->key = length > 0 ? which_key(in->data[0]) : KEY_NONE;
	in->row = in->column = 0;
	if (length >= 3) {
		int position = get_address(in->data + 1);

		in->row = position / COLUMNS;
		in->column = position % COLUMNS;
	}
	in->at = 3;
	return 0;
}

long screen_read(struct screen_input *in)
{
	ecb_t ecb = 0;
	long result;

	while ((result = screen_poll(in, &ecb)) == -E_WAIT)
		wait_for(&ecb);
	return result;
}

bool screen_next(struct screen_input *in, int *row, int *column, char *text,
		 size_t size)
{
	size_t length = 0;
	int position;

	while (in->at < in->length && in->data[in->at] != SET_ADDRESS)
		in->at++;
	if (in->at + 3 > in->length)
		return false;
	position = get_address(in->data + in->at + 1);
	*row = position / COLUMNS;
	*column = position % COLUMNS;
	for (in->at += 3; in->at < in->length &&
			  in->data[in->at] != SET_ADDRESS; in->at++)
		if (in->data[in->at] && length + 1 < size)
			text[length++] = to_character(in->data[in->at],
							in->latin);
	text[length] = '\0';
	return true;
}

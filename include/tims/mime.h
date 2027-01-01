/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Internet messages: RFC 5322, and MIME in RFC 2045, 2046 and 2047.
 *
 * Text in datasets and messages is UTF-8. Terminals show Latin-1, with
 * one byte for each position.
 */
#ifndef TIMS_MIME_H
#define TIMS_MIME_H

#include <tims/tims.h>

/* ---- Characters ------------------------------------------------------- */

bool utf8_valid(const char *text, size_t length);

/*
 * What is not in Latin-1 becomes something similar or "?", and control
 * characters are left out. Returns the length; adds a zero.
 */
size_t latin_from_utf8(char *to, size_t size, const char *from);
size_t utf8_from_latin(char *to, size_t size, const char *from);

/* ---- Addresses -------------------------------------------------------- */

#define ADDRESS_SIZE	257		/* a path of 256 has <> around it */

struct address {
	char name[128];			/* as it stands; may be empty */
	char address[ADDRESS_SIZE];	/* without comments and blanks */
	char words[512];		/* if there was no <>: the text */
};

/*
 * Take the next address from a header such as To. Names of groups are
 * skipped, and their members taken. False at the end.
 */
bool address_next(const char **list, struct address *a);

/* Is it local@domain, as SMTP wants it, with a complete domain? */
bool address_valid(const char *address);

/* ---- Headers ---------------------------------------------------------- */

/* Decode what RFC 2047 encodes, to Latin-1. */
size_t header_decode(char *to, size_t size, const char *from);

/*
 * Write a header as lines of at most 78 characters, folded and encoded as
 * necessary. The text is UTF-8. Lines are put one after another with a
 * newline after each. Returns the length.
 */
size_t header_encode(char *to, size_t size, const char *name,
		     const char *text);

/* The same for what must not be encoded, such as addresses */
size_t header_fold(char *to, size_t size, const char *name, const char *text);

/* A name for use in front of <address>, quoted or encoded if need be */
size_t phrase_encode(char *to, size_t size, const char *name);

/* ---- Text ------------------------------------------------------------- */

/*
 * Write a line as quoted-printable lines of at most 76 characters, with a
 * newline after each. Needs 3 1/2 times its length, and 8 more.
 */
size_t quoted_printable(char *to, const char *line, size_t length);

/* ---- Parts ------------------------------------------------------------ */

#define PARTS_MAX	64

enum encoding { ENCODING_NONE, ENCODING_QP, ENCODING_BASE64, ENCODING_UNKNOWN };

struct part {
	const char *data;		/* still encoded */
	size_t length;
	enum encoding encoding;
	char type[64];			/* "text/plain", in small letters */
	char charset[32];
	char name[80];			/* of a file, in Latin-1 */
	bool attachment;
};

/*
 * The message has lines that end with "\n". Finds the parts that are to be
 * shown or saved, and of alternatives only the one that suits us best.
 */
int message_parts(const char *message, size_t length, struct part *parts);

/* Find a header, unfolded. False if it is not there. */
bool message_header(const char *message, size_t length, const char *name,
		    char *to, size_t size);

/* Undo the encoding. Never longer than it was. Returns the length. */
size_t part_decode(const struct part *p, char *to);

/*
 * Turn decoded text into Latin-1, with lines that end with "\n". It may get
 * up to four times as long, and one more.
 */
size_t part_text(const struct part *p, char *text, size_t length);

#endif

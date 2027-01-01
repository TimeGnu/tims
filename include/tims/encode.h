/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* MD5 (RFC 1321), HMAC-MD5 (RFC 2104) and Base64 (RFC 2045) */
#ifndef TIMS_ENCODE_H
#define TIMS_ENCODE_H

#include <tims/tims.h>

#define MD5_SIZE	16
#define MD5_TEXT	33		/* in hexadecimal, with a zero */

/*
 * MD5 is broken as a signature. It is here only because the ways to
 * prove a password to a mail server without sending it are made of it.
 */
struct md5 {
	uint32_t state[4];
	uint64_t length;
	uint8_t block[64];
};

void md5_begin(struct md5 *m);
void md5_add(struct md5 *m, const void *data, size_t length);
void md5_end(struct md5 *m, uint8_t digest[MD5_SIZE]);

void hmac_md5(const void *key, size_t key_length, const void *data,
	      size_t length, uint8_t digest[MD5_SIZE]);

/* In small letters, as the protocols want it */
void md5_text(const uint8_t digest[MD5_SIZE], char to[MD5_TEXT]);

/* The result has a zero after it: size is at least (n + 2) / 3 * 4 + 1. */
size_t base64_encode(char *to, const void *from, size_t length);

/*
 * Skip what is not in the alphabet, and stop at "=". The result is never
 * longer than three quarters of the text, and may replace it.
 */
size_t base64_decode(void *to, const char *from, size_t length);

#endif

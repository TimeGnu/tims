/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include <tims/encode.h>

/* ---- MD5 --------------------------------------------------------------- */

static uint32_t rotate(uint32_t x, int n)
{
	return x << n | x >> (32 - n);
}

static uint32_t little_endian(const uint8_t *p)
{
	return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 |
	       (uint32_t)p[1] << 8 | p[0];
}

static void take_block(struct md5 *m)
{
	static const uint8_t shift[4][4] = {
		{ 7, 12, 17, 22 }, { 5, 9, 14, 20 },
		{ 4, 11, 16, 23 }, { 6, 10, 15, 21 },
	};
	/* The integer part of 2^32 times abs(sin(i + 1)) */
	static const uint32_t sine[64] = {
		0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee,
		0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
		0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
		0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
		0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa,
		0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
		0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed,
		0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
		0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
		0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
		0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05,
		0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
		0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039,
		0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
		0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
		0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
	};
	uint32_t a = m->state[0], b = m->state[1];
	uint32_t c = m->state[2], d = m->state[3];

	for (int i = 0; i < 64; i++) {
		uint32_t f, next;
		int word;

		if (i < 16) {
			f = (b & c) | (~b & d);
			word = i;
		} else if (i < 32) {
			f = (d & b) | (~d & c);
			word = (5 * i + 1) % 16;
		} else if (i < 48) {
			f = b ^ c ^ d;
			word = (3 * i + 5) % 16;
		} else {
			f = c ^ (b | ~d);
			word = 7 * i % 16;
		}
		next = b + rotate(a + f + sine[i] +
				  little_endian(m->block + 4 * word),
				  shift[i / 16][i % 4]);
		a = d;
		d = c;
		c = b;
		b = next;
	}
	m->state[0] += a;
	m->state[1] += b;
	m->state[2] += c;
	m->state[3] += d;
}

void md5_begin(struct md5 *m)
{
	m->state[0] = 0x67452301;
	m->state[1] = 0xefcdab89;
	m->state[2] = 0x98badcfe;
	m->state[3] = 0x10325476;
	m->length = 0;
}

void md5_add(struct md5 *m, const void *data, size_t length)
{
	const uint8_t *from = data;

	while (length > 0) {
		size_t at = m->length % 64, part = 64 - at;

		if (part > length)
			part = length;
		memcpy(m->block + at, from, part);
		m->length += part;
		from += part;
		length -= part;
		if (m->length % 64 == 0)
			take_block(m);
	}
}

void md5_end(struct md5 *m, uint8_t digest[MD5_SIZE])
{
	uint64_t bits = m->length * 8;
	uint8_t count[8], one = 0x80, zero = 0;

	md5_add(m, &one, 1);
	while (m->length % 64 != 56)
		md5_add(m, &zero, 1);
	for (int i = 0; i < 8; i++)
		count[i] = (uint8_t)(bits >> 8 * i);
	md5_add(m, count, 8);
	for (int i = 0; i < MD5_SIZE; i++)
		digest[i] = (uint8_t)(m->state[i / 4] >> 8 * (i % 4));
	memset(m, 0, sizeof(*m));
}

void hmac_md5(const void *key, size_t key_length, const void *data,
	      size_t length, uint8_t digest[MD5_SIZE])
{
	uint8_t pad[64] = { 0 };
	struct md5 m;

	if (key_length > sizeof(pad)) {
		md5_begin(&m);
		md5_add(&m, key, key_length);
		md5_end(&m, pad);
	} else {
		memcpy(pad, key, key_length);
	}
	for (size_t i = 0; i < sizeof(pad); i++)
		pad[i] ^= 0x36;
	md5_begin(&m);
	md5_add(&m, pad, sizeof(pad));
	md5_add(&m, data, length);
	md5_end(&m, digest);
	for (size_t i = 0; i < sizeof(pad); i++)
		pad[i] ^= 0x36 ^ 0x5c;
	md5_begin(&m);
	md5_add(&m, pad, sizeof(pad));
	md5_add(&m, digest, MD5_SIZE);
	md5_end(&m, digest);
	memset(pad, 0, sizeof(pad));
}

void md5_text(const uint8_t digest[MD5_SIZE], char to[MD5_TEXT])
{
	static const char digits[] = "0123456789abcdef";

	for (int i = 0; i < MD5_SIZE; i++) {
		to[2 * i] = digits[digest[i] >> 4];
		to[2 * i + 1] = digits[digest[i] & 15];
	}
	to[2 * MD5_SIZE] = '\0';
}

/* ---- Base64 ------------------------------------------------------------ */

static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
			       "abcdefghijklmnopqrstuvwxyz0123456789+/";

size_t base64_encode(char *to, const void *from, size_t length)
{
	const uint8_t *p = from;
	char *start = to;

	for (; length > 0; p += 3) {
		size_t n = length < 3 ? length : 3;
		uint32_t bits = (uint32_t)p[0] << 16 |
				(n > 1 ? (uint32_t)p[1] << 8 : 0) |
				(n > 2 ? p[2] : 0);

		*to++ = alphabet[bits >> 18];
		*to++ = alphabet[bits >> 12 & 63];
		*to++ = n > 1 ? alphabet[bits >> 6 & 63] : '=';
		*to++ = n > 2 ? alphabet[bits & 63] : '=';
		length -= n;
	}
	*to = '\0';
	return (size_t)(to - start);
}

static int value_of(char c)
{
	if (c >= 'A' && c <= 'Z')
		return c - 'A';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;
	if (c >= '0' && c <= '9')
		return c - '0' + 52;
	return c == '+' ? 62 : c == '/' ? 63 : -1;
}

size_t base64_decode(void *to, const char *from, size_t length)
{
	uint8_t *out = to;
	uint32_t bits = 0;
	int have = 0;

	for (; length > 0 && *from != '='; from++, length--) {
		int value = value_of(*from);

		if (value < 0)
			continue;
		bits = bits << 6 | (uint32_t)value;
		have += 6;
		if (have >= 8) {
			have -= 8;
			*out++ = (uint8_t)(bits >> have);
		}
	}
	return (size_t)(out - (uint8_t *)to);
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * scrypt (RFC 7914), and the SHA-256, HMAC and PBKDF2 it is made of.
 * It is meant to be slow and to need a lot of storage, so that guessing
 * passwords from a stolen hash is expensive.
 */
#include <tims/tims.h>

#define R		8
#define BLOCK_WORDS	(32 * R)
#define BLOCK_BYTES	(128 * R)

struct sha256 {
	uint32_t state[8];
	uint8_t block[64];
	unsigned long length;
};

static const uint32_t k[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
	0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
	0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
	0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
	0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
	0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
	0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
	0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
	0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

static uint32_t rotate(uint32_t x, int left)
{
	return x << left | x >> (32 - left);
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	       (uint32_t)p[2] << 8 | p[3];
}

static void put32(uint8_t *p, uint32_t x)
{
	p[0] = (uint8_t)(x >> 24);
	p[1] = (uint8_t)(x >> 16);
	p[2] = (uint8_t)(x >> 8);
	p[3] = (uint8_t)x;
}

static void sha256_block(struct sha256 *s)
{
	uint32_t w[64], v[8], t1, t2;
	int i;

	for (i = 0; i < 16; i++)
		w[i] = get32(s->block + 4 * i);
	for (; i < 64; i++)
		w[i] = w[i - 16] + w[i - 7] +
		       (rotate(w[i - 15], 25) ^ rotate(w[i - 15], 14) ^
			w[i - 15] >> 3) +
		       (rotate(w[i - 2], 15) ^ rotate(w[i - 2], 13) ^
			w[i - 2] >> 10);
	for (i = 0; i < 8; i++)
		v[i] = s->state[i];
	for (i = 0; i < 64; i++) {
		t1 = v[7] + (rotate(v[4], 26) ^ rotate(v[4], 21) ^
			     rotate(v[4], 7)) +
		     ((v[4] & v[5]) ^ (~v[4] & v[6])) + k[i] + w[i];
		t2 = (rotate(v[0], 30) ^ rotate(v[0], 19) ^
		      rotate(v[0], 10)) +
		     ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
		v[7] = v[6];
		v[6] = v[5];
		v[5] = v[4];
		v[4] = v[3] + t1;
		v[3] = v[2];
		v[2] = v[1];
		v[1] = v[0];
		v[0] = t1 + t2;
	}
	for (i = 0; i < 8; i++)
		s->state[i] += v[i];
}

static void sha256_start(struct sha256 *s)
{
	static const uint32_t initial[8] = {
		0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
		0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
	};

	for (int i = 0; i < 8; i++)
		s->state[i] = initial[i];
	s->length = 0;
}

static void sha256_add(struct sha256 *s, const uint8_t *data, size_t length)
{
	while (length-- > 0) {
		s->block[s->length++ % 64] = *data++;
		if (s->length % 64 == 0)
			sha256_block(s);
	}
}

static void sha256_end(struct sha256 *s, uint8_t hash[32])
{
	static const uint8_t end = 0x80, zero = 0;
	unsigned long bits = s->length * 8;
	uint8_t length[8];

	sha256_add(s, &end, 1);
	while (s->length % 64 != 56)
		sha256_add(s, &zero, 1);
	put32(length, (uint32_t)(bits >> 32));
	put32(length + 4, (uint32_t)bits);
	sha256_add(s, length, 8);
	for (int i = 0; i < 8; i++)
		put32(hash + 4 * i, s->state[i]);
}

static void hmac_start(struct sha256 *s, const uint8_t key[64], uint8_t pad)
{
	uint8_t block[64];

	for (int i = 0; i < 64; i++)
		block[i] = key[i] ^ pad;
	sha256_start(s);
	sha256_add(s, block, 64);
}

/* PBKDF2 with a single iteration, which is all that scrypt needs */
static void pbkdf2(const char *password, size_t password_length,
		   const uint8_t *salt, size_t salt_length,
		   uint8_t *to, size_t length)
{
	uint8_t key[64] = { 0 }, hash[32], number[4];
	struct sha256 s;
	uint32_t i;

	if (password_length > 64) {
		sha256_start(&s);
		sha256_add(&s, (const uint8_t *)password, password_length);
		sha256_end(&s, key);
	} else {
		memcpy(key, password, password_length);
	}
	for (i = 1; length > 0; i++) {
		size_t part = length < 32 ? length : 32;

		hmac_start(&s, key, 0x36);
		sha256_add(&s, salt, salt_length);
		put32(number, i);
		sha256_add(&s, number, 4);
		sha256_end(&s, hash);
		hmac_start(&s, key, 0x5c);
		sha256_add(&s, hash, 32);
		sha256_end(&s, hash);
		memcpy(to, hash, part);
		to += part;
		length -= part;
	}
}

static void salsa20_8(uint32_t b[16])
{
	uint32_t x[16];
	int i;

	for (i = 0; i < 16; i++)
		x[i] = b[i];
#define QUARTER(a, b, c, d)			\
	x[b] ^= rotate(x[a] + x[d], 7);		\
	x[c] ^= rotate(x[b] + x[a], 9);		\
	x[d] ^= rotate(x[c] + x[b], 13);	\
	x[a] ^= rotate(x[d] + x[c], 18)
	for (i = 0; i < 4; i++) {
		QUARTER(0, 4, 8, 12);
		QUARTER(5, 9, 13, 1);
		QUARTER(10, 14, 2, 6);
		QUARTER(15, 3, 7, 11);
		QUARTER(0, 1, 2, 3);
		QUARTER(5, 6, 7, 4);
		QUARTER(10, 11, 8, 9);
		QUARTER(15, 12, 13, 14);
	}
	for (i = 0; i < 16; i++)
		b[i] += x[i];
}

/* Mix b, leaving the result in b; y is scratch. */
static void block_mix(uint32_t *b, uint32_t *y)
{
	uint32_t x[16];
	int i, j;

	for (j = 0; j < 16; j++)
		x[j] = b[(2 * R - 1) * 16 + j];
	for (i = 0; i < 2 * R; i++) {
		for (j = 0; j < 16; j++)
			x[j] ^= b[i * 16 + j];
		salsa20_8(x);
		for (j = 0; j < 16; j++)
			y[(i / 2 + i % 2 * R) * 16 + j] = x[j];
	}
	for (i = 0; i < BLOCK_WORDS; i++)
		b[i] = y[i];
}

/* scrypt works on little-endian words; we are big-endian. */
static void swap_words(uint32_t *to, const uint8_t *from)
{
	for (int i = 0; i < BLOCK_WORDS; i++)
		to[i] = __builtin_bswap32(get32(from + 4 * i));
}

bool scrypt(const char *password, size_t password_length,
	    const uint8_t *salt, size_t salt_length, unsigned long n,
	    uint8_t hash[32])
{
	uint8_t bytes[BLOCK_BYTES];
	uint32_t x[BLOCK_WORDS], y[BLOCK_WORDS];
	uint32_t *v = getmain(n * BLOCK_BYTES);
	unsigned long i, j;
	int w;

	if (!v)
		return false;
	pbkdf2(password, password_length, salt, salt_length, bytes,
	       sizeof(bytes));
	swap_words(x, bytes);
	for (i = 0; i < n; i++) {
		for (w = 0; w < BLOCK_WORDS; w++)
			v[i * BLOCK_WORDS + (unsigned long)w] = x[w];
		block_mix(x, y);
	}
	for (i = 0; i < n; i++) {
		j = x[(2 * R - 1) * 16] & (n - 1);
		for (w = 0; w < BLOCK_WORDS; w++)
			x[w] ^= v[j * BLOCK_WORDS + (unsigned long)w];
		block_mix(x, y);
	}
	for (w = 0; w < BLOCK_WORDS; w++)
		put32(bytes + 4 * w, __builtin_bswap32(x[w]));
	pbkdf2(password, password_length, bytes, sizeof(bytes), hash, 32);
	freemain(v);
	return true;
}

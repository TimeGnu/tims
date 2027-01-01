/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Lets tests/mime.py call lib/mime.c and lib/encode.c on the host: it takes
 * requests of a letter, a length of 4 bytes and data, and answers with a
 * length and data.
 */
#include <tims/encode.h>
#include <tims/mime.h>

static void answer(const void *data, size_t length)
{
	uint32_t n = (uint32_t)length;

	fwrite(&n, 4, 1, stdout);
	fwrite(data, 1, length, stdout);
	fflush(stdout);
}

/* Everything that is to be read, as MAIL does it */
static void show(const char *message, size_t length)
{
	struct part *parts = malloc(PARTS_MAX * sizeof(*parts));
	char *all = malloc(1), line[300];
	size_t used = 0;
	int count = message_parts(message, length, parts);

	for (int i = 0; i < count; i++) {
		const struct part *p = &parts[i];
		char *text = malloc(4 * p->length + 1);
		size_t n = part_decode(p, text);
		int head;

		if (!p->attachment && strncmp(p->type, "text/", 5) == 0)
			n = part_text(p, text, n);
		head = snprintf(line, sizeof(line), "{%s|%s|%d|%zu}", p->type,
				p->name, p->attachment, n);
		all = realloc(all, used + (size_t)head + n);
		memcpy(all + used, line, (size_t)head);
		memcpy(all + used + head, text, n);
		used += (size_t)head + n;
		free(text);
	}
	answer(all, used);
	free(all);
	free(parts);
}

int main(void)
{
	static char out[300000];
	uint8_t digest[MD5_SIZE];
	char md5[MD5_TEXT];
	uint32_t n;
	int what;

	while ((what = getchar()) != EOF && fread(&n, 4, 1, stdin) == 1) {
		char *data = malloc(n + 1UL);	/* exact, to catch errors */
		const char *list = data;
		struct address a;
		struct md5 m;
		size_t used = 0;

		if (fread(data, 1, n, stdin) != n)
			return 1;
		data[n] = '\0';
		switch (what) {
		case 'd':
			answer(out, header_decode(out, 1000, data));
			break;
		case 'e':
			answer(out, header_encode(out, 20000, "Subject",
						  data));
			break;
		case 'f':
			answer(out, header_fold(out, 20000, "To", data));
			break;
		case 'p':
			answer(out, phrase_encode(out, 1000, data));
			break;
		case 'q':
			answer(out, quoted_printable(out, data, n));
			break;
		case 'a':
			while (used < 200000 && address_next(&list, &a))
				used += format(out + used, 2000, "%s|%s|%s|%d\n",
					       a.name, a.address, a.words,
					       address_valid(a.address));
			answer(out, used);
			break;
		case 's':
			show(data, n);
			break;
		case 'm':
			md5_begin(&m);
			md5_add(&m, data, n / 3);	/* in two pieces */
			md5_add(&m, data + n / 3, n - n / 3);
			md5_end(&m, digest);
			md5_text(digest, md5);
			answer(md5, 32);
			break;
		case 'h':			/* key, zero, text */
			used = strlen(data);
			hmac_md5(data, used, data + used + 1, n - used - 1,
				 digest);
			md5_text(digest, md5);
			answer(md5, 32);
			break;
		case 'b':
			answer(out, base64_encode(out, data, n));
			break;
		case 'B':
			answer(out, base64_decode(out, data, n));
			break;
		}
		free(data);
	}
	return 0;
}

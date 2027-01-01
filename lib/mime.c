/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include <tims/encode.h>
#include <tims/mime.h>

#define DEPTH_MAX	8		/* of parts in parts */
#define BOUNDARY_MAX	70

static bool is_blank(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static char lower(char c)
{
	return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

/* Does text, at most n long, begin with a word in any case? */
static bool begins(const char *text, size_t n, const char *with)
{
	for (; *with; text++, with++, n--)
		if (n == 0 || lower(*text) != lower(*with))
			return false;
	return true;
}

static void append(char *to, size_t size, size_t *used, char c)
{
	if (*used + 1 < size)
		to[(*used)++] = c;
}

/* ---- Characters ------------------------------------------------------- */

/* Decode one character. Returns its length, or 0 if it is not UTF-8. */
static int utf8_character(const char *text, size_t length, unsigned int *code)
{
	unsigned char c = (unsigned char)text[0];
	int more = c < 0x80 ? 0 : c < 0xc2 ? -1 : c < 0xe0 ? 1 :
		   c < 0xf0 ? 2 : c < 0xf5 ? 3 : -1;

	if (more < 0 || (size_t)more >= length)
		return 0;
	*code = more ? c & (0x3fU >> more) : c;
	for (int i = 1; i <= more; i++) {
		if ((text[i] & 0xc0) != 0x80)
			return 0;
		*code = *code << 6 | (text[i] & 0x3f);
	}
	/* Not longer than necessary, not half of a pair, not too large */
	if ((more == 2 && *code < 0x800) || (more == 3 && *code < 0x10000) ||
	    (*code >= 0xd800 && *code < 0xe000) || *code > 0x10ffff)
		return 0;
	return more + 1;
}

bool utf8_valid(const char *text, size_t length)
{
	unsigned int code;

	while (length > 0) {
		int n = utf8_character(text, length, &code);

		if (n == 0)
			return false;
		text += n;
		length -= (size_t)n;
	}
	return true;
}

/* What to show for a character that is not in Latin-1 */
static const char *substitute(unsigned int c)
{
	switch (c) {
	case 0x2018: case 0x2019: case 0x201a: return "'";
	case 0x201c: case 0x201d: case 0x201e: return "\"";
	case 0x2010: case 0x2011: case 0x2012:
	case 0x2013: case 0x2014: case 0x2212: return "-";
	case 0x2022: return "*";
	case 0x2026: return "...";
	case 0x20ac: return "EUR";
	case 0x2122: return "(TM)";
	case 0x2002: case 0x2003: case 0x2009: case 0x202f: return " ";
	case 0x2190: return "<-";
	case 0x2192: return "->";
	case 0x200b: case 0x200c: case 0x200d: case 0x200e: case 0x200f:
	case 0x2060: case 0xfe0f: case 0xfeff: return "";
	default: return "?";
	}
}

static void append_code(char *to, size_t size, size_t *used, unsigned int code)
{
	if (code == '\t')
		code = ' ';
	if (code < ' ' || (code >= 0x7f && code < 0xa0))
		return;
	if (code < 0x100)
		append(to, size, used, (char)code);
	else
		for (const char *s = substitute(code); *s; s++)
			append(to, size, used, *s);
}

size_t latin_from_utf8(char *to, size_t size, const char *from)
{
	size_t used = 0, left = strlen(from);

	while (left > 0) {
		unsigned int code;
		int n = utf8_character(from, left, &code);

		if (n == 0) {		/* then probably Latin-1 */
			code = (unsigned char)*from;
			n = 1;
		}
		append_code(to, size, &used, code);
		from += n;
		left -= (size_t)n;
	}
	to[used] = '\0';
	return used;
}

size_t utf8_from_latin(char *to, size_t size, const char *from)
{
	size_t used = 0;

	for (; *from && used + 2 < size; from++) {
		unsigned char c = (unsigned char)*from;

		if (c >= 0x80) {
			to[used++] = (char)(0xc0 | c >> 6);
			c = (c & 0x3f) | 0x80;
		}
		to[used++] = (char)c;
	}
	to[used] = '\0';
	return used;
}

/* Windows-1252 puts characters where Latin-1 has control characters. */
static unsigned int windows_character(unsigned char c)
{
	static const unsigned short codes[32] = {
		0x20ac, 0x81, 0x201a, 0x192, 0x201e, 0x2026, 0x2020, 0x2021,
		0x2c6, 0x2030, 0x160, 0x2039, 0x152, 0x8d, 0x17d, 0x8f,
		0x90, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
		0x2dc, 0x2122, 0x161, 0x203a, 0x153, 0x9d, 0x17e, 0x178
	};

	return c >= 0x80 && c < 0xa0 ? codes[c - 0x80] : c;
}

/* Turn text in some character set into Latin-1, and keep its newlines. */
static size_t to_latin(char *to, size_t size, const char *from, size_t length,
		       const char *charset)
{
	bool latin = begins(charset, strlen(charset), "iso-8859-1") ||
		     begins(charset, strlen(charset), "windows-1252");
	size_t used = 0;

	while (length > 0) {
		unsigned int code = 0;
		int n = latin ? 0 : utf8_character(from, length, &code);

		if (n == 0) {
			code = windows_character((unsigned char)*from);
			n = 1;
		}
		if (code == '\n')
			append(to, size, &used, '\n');
		else
			append_code(to, size, &used, code);
		from += n;
		length -= (size_t)n;
	}
	to[used] = '\0';
	return used;
}

/* ---- Addresses -------------------------------------------------------- */

static bool is_atext(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
	       (c >= '0' && c <= '9') || c == '!' || c == '#' || c == '$' ||
	       c == '%' || c == '&' || c == '\'' || c == '*' || c == '+' ||
	       c == '-' || c == '/' || c == '=' || c == '?' || c == '^' ||
	       c == '_' || c == '`' || (c >= '{' && c <= '~');
}

/* Comments may hold comments. Keeps the text of the outermost one. */
static const char *skip_comment(const char *p, char *to, size_t size)
{
	size_t used = 0;
	int depth = 0;

	do {
		if (*p == '\\' && p[1])
			p++;
		else if (*p == '(')
			depth++;
		else if (*p == ')')
			depth--;
		if (depth > 0 && !(depth == 1 && *p == '('))
			append(to, size, &used, *p);
		p++;
	} while (*p && depth > 0);
	to[used] = '\0';
	return p;
}

bool address_next(const char **list, struct address *a)
{
	const char *p = *list;
	char comment[sizeof(a->name)] = "";
	size_t name = 0, address = 0;
	bool angle = false, was_angle = false, gap = false;

	while (is_blank(*p) || *p == ',' || *p == ';')
		p++;
	if (!*p)
		return false;
	a->name[0] = '\0';
	/*
	 * Before "<" the text is a name; without "<" it is the address. So
	 * keep it both ways: with blanks and without quotes in words, and
	 * the other way round in address.
	 */
	while (*p && (angle || (*p != ',' && *p != ';'))) {
		char c = *p;

		if (c == '(') {
			p = skip_comment(p, comment, sizeof(comment));
			continue;
		}
		p++;
		if (is_blank(c)) {
			gap = true;
			continue;
		}
		if (gap && name > 0 && !was_angle)
			append(a->words, sizeof(a->words), &name, ' ');
		gap = false;
		if (c == '<' && !angle) {
			angle = was_angle = true;
			while (name > 0 && a->words[name - 1] == ' ')
				name--;
			a->words[name] = '\0';
			format(a->name, sizeof(a->name), "%s", a->words);
			address = 0;
			continue;
		}
		if (c == '>' && angle) {
			angle = false;
			continue;
		}
		if (c == '[') {		/* an address, which may have ":" */
			while (*p && *p != ']' && *p != ',') {
				append(a->address, sizeof(a->address),
				       &address, c);
				c = *p++;
			}
			append(a->address, sizeof(a->address), &address, c);
			continue;
		}
		if (c == ':') {		/* a group's name, or an old route */
			name = address = 0;
			continue;
		}
		if (was_angle && !angle)
			continue;	/* what follows ">" means nothing */
		if (c == '"') {
			append(a->address, sizeof(a->address), &address, c);
			while (*p && *p != '"') {
				if (*p == '\\' && p[1])
					append(a->address, sizeof(a->address),
					       &address, *p++);
				append(a->address, sizeof(a->address),
				       &address, *p);
				if (!was_angle)
					append(a->words, sizeof(a->words),
					       &name, *p);
				p++;
			}
			if (*p)
				p++;
			append(a->address, sizeof(a->address), &address, c);
			continue;
		}
		append(a->address, sizeof(a->address), &address, c);
		if (!was_angle)
			append(a->words, sizeof(a->words), &name, c);
	}
	a->address[address] = '\0';
	a->words[was_angle ? 0 : name] = '\0';
	if (!a->name[0])
		format(a->name, sizeof(a->name), "%s", comment);
	*list = p;
	return true;
}

static bool valid_domain(const char *p)
{
	size_t label = 0;
	int labels = 1;

	if (strlen(p) > 255)
		return false;
	if (*p == '[') {		/* an address, as in [192.0.2.1] */
		size_t length = strlen(p);

		if (length < 3 || p[length - 1] != ']')
			return false;
		for (size_t i = 1; i < length - 1; i++)
			if (p[i] <= ' ' || p[i] > '~' || p[i] == '[' ||
			    p[i] == ']' || p[i] == '\\' || p[i] == '>')
				return false;
		return true;
	}
	for (;; p++) {
		if (*p == '.' || !*p) {
			if (label == 0 || label > 63 || p[-1] == '-')
				return false;
			if (!*p)
				return labels > 1;
			label = 0;
			labels++;
		} else if (*p == '-' ? label > 0 :
			   (*p >= 'a' && *p <= 'z') ||
			   (*p >= 'A' && *p <= 'Z') ||
			   (*p >= '0' && *p <= '9')) {
			label++;
		} else {
			return false;
		}
	}
}

bool address_valid(const char *address)
{
	const char *p = address;

	if (strlen(address) > 254)
		return false;
	if (*p == '"') {
		for (p++; *p && *p != '"'; p++) {
			if (*p == '\\')
				p++;
			if (*p < ' ' || *p > '~')
				return false;
		}
		if (*p++ != '"')
			return false;
	} else {
		if (*p == '.')
			return false;
		for (; *p && *p != '@'; p++)
			if (!is_atext(*p) && (*p != '.' || p[1] == '.' ||
					      p[1] == '@'))
				return false;
	}
	return p > address && p - address <= 64 && *p == '@' &&
	       valid_domain(p + 1);
}

/* ---- Encoded words ---------------------------------------------------- */

static int hex_value(char c)
{
	c = lower(c);
	return c >= '0' && c <= '9' ? c - '0' :
	       c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* In headers "_" is a blank. Soft line breaks do not get here. */
static size_t decode_q(char *to, const char *from, size_t length, bool header)
{
	size_t used = 0;

	for (size_t i = 0; i < length; i++) {
		if (from[i] == '=' && i + 2 < length &&
		    hex_value(from[i + 1]) >= 0 &&
		    hex_value(from[i + 2]) >= 0) {
			to[used++] = (char)(hex_value(from[i + 1]) << 4 |
					    hex_value(from[i + 2]));
			i += 2;
		} else {
			to[used++] = header && from[i] == '_' ? ' ' : from[i];
		}
	}
	return used;
}

/*
 * If an encoded word =?charset?Q?text?= begins here, decode it and return
 * its length; otherwise 0.
 */
static size_t decode_word(const char *p, char *to, size_t size, size_t *used)
{
	const char *charset = p + 2, *text, *end;
	char set[32], bytes[1024];
	size_t length = 0;
	bool language = false;		/* after "*": RFC 2231 */
	char encoding;

	if (p[0] != '=' || p[1] != '?')
		return 0;
	for (end = charset; *end > ' ' && *end != '?'; end++) {
		language = language || *end == '*';
		if (!language)
			append(set, sizeof(set), &length, *end);
	}
	set[length] = '\0';
	if (end == charset || *end != '?')
		return 0;
	encoding = upper(end[1]);
	if ((encoding != 'Q' && encoding != 'B') || end[2] != '?')
		return 0;
	text = end + 3;
	/* Some put blanks in, though they must not. Be kind. */
	for (end = text; *end && !(*end == '?' && end[1] == '='); end++)
		;
	if (!*end || (size_t)(end - text) > sizeof(bytes))
		return 0;
	length = (size_t)(end - text);
	length = encoding == 'B' ? base64_decode(bytes, text, length)
				 : decode_q(bytes, text, length, true);
	*used += to_latin(to + *used, size - *used, bytes, length, set);
	return (size_t)(end + 2 - p);
}

size_t header_decode(char *to, size_t size, const char *from)
{
	size_t used = 0;

	while (*from && used + 1 < size) {
		unsigned int code;
		size_t n = decode_word(from, to, size, &used);

		if (n > 0) {
			const char *next;

			from += n;
			/* Blanks between two encoded words do not count. */
			for (next = from; is_blank(*next); next++)
				;
			if (next > from && next[0] == '=' && next[1] == '?') {
				size_t ignored = 0;
				char nowhere[1024];

				if (decode_word(next, nowhere, sizeof(nowhere),
						&ignored))
					from = next;
			}
			continue;
		}
		n = (size_t)utf8_character(from, strlen(from), &code);
		if (n == 0) {
			code = (unsigned char)*from;
			n = 1;
		}
		append_code(to, size, &used, code);
		from += n;
	}
	to[used] = '\0';
	/* A line in a header can only be there to deceive. */
	for (size_t i = 0; i < used; i++)
		if (to[i] == '\n')
			to[i] = ' ';
	return used;
}

/*
 * Write text as encoded words, on lines of at most 76 characters. column is
 * where the first one begins. Only letters and digits stay as they are, so
 * that it is right in a name as well.
 */
static size_t encode_words(char *to, size_t size, size_t column,
			   const char *text)
{
	static const char digits[] = "0123456789ABCDEF";
	size_t used = 0, left = strlen(text), room;
	bool valid = utf8_valid(text, left);

	while (left > 0) {
		used += format(to + used, size - used, valid
			       ? "=?UTF-8?Q?" : "=?ISO-8859-1?Q?");
		room = 74 - column - (valid ? 10 : 15);
		while (left > 0) {
			unsigned int code;
			int n = valid ? utf8_character(text, left, &code) : 1;
			bool simple = n == 1 &&
				((*text >= 'a' && *text <= 'z') ||
				 (*text >= 'A' && *text <= 'Z') ||
				 (*text >= '0' && *text <= '9') ||
				 *text == ' ');
			size_t need = simple ? 1 : 3 * (size_t)n;

			if (need > room || used + need + 8 > size)
				break;
			for (int i = 0; i < n; i++) {
				unsigned char c = (unsigned char)text[i];

				if (simple) {
					to[used++] = c == ' ' ? '_' : (char)c;
					continue;
				}
				to[used++] = '=';
				to[used++] = digits[c >> 4];
				to[used++] = digits[c & 15];
			}
			room -= need;
			text += n;
			left -= (size_t)n;
		}
		if (used + 8 > size)
			break;
		used += format(to + used, size - used, left ? "?=\n " : "?=");
		column = 1;
	}
	return used;
}

/* Is it printable ASCII that nobody will take for an encoded word? */
static bool is_plain(const char *text)
{
	size_t word = 0;

	for (; *text; text++) {
		if (*text < ' ' || *text > '~' ||
		    (*text == '=' && text[1] == '?'))
			return false;
		word = *text == ' ' ? 0 : word + 1;
		if (word > 60)
			return false;
	}
	return true;
}

size_t header_encode(char *to, size_t size, const char *name,
		     const char *text)
{
	size_t used;

	if (is_plain(text))
		return header_fold(to, size, name, text);
	used = format(to, size, "%s: ", name);
	used += encode_words(to + used, size - used, used, text);
	append(to, size, &used, '\n');
	to[used] = '\0';
	return used;
}

size_t header_fold(char *to, size_t size, const char *name, const char *text)
{
	size_t used = format(to, size, "%s: ", name), column = used;
	size_t length;

	while (*text == ' ')
		text++;
	while (*text) {
		/* The blanks before a word go with it, to the next line too. */
		for (length = 0; text[length] == ' '; length++)
			;
		if (!text[length])
			break;		/* only blanks are left */
		while (text[length] && text[length] != ' ')
			length++;
		if (column + length > 78 && *text == ' ') {
			append(to, size, &used, '\n');
			column = 0;
		}
		for (size_t i = 0; i < length; i++)
			append(to, size, &used, text[i]);
		column += length;
		text += length;
	}
	append(to, size, &used, '\n');
	to[used] = '\0';
	return used;
}

size_t phrase_encode(char *to, size_t size, const char *name)
{
	size_t used = 0;
	bool atoms = true;

	if (!is_plain(name) || strlen(name) > 60) {
		size_t length = encode_words(to, size, 20, name);

		for (size_t i = 0; i < length; i++)	/* fold it later */
			if (to[i] != '\n')
				to[used++] = to[i];
		to[used] = '\0';
		return used;
	}
	for (const char *p = name; *p; p++)
		if (!is_atext(*p) && *p != ' ')
			atoms = false;
	if (atoms)
		return format(to, size, "%s", name);
	append(to, size, &used, '"');
	for (; *name; name++) {
		if (*name == '"' || *name == '\\')
			append(to, size, &used, '\\');
		append(to, size, &used, *name);
	}
	append(to, size, &used, '"');
	to[used] = '\0';
	return used;
}

/* ---- Quoted-printable ------------------------------------------------- */

size_t quoted_printable(char *to, const char *line, size_t length)
{
	static const char digits[] = "0123456789ABCDEF";
	size_t used = 0, column = 0;

	for (size_t i = 0; i < length; i++) {
		unsigned char c = (unsigned char)line[i];
		bool last = i + 1 == length;
		bool literal = (c >= 33 && c <= 126 && c != '=') ||
			       ((c == ' ' || c == '\t') && !last);

		/* Leave room for the "=" of a soft break, unless it ends. */
		if (column + (literal ? 1 : 3) > (last ? 76U : 75U)) {
			to[used++] = '=';
			to[used++] = '\n';
			column = 0;
		}
		if (literal) {
			to[used++] = (char)c;
			column++;
		} else {
			to[used++] = '=';
			to[used++] = digits[c >> 4];
			to[used++] = digits[c & 15];
			column += 3;
		}
	}
	to[used++] = '\n';
	return used;
}

/* ---- Parts ------------------------------------------------------------ */

/* The end of a line, after its newline */
static const char *next_line(const char *p, const char *end)
{
	while (p < end && *p != '\n')
		p++;
	return p < end ? p + 1 : end;
}

static bool is_empty(const char *p, const char *end)
{
	return p == end || *p == '\n' || (*p == '\r' && p + 1 < end &&
					  p[1] == '\n');
}

bool message_header(const char *message, size_t length, const char *name,
		    char *to, size_t size)
{
	const char *p = message, *end = message + length;
	size_t used = 0, n = strlen(name);

	to[0] = '\0';
	while (p < end && !is_empty(p, end)) {
		const char *colon = p + n, *value, *next = next_line(p, end);

		if (!begins(p, (size_t)(end - p), name)) {
			p = next;
			continue;
		}
		/* Old messages have blanks in front of the colon. */
		while (colon < next && (*colon == ' ' || *colon == '\t'))
			colon++;
		if (colon >= next || *colon != ':') {
			p = next;
			continue;
		}
		value = colon + 1;
		while (next < end && (*next == ' ' || *next == '\t') &&
		       !is_empty(next, end))
			next = next_line(next, end);
		while (value < next && is_blank(*value))
			value++;
		for (; value < next; value++)
			if (*value != '\n' && *value != '\r' && *value)
				append(to, size, &used, *value == '\t'
				       ? ' ' : *value);
		while (used > 0 && to[used - 1] == ' ')
			used--;
		to[used] = '\0';
		return true;
	}
	return false;
}

/* Find name=value in a header such as Content-Type. */
static bool parameter(const char *header, const char *name, char *to,
		      size_t size)
{
	size_t n = strlen(name), used;
	const char *p = header;
	char comment[2];

	to[0] = '\0';
	while (*p && *p != ';')
		p++;
	while (*p) {
		bool ours, encoded;

		while (*p == ';' || is_blank(*p))
			p++;
		if (*p == '(') {
			p = skip_comment(p, comment, sizeof(comment));
			continue;
		}
		ours = begins(p, strlen(p), name);
		if (ours)
			p += n;
		encoded = ours && *p == '*';	/* RFC 2231 */
		if (encoded)
			p++;
		while (is_blank(*p))
			p++;
		ours = ours && *p == '=';
		while (*p && *p != '=' && *p != ';')
			p++;
		if (*p != '=')
			continue;
		for (p++; is_blank(*p); p++)
			;
		used = 0;
		if (*p == '"') {
			for (p++; *p && *p != '"'; p++) {
				if (*p == '\\' && p[1])
					p++;
				if (ours)
					append(to, size, &used, *p);
			}
			if (*p)
				p++;
		} else {
			for (; *p && *p != ';' && !is_blank(*p) &&
			       *p != '('; p++)
				if (ours)
					append(to, size, &used, *p);
		}
		while (*p && *p != ';')
			p++;
		if (!ours)
			continue;
		to[used] = '\0';
		if (encoded) {		/* charset'language'text%20text */
			char *from = to, *out = to;

			for (int quotes = 0; *from && quotes < 2; from++)
				quotes += *from == '\'';
			while (*from)
				if (*from == '%' && hex_value(from[1]) >= 0 &&
				    hex_value(from[2]) >= 0) {
					*out++ = (char)
						(hex_value(from[1]) << 4 |
						 hex_value(from[2]));
					from += 3;
				} else {
					*out++ = *from++;
				}
			*out = '\0';
		}
		return true;
	}
	return false;
}

struct entity {
	const char *data, *end;
	int depth;
	bool digest;			/* then parts are messages */
};

/* How well can we show it? */
static int rank(const struct part *parts, int count)
{
	int best = 0;

	for (int i = 0; i < count; i++) {
		int r = strcmp(parts[i].type, "text/plain") == 0 ? 3 :
			strcmp(parts[i].type, "text/html") == 0 ? 2 :
			begins(parts[i].type, 64, "text/") ? 1 : 0;

		if (!parts[i].attachment && r > best)
			best = r;
	}
	return best;
}

static int find_parts(const struct entity *e, struct part *parts, int room);

static int split(const char *data, const char *end, const char *boundary,
		 const struct entity *e, bool alternative, bool digest,
		 struct part *parts, int room)
{
	const char *begin = NULL, *p = data, *next;
	size_t n = strlen(boundary);
	int count = 0, chosen = -1;
	bool closing = false;

	for (; !closing; p = next) {
		bool delimiter = p == end;	/* if the last one is missing */

		next = next_line(p, end);
		if (p < end && (size_t)(end - p) >= n + 2 && p[0] == '-' &&
		    p[1] == '-' && memcmp(p + 2, boundary, n) == 0) {
			const char *q = p + 2 + n;

			closing = q + 1 < end && q[0] == '-' && q[1] == '-';
			if (closing)
				q += 2;
			while (q < next && is_blank(*q))
				q++;
			delimiter = q == next || closing;
		}
		if (!delimiter)
			continue;
		if (begin && begin <= p) {
			/* The line end before the delimiter is part of it. */
			struct entity child = {
				begin, p == end || p == begin ? p : p - 1,
				e->depth + 1, digest
			};
			int found = find_parts(&child, parts + count,
					       room - count), r;

			if (!alternative) {
				count += found;
			} else {
				/* The later the better, if we can show it. */
				r = rank(parts + count, found);
				if (r >= chosen && found > 0) {
					memmove(parts, parts + count,
						(size_t)found *
							sizeof(*parts));
					count = found;
					chosen = r;
				}
			}
		}
		begin = next;
		if (p == end)
			break;
	}
	return count;
}

static int find_parts(const struct entity *e, struct part *parts, int room)
{
	size_t length = (size_t)(e->end - e->data), used = 0;
	const char *body = e->data;
	char header[1024], value[256];
	struct part *p = parts;
	bool typed;

	if (room <= 0)
		return 0;
	while (body < e->end && !is_empty(body, e->end))
		body = next_line(body, e->end);
	body = next_line(body, e->end);

	memset(p, 0, sizeof(*p));
	typed = message_header(e->data, length, "Content-Type", header,
			       sizeof(header));
	for (const char *c = header; *c && *c != ';' && *c != '('; c++)
		if (!is_blank(*c))
			append(p->type, sizeof(p->type), &used, lower(*c));
	p->type[used] = '\0';
	for (used = 0; p->type[used] && p->type[used] != '/'; used++)
		;
	if (!typed || used == 0 || !p->type[used] || !p->type[used + 1])
		format(p->type, sizeof(p->type), "%s", e->digest
		       ? "message/rfc822" : "text/plain");

	if (begins(p->type, 64, "multipart/") && e->depth < DEPTH_MAX) {
		char boundary[BOUNDARY_MAX + 1];

		if (parameter(header, "boundary", boundary,
			      sizeof(boundary)) && boundary[0]) {
			bool alternative = strcmp(p->type,
				"multipart/alternative") == 0;
			bool digest = strcmp(p->type, "multipart/digest") == 0;

			return split(body, e->end, boundary, e, alternative,
				     digest, parts, room);
		}
		format(p->type, sizeof(p->type), "text/plain");
	}
	parameter(header, "charset", p->charset, sizeof(p->charset));
	if (parameter(header, "name", value, sizeof(value)))
		header_decode(p->name, sizeof(p->name), value);
	if (message_header(e->data, length, "Content-Disposition", header,
			   sizeof(header))) {
		p->attachment = begins(header, strlen(header), "attachment");
		if (parameter(header, "filename", value, sizeof(value)))
			header_decode(p->name, sizeof(p->name), value);
	}
	p->data = body;
	p->length = (size_t)(e->end - body);
	if (message_header(e->data, length, "Content-Transfer-Encoding",
			   header, sizeof(header))) {
		used = strlen(header);
		p->encoding = begins(header, used, "quoted-printable")
			? ENCODING_QP :
			begins(header, used, "base64") ? ENCODING_BASE64 :
			begins(header, used, "7bit") ||
			begins(header, used, "8bit") ||
			begins(header, used, "binary") ? ENCODING_NONE
						       : ENCODING_UNKNOWN;
		if (p->encoding == ENCODING_UNKNOWN)
			format(p->type, sizeof(p->type),
			       "application/octet-stream");
	}
	return 1;
}

int message_parts(const char *message, size_t length, struct part *parts)
{
	struct entity whole = { message, message + length, 0, false };

	return find_parts(&whole, parts, PARTS_MAX);
}

size_t part_decode(const struct part *p, char *to)
{
	const char *at = p->data, *end = at + p->length;
	size_t used = 0;

	if (p->encoding == ENCODING_BASE64)
		return base64_decode(to, p->data, p->length);
	if (p->encoding != ENCODING_QP) {
		memcpy(to, p->data, p->length);
		return p->length;
	}
	while (at < end) {
		const char *next = next_line(at, end), *stop = next;
		bool hard = stop > at && stop[-1] == '\n';

		while (stop > at && is_blank(stop[-1]))
			stop--;
		if (stop > at && stop[-1] == '=') {	/* a soft break */
			stop--;
			hard = false;
		}
		used += decode_q(to + used, at, (size_t)(stop - at), false);
		if (hard)
			to[used++] = '\n';
		at = next;
	}
	return used;
}

/* ---- HTML ------------------------------------------------------------- */

static unsigned int entity_code(const char *name)
{
	static const struct { const char *name; unsigned int code; } known[] = {
		{ "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' },
		{ "apos", '\'' }, { "nbsp", ' ' }, { "copy", 0xa9 },
		{ "reg", 0xae }, { "euro", 0x20ac }, { "ndash", 0x2013 },
		{ "mdash", 0x2014 }, { "hellip", 0x2026 },
		{ "lsquo", 0x2018 }, { "rsquo", 0x2019 }, { "ldquo", 0x201c },
		{ "rdquo", 0x201d }, { "auml", 0xe4 }, { "ouml", 0xf6 },
		{ "uuml", 0xfc }, { "szlig", 0xdf }, { "eacute", 0xe9 },
		{ "egrave", 0xe8 }, { "agrave", 0xe0 }, { "ccedil", 0xe7 },
		{ "ntilde", 0xf1 }, { "zwnj", 0x200c },
	};
	unsigned int code = 0;

	if (name[0] == '#') {
		int base = lower(name[1]) == 'x' ? 16 : 10;

		for (name += base == 16 ? 2 : 1; *name; name++) {
			int digit = hex_value(*name);

			if (digit < 0 || digit >= base || code > 0x10ffff)
				return 0;
			code = code * (unsigned int)base + (unsigned int)digit;
		}
		return code;
	}
	for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++)
		if (strcmp(known[i].name, name) == 0)
			return known[i].code;
	return 0;
}

static bool is_tag(const char *p, const char *end, const char *name)
{
	size_t n = strlen(name);

	return begins(p, (size_t)(end - p), name) &&
	       (p + n >= end || is_blank(p[n]) || p[n] == '>' || p[n] == '/');
}

/*
 * Only the text, and addresses behind links, so that one sees where they
 * lead. Works in place: what it writes is never longer than the tags.
 */
static size_t html_to_text(char *text, size_t length)
{
	static const char *const breaks[] = {
		"br", "p", "/p", "div", "tr", "li", "h1", "h2", "h3", "h4",
		"/h1", "/h2", "/h3", "/table", "hr", "blockquote", "/ul",
		"/ol"
	};
	const char *p = text, *end = text + length, *link = NULL;
	size_t used = 0, link_length = 0, lines = 2;
	bool blank = false;

	while (p < end) {
		if (*p == '<' && end - p > 3 && memcmp(p, "<!--", 4) == 0) {
			for (p += 4; p < end && !(end - p >= 3 &&
						  memcmp(p, "-->", 3) == 0);)
				p++;
			p = end - p >= 3 ? p + 3 : end;
			continue;
		}
		if (*p == '<') {
			const char *tag = p + 1, *name = NULL;
			char quote = 0;

			for (p++; p < end && (quote || *p != '>'); p++)
				if (quote ? *p == quote
					  : *p == '"' || *p == '\'')
					quote = quote ? 0 : *p;
			if (is_tag(tag, p, "style"))
				name = "/style";
			else if (is_tag(tag, p, "script"))
				name = "/script";
			else if (is_tag(tag, p, "title"))
				name = "/title";
			if (name) {	/* skip to its end */
				while (p < end && !(*p == '<' &&
						is_tag(p + 1, end, name)))
					p++;
				while (p < end && *p != '>')
					p++;
			}
			if (is_tag(tag, p, "a")) {
				for (const char *q = tag; q + 6 < p; q++)
					if (begins(q, (size_t)(p - q),
						   "href=")) {
						link = q + 5;
						break;
					}
				if (link && (*link == '"' || *link == '\''))
					link++;
				link_length = 0;
				while (link && link + link_length < p &&
				       link[link_length] != '"' &&
				       link[link_length] != '\'' &&
				       !is_blank(link[link_length]))
					link_length++;
				/*
				 * The output may reach it before </a>, so
				 * write it at once.
				 */
				if (link && begins(link, link_length,
						   "http")) {
					if (blank && lines == 0)
						text[used++] = ' ';
					blank = true;
					text[used++] = '[';
					memmove(text + used, link,
						link_length);
					used += link_length;
					text[used++] = ']';
					lines = 0;
				}
				link = NULL;
			}
			for (size_t i = 0; i < sizeof(breaks) /
						sizeof(breaks[0]); i++)
				if (is_tag(tag, p, breaks[i]) && lines < 2) {
					text[used++] = '\n';
					lines++;
					blank = false;
				}
			if (is_tag(tag, p, "li")) {
				text[used++] = '*';
				blank = true;
				lines = 0;
			}
			if (p < end)
				p++;
			continue;
		}
		if (is_blank(*p)) {
			blank = true;
			p++;
			continue;
		}
		if (blank && lines == 0)
			text[used++] = ' ';
		blank = false;
		lines = 0;
		if (*p == '&') {
			char name[12];
			size_t n = 0;
			unsigned int code;

			while (n + 1 < sizeof(name) && p + 1 + n < end &&
			       p[1 + n] != ';' && !is_blank(p[1 + n])) {
				name[n] = p[1 + n];
				n++;
			}
			name[n] = '\0';
			code = p + 1 + n < end && p[1 + n] == ';'
				? entity_code(name) : 0;
			if (code) {
				/* &#128512; and the like are long enough. */
				append_code(text, used + 5, &used, code);
				p += n + 2;
				continue;
			}
		}
		text[used++] = *p++;
	}
	return used;
}

size_t part_text(const struct part *p, char *text, size_t length)
{
	char *copy = getmain(length + 1);
	size_t used;

	if (!copy)
		return 0;
	memcpy(copy, text, length);
	used = to_latin(text, 4 * length + 1, copy, length, p->charset);
	freemain(copy);
	if (strcmp(p->type, "text/html") == 0)
		used = html_to_text(text, used);
	return used;
}

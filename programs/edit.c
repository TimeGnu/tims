/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * EDIT: a full-screen editor.
 *
 *     row 0        what is being edited, and messages
 *     row 1        a command line
 *     rows 2-22    lines: a number that takes line commands, and the text
 *     row 23       what the function keys do
 */
#include <tims/screen.h>

#define LINES_MAX	30000
#define FIRST_ROW	2
#define PAGE		21
#define PREFIX		6		/* width of a line number */
#define TEXT_COLUMN	8
#define WIDTH		72
#define CHUNK		(256UL * 1024)

struct line {
	char *text;
	unsigned short length;
	bool selected;			/* by the last FIND or CHANGE */
};

static struct line *lines;
static int count;
static int first;			/* the line at the top */
static int left;			/* columns scrolled off to the left */
static int cursor_line = -1, cursor_column;
static bool command_cursor;
static char name[FULL_NAME_SIZE], message[COLUMNS], command[COLUMNS];
static struct dataset_info original;
static bool exists, changed, finished, warned;
static char find_text[COLUMNS];
static bool latin = true;		/* lines are Latin-1, the dataset UTF-8 */

/* Line commands given on this screen, or still waiting for their pair */
struct pending {
	int line;			/* -1 if there is none */
	int number;
};
static struct pending copy_from = { -1, 0 }, move_from = { -1, 0 },
		      target = { -1, 0 };
static struct pending block[4];		/* CC DD MM RR, first of a pair */
static const char block_letter[4] = { 'C', 'D', 'M', 'R' };

/* ---- Storage --------------------------------------------------------- */

/* Text is never freed; what is replaced is lost until EDIT ends. */
static char *room(size_t length)
{
	static char *chunk;
	static size_t used = CHUNK;
	char *text;

	if (used + length > CHUNK) {
		chunk = getmain(CHUNK);
		if (!chunk)
			return NULL;
		used = 0;
	}
	text = chunk + used;
	used += length;
	return text;
}

static bool set_line(int i, const char *text, size_t length)
{
	char *to = room(length);

	if (!to) {
		format(message, sizeof(message), "Out of storage");
		return false;
	}
	memcpy(to, text, length);
	lines[i].text = to;
	lines[i].length = (unsigned short)length;
	changed = true;
	return true;
}

/*
 * Lines are about to be inserted (n > 0) or have been removed (n < 0) at
 * a place: keep the marks of line commands on the lines they were on.
 */
static void move_mark(struct pending *mark, int at, int n)
{
	if (mark->line < at)
		return;
	if (n < 0 && mark->line < at - n)
		mark->line = mark == &target ? at : -1;
	else
		mark->line += n;
}

static void move_marks(int at, int n)
{
	move_mark(&copy_from, at, n);
	move_mark(&move_from, at, n);
	move_mark(&target, at, n);
	for (int i = 0; i < 4; i++)
		move_mark(&block[i], at, n);
}

/* Make room for n lines before line at. */
static bool open_gap(int at, int n)
{
	if (count + n > LINES_MAX) {
		format(message, sizeof(message), "No more than %d lines",
		       LINES_MAX);
		return false;
	}
	memmove(&lines[at + n], &lines[at],
		(size_t)(count - at) * sizeof(*lines));
	for (int i = at; i < at + n; i++)
		lines[i] = (struct line) { "", 0, false };
	count += n;
	changed = true;
	move_marks(at, n);
	return true;
}

static void remove_lines(int at, int n)
{
	if (at + n > count)
		n = count - at;
	memmove(&lines[at], &lines[at + n],
		(size_t)(count - at - n) * sizeof(*lines));
	count -= n;
	changed = true;
	move_marks(at, -n);
}

/* ---- Datasets -------------------------------------------------------- */

/*
 * The screen has a place for each character of Latin-1, so we work with
 * that, if all of the dataset can be said in it. Returns the new length, or
 * -1 if it cannot.
 */
static long to_latin(char *to, const char *from, long length)
{
	long used = 0;

	for (long i = 0; i < length; i++) {
		unsigned char c = (unsigned char)from[i];

		if (c >= 0x80) {
			if ((c != 0xc2 && c != 0xc3) || i + 1 == length ||
			    (from[i + 1] & 0xc0) != 0x80)
				return -1;
			c = (unsigned char)((c & 3) << 6 |
					    (from[++i] & 0x3f));
			if (c < 0xa0)
				return -1;
		}
		to[used++] = (char)c;
	}
	return used;
}

static long to_utf8(char *to, const struct line *l)
{
	long used = 0;

	for (int i = 0; i < l->length; i++) {
		unsigned char c = (unsigned char)l->text[i];

		if (used + 2 > RECORD_MAX)
			return -E_LIMIT;
		if (c >= 0x80) {
			to[used++] = (char)(0xc0 | c >> 6);
			c = (c & 0x3f) | 0x80;
		}
		to[used++] = (char)c;
	}
	return used;
}

static void convert_all(void)
{
	static char record[RECORD_MAX];

	for (int i = 0; i < count && latin; i++)
		latin = to_latin(record, lines[i].text, lines[i].length) >= 0;
	for (int i = 0; i < count && latin; i++) {
		long length = to_latin(record, lines[i].text,
				       lines[i].length);

		if (length != lines[i].length)	/* it gets shorter */
			memcpy(lines[i].text, record, (size_t)length);
		lines[i].length = (unsigned short)length;
	}
}

static bool can_show(const struct line *l)
{
	for (int i = 0; i < l->length; i++) {
		unsigned char c = (unsigned char)l->text[i];

		if (c < ' ' || (c > '~' && (!latin || c < 0xa0)))
			return false;
	}
	return true;
}

static long load(void)
{
	static char record[RECORD_MAX];
	long length, result = dataset_info(name, &original);
	int d;

	if (result == -E_NOT_FOUND) {
		format(message, sizeof(message), "New dataset");
		return 0;
	}
	if (result < 0)
		return result;
	if (original.format != FORMAT_VARIABLE &&
	    original.format != FORMAT_FIXED)
		return -E_ARGUMENT;
	d = dataset_open(name, OPEN_INPUT, 0, 0);
	if (d < 0)
		return d;
	while ((length = get_record(d, record, sizeof(record))) >= 0) {
		if (original.format == FORMAT_FIXED)
			while (length > 0 && (record[length - 1] == ' ' ||
					      record[length - 1] == '\0'))
				length--;
		if (count == LINES_MAX) {
			length = -E_LIMIT;
			break;
		}
		if (!set_line(count, record, (size_t)length)) {
			length = -E_LIMIT;
			break;
		}
		lines[count++].selected = false;
	}
	dataset_close(d, false);
	convert_all();
	exists = true;
	changed = false;
	return length == -E_END ? 0 : length;
}

static bool save(void)
{
	static char record[RECORD_MAX];
	struct dataset_info now;
	long result = dataset_info(name, &now);
	int d;

	if (!warned && ((result == 0) != exists ||
			(exists && now.changed != original.changed))) {
		format(message, sizeof(message), "Someone else has changed "
		       "this dataset. SAVE again to replace it");
		warned = true;
		return false;
	}
	d = dataset_open(name, OPEN_OUTPUT, exists ? original.format : 0,
			 original.record_length);
	result = d;
	for (int i = 0; i < count && result >= 0; i++) {
		if (latin)
			result = to_utf8(record, &lines[i]);
		if (result >= 0)
			result = latin
				? put_record(d, record, (size_t)result)
				: put_record(d, lines[i].text,
					     lines[i].length);
	}
	if (d >= 0) {
		if (result < 0)
			dataset_close(d, false);
		else
			result = dataset_close(d, true);
	}
	if (result < 0) {
		format(message, sizeof(message), "Not saved: %s",
		       error_text(result));
		return false;
	}
	dataset_info(name, &original);
	exists = true;
	changed = warned = false;
	format(message, sizeof(message), "%d lines saved", count);
	return true;
}

/* ---- Finding --------------------------------------------------------- */

static bool same_text(const char *a, const char *b, size_t length)
{
	for (size_t i = 0; i < length; i++)
		if (upper(a[i]) != upper(b[i]))
			return false;
	return true;
}

/* Where text is in a line at or after a column, or -1. Ignores case. */
static int find_in(const struct line *l, int from, const char *text)
{
	int length = (int)strlen(text);

	for (int i = from; i + length <= l->length; i++)
		if (same_text(l->text + i, text, (size_t)length))
			return i;
	return -1;
}

/* Bring a line and a column into view. */
static void show_place(int line, int column)
{
	if (line < first || line >= first + PAGE)
		first = line > PAGE / 2 ? line - PAGE / 2 : 0;
	if (column < left || column >= left + WIDTH)
		left = column / (WIDTH / 2) * (WIDTH / 2);
	cursor_line = line;
	cursor_column = column;
}

static bool find_next(bool from_cursor)
{
	int line = from_cursor && cursor_line >= 0 ? cursor_line : first;
	int column = from_cursor && cursor_line >= 0 ? cursor_column + 1 : 0;

	if (!find_text[0]) {
		format(message, sizeof(message), "Nothing to find");
		return false;
	}
	for (int n = 0; n <= count && count > 0; n++) {
		int found = find_in(&lines[line], column, find_text);

		if (found >= 0) {
			show_place(line, found);
			lines[line].selected = true;
			return true;
		}
		column = 0;
		if (++line == count) {
			line = 0;
			format(message, sizeof(message),
			       "Went on from the top");
		}
	}
	format(message, sizeof(message), "%s was not found", find_text);
	return false;
}

/* Replace the text at a place in a line. */
static bool replace_at(int i, int column, const char *new)
{
	static char record[RECORD_MAX];
	size_t old_length = strlen(find_text), length = strlen(new);
	struct line *l = &lines[i];
	size_t rest = l->length - (size_t)column - old_length;

	if (l->length - old_length + length > RECORD_MAX)
		return false;
	memcpy(record, l->text, (size_t)column);
	memcpy(record + column, new, length);
	memcpy(record + (size_t)column + length,
	       l->text + (size_t)column + old_length, rest);
	return set_line(i, record, (size_t)column + length + rest);
}

static void change(const char *old, const char *new, bool all)
{
	int changes = 0, column;

	if (!old[0]) {
		format(message, sizeof(message), "Usage: CHANGE old new [ALL]");
		return;
	}
	format(find_text, sizeof(find_text), "%s", old);
	if (!all) {
		if (cursor_line >= 0 && cursor_line < count &&
		    find_in(&lines[cursor_line], cursor_column, old) ==
			    cursor_column)
			;		/* the one just found */
		else if (!find_next(false))
			return;
		if (replace_at(cursor_line, cursor_column, new))
			format(message, sizeof(message), "Changed");
		return;
	}
	for (int i = 0; i < count; i++)
		for (column = 0;
		     (column = find_in(&lines[i], column, old)) >= 0;
		     column += (int)strlen(new)) {
			if (!replace_at(i, column, new))
				return;
			lines[i].selected = true;
			changes++;
		}
	format(message, sizeof(message), "%d changes", changes);
}

/* ---- Commands -------------------------------------------------------- */

/* Take a word, or a phrase in quotes, from a line. */
static bool take(const char **from, char *to, size_t size)
{
	const char *p = *from;
	size_t length = 0;
	char end = ' ';

	while (*p == ' ')
		p++;
	if (!*p)
		return false;
	if (*p == '\'' || *p == '"')
		end = *p++;
	for (; *p && *p != end; p++)
		if (length + 1 < size)
			to[length++] = *p;
	to[length] = '\0';
	*from = *p ? p + 1 : p;
	return true;
}

static const char *const help[] = {
	"EDIT",
	"",
	"Type over the text and press Enter. Type these on the command line:",
	"",
	"  SAVE              keep the changes and go on",
	"  END  or PF3       save and leave",
	"  QUIT              leave without saving",
	"  FIND text         find text; PF5 finds it again",
	"  CHANGE old new    change the next one; add ALL for every one",
	"  TOP, BOTTOM, 123  go to a line",
	"  RESET             forget unfinished line commands",
	"",
	"Type these over a line number, with a count if you like, as in D3:",
	"",
	"  I  insert         D  delete        R  repeat",
	"  C  copy           M  move          A or B  after or before here",
	"  DD CC MM RR at both ends of a group act on all of it",
	"",
	"PF7 and PF8 scroll by a page, PF10 and PF11 to the left and right.",
	"The cursor keys do not add spaces. To indent an old line, use Insert.",
	"Put text with spaces between quotes: FIND 'two words'",
};

static void show_help(void)
{
	static struct screen s;
	static struct screen_input in;

	screen_begin(&s);
	for (int i = 0; i < (int)(sizeof(help) / sizeof(help[0])); i++) {
		screen_field(&s, i, 0, i ? FIELD_TEXT : FIELD_BRIGHT);
		screen_text(&s, help[i], strlen(help[i]), 0, 79);
	}
	screen_field(&s, 23, 0, FIELD_BRIGHT);
	screen_text(&s, "Press Enter to go back", 22, 0, 79);
	screen_show(&s);
	screen_read(&in);
}

static void reset(void)
{
	copy_from.line = move_from.line = target.line = -1;
	for (int i = 0; i < 4; i++)
		block[i].line = -1;
	for (int i = 0; i < count; i++)
		lines[i].selected = false;
}

static void run_command(void)
{
	const char *rest = command;
	char word[COLUMNS], old[COLUMNS], new[COLUMNS], all[COLUMNS];
	long number;

	if (!take(&rest, word, sizeof(word)))
		return;
	make_upper(word);
	command_cursor = true;
	if (strcmp(word, "SAVE") == 0) {
		save();
	} else if (strcmp(word, "END") == 0) {
		finished = !changed || save();
	} else if (strcmp(word, "QUIT") == 0 || strcmp(word, "CANCEL") == 0) {
		finished = true;
	} else if (strcmp(word, "FIND") == 0 || strcmp(word, "F") == 0) {
		if (take(&rest, old, sizeof(old)))
			format(find_text, sizeof(find_text), "%s", old);
		command_cursor = !find_next(false);
	} else if (strcmp(word, "CHANGE") == 0 || strcmp(word, "C") == 0) {
		old[0] = new[0] = all[0] = '\0';
		if (take(&rest, old, sizeof(old)) &&
		    !take(&rest, new, sizeof(new)))
			old[0] = '\0';
		take(&rest, all, sizeof(all));
		make_upper(all);
		change(old, new, strcmp(all, "ALL") == 0);
		command_cursor = false;
	} else if (strcmp(word, "TOP") == 0) {
		first = 0;
	} else if (strcmp(word, "BOTTOM") == 0) {
		first = count > PAGE ? count - PAGE : 0;
	} else if (strcmp(word, "RESET") == 0) {
		reset();
	} else if (strcmp(word, "HELP") == 0) {
		show_help();
	} else if (parse_number(word, &number)) {
		if (number < 1)
			number = 1;
		if (number > count)
			number = count;
		first = number > 0 ? (int)number - 1 : 0;
	} else {
		format(message, sizeof(message), "%s is not a command. "
		       "PF1 explains them", word);
		return;			/* and leave it to be corrected */
	}
	command[0] = '\0';
}

/* ---- Line commands --------------------------------------------------- */

struct line_command {
	int line, number;
	char letter;
	bool pair;
};

/*
 * A line command is typed over a line number, and what is left of the
 * number must not be taken for a count. If the cursor is still there, it
 * shows where typing ended (end). Otherwise (end is 0), the command ends
 * where the rest is the same as the number was.
 */
static bool parse_prefix(int line, const char *typed, int end,
			 struct line_command *c)
{
	char number[8], digits[8];
	size_t length = 0;
	int letters = 0, i;
	long value = 1;

	format(number, sizeof(number), "%06d", line + 1);
	if (!end)
		for (end = (int)strlen(typed);
		     end > 0 && end <= PREFIX &&
		     typed[end - 1] == number[end - 1]; end--)
			;
	for (i = 0; i < end && typed[i] == number[i]; i++)
		;			/* typed further to the right */
	c->line = line;
	c->letter = upper(typed[i]);
	for (; i < end && upper(typed[i]) == c->letter; i++)
		letters++;
	for (; i < end && typed[i] >= '0' && typed[i] <= '9'; i++)
		digits[length++] = typed[i];
	digits[length] = '\0';
	while (i < end && typed[i] == ' ')
		i++;
	if (i < end || c->letter < 'A' || c->letter > 'Z' || letters > 2 ||
	    (length && (!parse_number(digits, &value) || value < 1 ||
			value > 9999)))
		return false;
	c->number = (int)value;
	c->pair = letters == 2;
	return true;
}

/* Commands change line numbers, so carry them out from the bottom up. */
static void insert_lines(int at, int n)
{
	if (open_gap(at, n)) {
		cursor_line = at;
		cursor_column = 0;
		if (at >= first + PAGE)
			first = at - PAGE + 1 + (n < PAGE ? n - 1 : 0);
	}
}

static void repeat(int at, int length, int times)
{
	if (length * times > LINES_MAX || !open_gap(at + length, length * times))
		return;
	for (int i = 0; i < length * times; i++)
		lines[at + length + i] = lines[at + i % length];
}

/* If there is something to copy or move and a place for it, do it. */
static void copy_or_move(void)
{
	static struct line held[LINES_MAX];
	struct pending *from = move_from.line >= 0 ? &move_from : &copy_from;
	int at = target.line, n = from->number;

	if (from->line < 0 || at < 0)
		return;
	if (from->line + n > count)
		n = count - from->line;
	if (from == &move_from && at > from->line && at < from->line + n) {
		format(message, sizeof(message),
		       "A group cannot be moved into itself");
		reset();
		return;
	}
	memcpy(held, &lines[from->line], (size_t)n * sizeof(*lines));
	if (open_gap(at, n)) {
		memcpy(&lines[at], held, (size_t)n * sizeof(*lines));
		if (from == &move_from)
			remove_lines(from->line, n);	/* it has moved */
	}
	copy_from.line = move_from.line = target.line = -1;
}

static void run_line_command(const struct line_command *c)
{
	int at = c->line, n = c->number, i;

	if (c->pair) {
		struct pending *other;

		for (i = 0; i < 4 && block_letter[i] != c->letter; i++)
			;
		if (i == 4) {
			format(message, sizeof(message),
			       "%c%c is not a line command", c->letter,
			       c->letter);
			return;
		}
		other = &block[i];
		if (other->line < 0) {
			*other = (struct pending) { at, n };
			return;
		}
		if (other->line < at) {
			i = other->line;
			n = at - i + 1;
			at = i;
		} else {
			n = other->line - at + 1;
		}
		i = other->number > c->number ? other->number : c->number;
		other->line = -1;
		if (c->letter == 'R') {
			repeat(at, n, i);
			return;
		}
	}
	switch (c->letter) {
	case 'I':
		insert_lines(at + 1, n);
		break;
	case 'D':
		remove_lines(at, n);
		break;
	case 'R':
		repeat(at, 1, n);
		break;
	case 'C':
		copy_from = (struct pending) { at, n };
		break;
	case 'M':
		move_from = (struct pending) { at, n };
		break;
	case 'A':
		target = (struct pending) { at + 1, 1 };
		break;
	case 'B':
		target = (struct pending) { at, 1 };
		break;
	default:
		format(message, sizeof(message), "%c is not a line command",
		       c->letter);
	}
}

/* ---- The screen ------------------------------------------------------ */

static void show(void)
{
	static const char keys[] = "PF1 Help  PF3 Save+End  PF5 Find next  "
				   "PF7/PF8 Up/Down  PF10/PF11 Left/Right";
	static struct screen s;
	char text[COLUMNS + 1];
	size_t length;

	screen_begin(&s);
	screen_field(&s, 0, 0, FIELD_BRIGHT);
	length = format(text, sizeof(text), "EDIT %s%s", name,
			changed ? " *" : "");
	if (left)
		length += format(text + length, sizeof(text) - length,
				 "  columns %d-%d", left + 1, left + WIDTH);
	/* The message goes to the right if there is room, or on top. */
	if (message[0]) {
		size_t size = strlen(message);

		if (length + 2 + size > 79) {
			length = format(text, sizeof(text), "%s", message);
		} else {
			while (length < 79 - size)
				text[length++] = ' ';
			memcpy(text + length, message, size);
			length += size;
		}
	}
	screen_text(&s, text, length, 0, 79);

	screen_field(&s, 1, 0, FIELD_TEXT);
	screen_text(&s, "Command ===>", 12, 0, 12);
	screen_field(&s, 1, 13, FIELD_INPUT_BRIGHT);
	screen_text(&s, command, strlen(command), 0, 65);
	screen_field(&s, 1, 79, FIELD_TEXT);

	for (int row = 0; row < PAGE; row++) {
		int i = first + row;
		const struct line *l = &lines[i];
		int part;
		bool plain;

		if (i >= count) {
			screen_field(&s, FIRST_ROW + row, 0, FIELD_TEXT);
			screen_text(&s, i == count ? "------ end ------" : "",
				    i == count ? 17 : 0, 0, 79);
			continue;
		}
		format(text, sizeof(text), "%06d", i + 1);
		screen_field(&s, FIRST_ROW + row, 0, l->selected
			     ? FIELD_INPUT_BRIGHT : FIELD_INPUT);
		screen_text(&s, text, PREFIX, 0, PREFIX);
		/* What cannot be shown must not be changed by accident. */
		plain = can_show(l);
		screen_field(&s, FIRST_ROW + row, TEXT_COLUMN - 1,
			     plain ? FIELD_INPUT : FIELD_TEXT);
		part = l->length > left ? l->length - left : 0;
		if (part > WIDTH)
			part = WIDTH;
		screen_text(&s, l->text + left, (size_t)part,
			    part ? 1 : WIDTH, WIDTH);
	}
	screen_field(&s, 23, 0, FIELD_TEXT);
	screen_text(&s, keys, sizeof(keys) - 1, 0, 79);

	if (!command_cursor && cursor_line >= first &&
	    cursor_line < first + PAGE && cursor_line < count &&
	    cursor_column >= left && cursor_column < left + WIDTH)
		screen_cursor(&s, FIRST_ROW + cursor_line - first,
			      TEXT_COLUMN + cursor_column - left);
	else
		screen_cursor(&s, 1, 14);
	screen_show(&s);
	message[0] = '\0';
}

/* Put what was typed into the part of the line that was on the screen. */
static void change_text(int i, char *typed)
{
	static char record[RECORD_MAX + COLUMNS];
	struct line *l = &lines[i];
	size_t length = strlen(typed), used = 0, at = (size_t)left;

	while (length > 0 && typed[length - 1] == ' ')
		length--;
	memcpy(record, l->text, l->length < at ? l->length : at);
	for (used = l->length < at ? l->length : at; length && used < at; )
		record[used++] = ' ';
	memcpy(record + used, typed, length);
	used += length;
	if (l->length > at + WIDTH) {
		/* Something follows on the right: keep it in its place. */
		while (used < at + WIDTH)
			record[used++] = ' ';
		memcpy(record + used, l->text + at + WIDTH,
		       l->length - at - WIDTH);
		used += l->length - at - WIDTH;
	}
	if (used > RECORD_MAX)
		used = RECORD_MAX;
	if (used != l->length || memcmp(record, l->text, used) != 0)
		set_line(i, record, used);
}

static void handle_input(struct screen_input *in)
{
	static struct line_command commands[PAGE];
	char text[COLUMNS + 1];
	int row, column, given = 0;

	command_cursor = in->row < FIRST_ROW;
	cursor_line = first + in->row - FIRST_ROW;
	cursor_column = in->column >= TEXT_COLUMN
		? left + in->column - TEXT_COLUMN : left;
	while (screen_next(in, &row, &column, text, sizeof(text))) {
		int i = first + row - FIRST_ROW;

		if (row == 1)
			format(command, sizeof(command), "%s", text);
		if (row < FIRST_ROW || row >= FIRST_ROW + PAGE || i >= count)
			continue;
		if (column == TEXT_COLUMN) {
			change_text(i, text);
		} else if (column == 1) {
			int end = in->row == row && in->column > 1 &&
				  in->column < TEXT_COLUMN
				? in->column - 1 : 0;

			if (parse_prefix(i, text, end, &commands[given]))
				given++;
			else
				format(message, sizeof(message),
				       "Line command not understood: %s",
				       text);
		}
	}
	/* First those that only mark a place, then changes, from below. */
	for (int i = 0; i < given; i++) {
		char letter = commands[i].letter;

		if (letter == 'C' || letter == 'M' ||
		    (!commands[i].pair && (letter == 'A' || letter == 'B'))) {
			run_line_command(&commands[i]);
			commands[i].letter = '\0';
		}
	}
	for (int i = given - 1; i >= 0; i--)
		if (commands[i].letter)
			run_line_command(&commands[i]);
	copy_or_move();
}

static void handle_key(int key)
{
	switch (key) {
	case KEY_PF1:
		show_help();
		break;
	case KEY_PF(3):
		finished = !changed || save();
		break;
	case KEY_PF(5):
		command_cursor = !find_next(true);
		break;
	case KEY_PF(7):
		first = first > PAGE - 1 ? first - (PAGE - 1) : 0;
		break;
	case KEY_PF(8):
		if (first + PAGE - 1 < count)
			first += PAGE - 1;
		break;
	case KEY_PF(10):
		left = left > WIDTH / 2 ? left - WIDTH / 2 : 0;
		break;
	case KEY_PF(11):
		if (left + WIDTH < RECORD_MAX)
			left += WIDTH / 2;
		break;
	default:
		break;
	}
	if (first >= count && count > 0)
		first = count - 1;
}

/* COMMAND has made the name complete. */
int program(const char *parameter)
{
	static struct screen_input in;
	long result;

	if (!parameter[0] || strlen(parameter) >= sizeof(name)) {
		say("Usage: EDIT dataset");
		return 8;
	}
	format(name, sizeof(name), "%s", parameter);
	make_upper(name);
	lines = getmain(LINES_MAX * sizeof(*lines));
	if (!lines) {
		say("EDIT: %s", error_text(-E_LIMIT));
		return 12;
	}
	reset();
	result = load();
	if (result < 0) {
		say("%s: %s", name, error_text(result));
		return 8;
	}
	if (count == 0) {		/* somewhere to begin typing */
		open_gap(0, 1);
		changed = false;
		cursor_line = 0;
	}
	while (!finished) {
		show();
		in.latin = latin;
		result = screen_read(&in);
		if (result == -E_ARGUMENT) {
			say("EDIT needs a 3270 terminal. Use INPUT here");
			return 8;
		}
		if (result < 0)
			return 12;
		handle_input(&in);
		run_command();
		handle_key(in.key);
		if (count == 0)
			open_gap(0, 1);
	}
	screen_end();
	if (message[0])
		say("%s: %s", name, message);
	else
		say("%s was not changed", name);
	return 0;
}

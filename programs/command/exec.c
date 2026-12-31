/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * EXEC, the command language.
 *
 * Every line is a statement: a control word that is handled here, or a
 * command. Variables are replaced just before a line runs. A statement
 * can also be passed over without running it, which is how the branch
 * not taken and the body of a finished loop are skipped.
 */
#include "command.h"

#define VARIABLES_MAX	64
#define VARIABLE_NAME	16
#define LINES_MAX	2000
#define DEPTH_MAX	10

struct variable {
	char name[VARIABLE_NAME + 1];
	char value[LINE_MAX];
};

struct script {
	const char *name;
	char *text, **line;
	int count;
	struct variable *variables;
	bool continue_on_error;
	bool stop;		/* EXIT, or an error */
	int code;		/* to return */
};

static int last_code;		/* &RC */
static bool command_ran;
static int depth;

static int statement(struct script *s, int i, const char *text, bool run);

/* ---- Text ------------------------------------------------------------ */

static const char *skip_blanks(const char *p)
{
	while (*p == ' ' || *p == '\t')
		p++;
	return p;
}

/*
 * Copy the next word, which may be in quotes, and step past it. A
 * doubled quote inside quotes stands for one.
 */
static bool next_word(const char **from, char *to, size_t size, bool unquote)
{
	const char *p = skip_blanks(*from);
	bool quoted = false;
	size_t length = 0;

	if (!*p)
		return false;
	for (; *p && (quoted || (*p != ' ' && *p != '\t')); p++) {
		if (*p == '\'') {
			if (quoted && p[1] == '\'') {
				if (!unquote && length + 1 < size)
					to[length++] = '\'';
				p++;
			} else {
				quoted = !quoted;
				if (unquote)
					continue;
			}
		}
		if (length + 1 < size)
			to[length++] = *p;
	}
	to[length] = '\0';
	*from = p;
	return true;
}

/* Split a line in place, removing quotes. */
int split_words(char *line, char **word, int max)
{
	char copy[LINE_MAX];
	const char *p = copy;
	int count = 0;

	format(copy, sizeof(copy), "%s", line);
	/* The words with their zeros never take more room than the line. */
	while (count < max && next_word(&p, line, LINE_MAX, true)) {
		word[count++] = line;
		line += strlen(line) + 1;
	}
	return count;
}

/* Is the next word this one? If so, step past it. */
static bool take_word(const char **from, const char *wanted)
{
	const char *p = *from;
	char word[LINE_MAX];

	if (!next_word(&p, word, sizeof(word), false))
		return false;
	make_upper(word);
	if (strcmp(word, wanted) != 0)
		return false;
	*from = skip_blanks(p);
	return true;
}

/* ---- Variables ------------------------------------------------------- */

static struct variable *find_variable(struct script *s, const char *name)
{
	for (int i = 0; i < VARIABLES_MAX; i++)
		if (strcmp(s->variables[i].name, name) == 0)
			return &s->variables[i];
	return NULL;
}

static int script_error(struct script *s, int i, const char *what,
			const char *detail)
{
	if (s->name)
		say("%s line %d: %s%s", s->name, i + 1, what, detail);
	else
		say("%s%s", what, detail);
	s->stop = true;
	s->code = RC_SEVERE;
	return RC_SEVERE;
}

static bool set_variable(struct script *s, int i, const char *name,
			 const char *value)
{
	char upper_name[LINE_MAX];
	struct variable *v;

	format(upper_name, sizeof(upper_name), "%s", name);
	make_upper(upper_name);
	for (const char *p = upper_name; *p; p++)
		if (!((*p >= 'A' && *p <= 'Z') || *p == '_' ||
		      (*p >= '0' && *p <= '9' && p != upper_name))) {
			script_error(s, i, "not a variable name: ", name);
			return false;
		}
	if (!name[0] || strlen(name) > VARIABLE_NAME) {
		script_error(s, i, "not a variable name: ", name);
		return false;
	}
	v = find_variable(s, upper_name);
	if (!v)
		v = find_variable(s, "");
	if (!v) {
		script_error(s, i, "too many variables", "");
		return false;
	}
	format(v->name, sizeof(v->name), "%s", upper_name);
	format(v->value, sizeof(v->value), "%s", value);
	return true;
}

static bool variable_value(struct script *s, const char *name, char *to,
			   size_t size)
{
	struct variable *v = find_variable(s, name);
	char now[20];

	if (name[0] && v) {
		format(to, size, "%s", v->value);
	} else if (strcmp(name, "RC") == 0) {
		format(to, size, "%d", last_code);
	} else if (strcmp(name, "USER") == 0) {
		format(to, size, "%s", user);
	} else if (strcmp(name, "DATE") == 0 || strcmp(name, "TIME") == 0) {
		format_time(now, clock_now());
		now[10] = '\0';
		format(to, size, "%s", *name == 'D' ? now : now + 11);
	} else {
		return false;
	}
	return true;
}

/* Replace &NAME and &(NAME) by their values, and && by &. */
static bool substitute(struct script *s, int i, const char *from, char *to,
		       size_t size)
{
	size_t length = 0;

	while (*from) {
		char name[LINE_MAX], value[LINE_MAX];
		bool bracket;
		size_t n = 0;

		if (*from != '&') {
			if (length + 1 < size)
				to[length++] = *from;
			from++;
			continue;
		}
		if (*++from == '&') {
			if (length + 1 < size)
				to[length++] = '&';
			from++;
			continue;
		}
		bracket = *from == '(';
		if (bracket)
			from++;
		while ((upper(*from) >= 'A' && upper(*from) <= 'Z') ||
		       (*from >= '0' && *from <= '9') || *from == '_') {
			if (n + 1 < sizeof(name))
				name[n++] = upper(*from);
			from++;
		}
		name[n] = '\0';
		if (bracket && *from == ')')
			from++;
		if (!variable_value(s, name, value, sizeof(value))) {
			script_error(s, i, "no variable called &", name);
			return false;
		}
		length += format(to + length, size - length, "%s", value);
	}
	to[length] = '\0';
	return true;
}

/* The next word with its variables replaced and quotes removed */
static bool next_value(struct script *s, int i, const char **from, char *to)
{
	char raw[LINE_MAX], plain[LINE_MAX];
	const char *p = plain;

	if (!next_word(from, raw, sizeof(raw), false) ||
	    !substitute(s, i, raw, plain, sizeof(plain)))
		return false;
	/* Only quotes that were written in the script count as quotes. */
	if (raw[0] == '\'')
		next_word(&p, to, LINE_MAX, true);
	else
		memcpy(to, plain, strlen(plain) + 1);
	return true;
}

/* ---- Conditions and arithmetic --------------------------------------- */

static int compare_text(const char *a, const char *b)
{
	for (; *a && upper(*a) == upper(*b); a++, b++)
		;
	return (unsigned char)upper(*a) - (unsigned char)upper(*b);
}

/* left operator right [AND|OR left operator right ...] */
static bool condition(struct script *s, int i, const char *text)
{
	char left[LINE_MAX], op[LINE_MAX], right[LINE_MAX], join[LINE_MAX];
	bool result = false, first = true, one;
	long a, b;
	int c;

	do {
		if (!next_value(s, i, &text, left) ||
		    !next_word(&text, op, sizeof(op), false) ||
		    !next_value(s, i, &text, right)) {
			if (!s->stop)
				script_error(s, i, "a condition needs two "
					     "values and an operator", "");
			return false;
		}
		if (parse_number(left, &a) && parse_number(right, &b))
			c = a < b ? -1 : a > b;
		else
			c = compare_text(left, right);
		if (strcmp(op, "=") == 0)
			one = c == 0;
		else if (strcmp(op, "<>") == 0)
			one = c != 0;
		else if (strcmp(op, "<") == 0)
			one = c < 0;
		else if (strcmp(op, ">") == 0)
			one = c > 0;
		else if (strcmp(op, "<=") == 0)
			one = c <= 0;
		else if (strcmp(op, ">=") == 0)
			one = c >= 0;
		else {
			script_error(s, i, "not a comparison: ", op);
			return false;
		}
		result = first ? one : join[0] == 'A' ? result && one
						      : result || one;
		first = false;
		if (!next_word(&text, join, sizeof(join), false))
			return result;
		make_upper(join);
	} while (strcmp(join, "AND") == 0 || strcmp(join, "OR") == 0);
	script_error(s, i, "expected AND or OR, not ", join);
	return false;
}

/* If text is numbers joined by + - * /, work it out from left to right. */
static bool arithmetic(const char *text, long *result)
{
	char word[LINE_MAX], op;
	long value;

	if (!next_word(&text, word, sizeof(word), false) ||
	    !parse_number(word, result))
		return false;
	while (next_word(&text, word, sizeof(word), false)) {
		op = word[0];
		if (word[1] || !next_word(&text, word, sizeof(word), false) ||
		    !parse_number(word, &value))
			return false;
		if (op == '+')
			*result += value;
		else if (op == '-')
			*result -= value;
		else if (op == '*')
			*result *= value;
		else if (op == '/' && value != 0)
			*result /= value;
		else
			return false;
	}
	return true;
}

/* ---- Commands -------------------------------------------------------- */

static int run_script(const char *dataset, const char *name,
		      const char *parameter);

/* Look for a script or program in a user's libraries. */
static bool find_dataset(const char *owner, const char *library,
			 const char *name, char *full)
{
	struct dataset_info info;

	if (strlen(name) > MEMBER_NAME_MAX)
		return false;
	format(full, FULL_NAME_SIZE, "%s.%s(%s)", owner, library, name);
	return dataset_info(full, &info) == 0;
}

static int run_program(const char *dataset, const char *name,
		       const char *parameter)
{
	ecb_t ended;
	long task = task_attach(dataset, parameter, &ended);
	uint32_t code;

	if (task < 0)
		return fail(name, task);
	code = wait_for(&ended);
	if (!(code & ECB_ABENDED))
		return (int)code;
	if (SYSTEM_CODE(code) == 0x13e)
		say("%s was cancelled", name);
	else if (SYSTEM_CODE(code))
		say("%s failed: abend S%03x", name, SYSTEM_CODE(code));
	else
		say("%s failed: abend U%04u", name, USER_CODE(code));
	return RC_SEVERE;
}

/* Run one command whose variables have been replaced. */
static int run_command(const char *text)
{
	char line[LINE_MAX], name[LINE_MAX], full[FULL_NAME_SIZE];
	char *word[WORDS_MAX];
	const char *rest = text;
	int number, count;

	if (!next_word(&rest, name, sizeof(name), true))
		return last_code;
	rest = skip_blanks(rest);
	make_upper(name);
	format(line, sizeof(line), "%s", text);
	count = split_words(line, word, WORDS_MAX);

	if (find_builtin(name, FIND_EXACT, &number))
		return run_builtin(number, count, word);
	if (find_dataset(user, "EXEC", name, full))
		return run_script(full, name, rest);
	if (find_dataset(user, "PROGRAMS", name, full))
		return run_program(full, name, rest);
	if (find_dataset("SYSTEM", "EXEC", name, full))
		return run_script(full, name, rest);
	if (find_dataset("SYSTEM", "PROGRAMS", name, full))
		return run_program(full, name, rest);
	if (find_builtin(name, FIND_SHORT, &number))
		return run_builtin(number, count, word);

	/* RUN and EXEC take the name of any dataset. */
	if (strcmp(name, "RUN") == 0 || strcmp(name, "EXEC") == 0) {
		char typed[LINE_MAX];

		if (!next_word(&rest, typed, sizeof(typed), true)) {
			say("Usage: %s dataset [parameter]", name);
			return RC_ERROR;
		}
		if (!complete_name(typed, full))
			return fail(typed, -E_NAME);
		rest = skip_blanks(rest);
		return name[0] == 'R' ? run_program(full, full, rest)
				      : run_script(full, full, rest);
	}
	say("%s: no such command. HELP lists them", name);
	return RC_ERROR;
}

/* ---- Statements ------------------------------------------------------ */

/* Run or pass over lines up to END; returns its number. */
static int block(struct script *s, int i, bool run)
{
	while (i < s->count) {
		const char *text = skip_blanks(s->line[i]);

		if (take_word(&text, "END"))
			return i;
		i = statement(s, i, s->line[i], run && !s->stop);
	}
	if (!s->stop)
		script_error(s, i - 1, "DO without END", "");
	return i;
}

/* DO | DO variable = from TO to | DO WHILE condition */
static int do_statement(struct script *s, int i, const char *text, bool run)
{
	char name[LINE_MAX], value[LINE_MAX];
	const char *test = NULL;
	long from = 1, to = 1;
	int end;

	name[0] = '\0';
	if (!run || !*text)
		return block(s, i + 1, run) + 1;
	if (take_word(&text, "WHILE")) {
		test = text;
	} else if (!next_word(&text, name, sizeof(name), false) ||
		   !take_word(&text, "=") ||
		   !next_value(s, i, &text, value) ||
		   !parse_number(value, &from) || !take_word(&text, "TO") ||
		   !next_value(s, i, &text, value) ||
		   !parse_number(value, &to)) {
		if (!s->stop)
			script_error(s, i, "expected DO name = number TO "
				     "number, or DO WHILE condition", "");
		return block(s, i + 1, false) + 1;
	}
	end = block(s, i + 1, false);
	for (; !s->stop; from++) {
		if (test ? !condition(s, i, test) : from > to)
			break;
		if (!test) {
			format(value, sizeof(value), "%ld", from);
			if (!set_variable(s, i, name, value))
				break;
		}
		block(s, i + 1, true);
	}
	return end + 1;
}

/* IF condition THEN statement, and perhaps ELSE statement after it */
static int if_statement(struct script *s, int i, const char *text, bool run)
{
	char test[LINE_MAX], word[LINE_MAX];
	const char *p = text, *before;
	bool yes = false, found = false;
	int next;

	do {
		before = p;
		found = take_word(&p, "THEN");
	} while (!found && next_word(&p, word, sizeof(word), false));
	if (!found) {
		script_error(s, i, "IF without THEN", "");
		return i + 1;
	}
	if (run) {
		format(test, sizeof(test), "%s", text);
		test[before - text < LINE_MAX ? before - text : 0] = '\0';
		yes = condition(s, i, test);
		run = !s->stop;
	}
	next = statement(s, i, p, run && yes);
	for (i = next; i < s->count; i++) {
		p = skip_blanks(s->line[i]);
		if (*p && *p != '*')
			break;
	}
	if (i < s->count && take_word(&p, "ELSE"))
		return statement(s, i, p, run && !yes && !s->stop);
	return next;
}

static void control_or_command(struct script *s, int i, const char *text)
{
	char name[LINE_MAX], value[LINE_MAX];
	long number;

	if (take_word(&text, "SET")) {
		if (!next_word(&text, name, sizeof(name), false) ||
		    !take_word(&text, "=")) {
			script_error(s, i, "expected SET name = value", "");
			return;
		}
		if (*text == '\'') {
			if (!next_value(s, i, &text, value))
				return;
		} else {
			if (!substitute(s, i, text, value, sizeof(value)))
				return;
			if (arithmetic(value, &number))
				format(value, sizeof(value), "%ld", number);
		}
		set_variable(s, i, name, value);
		return;
	}
	if (take_word(&text, "SAY")) {
		if (*text == '\'' ? next_value(s, i, &text, value)
				  : substitute(s, i, text, value,
					       sizeof(value)))
			say("%s", value[0] ? value : " ");
		return;
	}
	if (take_word(&text, "ASK")) {
		if (!next_word(&text, name, sizeof(name), false)) {
			script_error(s, i, "expected ASK name question", "");
			return;
		}
		if (!substitute(s, i, skip_blanks(text), value,
				sizeof(value)))
			return;
		say("%s", value[0] ? value : name);
		read_line(value, sizeof(value));
		set_variable(s, i, name, value);
		return;
	}
	if (take_word(&text, "EXIT")) {
		s->stop = true;
		s->code = 0;
		if (!substitute(s, i, text, value, sizeof(value)) || !value[0])
			return;
		if (parse_number(value, &number))
			s->code = (int)number;
		else
			script_error(s, i, "not a number: ", value);
		return;
	}
	if (take_word(&text, "ON")) {
		if (take_word(&text, "ERROR")) {
			if (take_word(&text, "CONTINUE")) {
				s->continue_on_error = true;
				return;
			}
			if (take_word(&text, "STOP")) {
				s->continue_on_error = false;
				return;
			}
		}
		script_error(s, i, "expected ON ERROR CONTINUE or STOP", "");
		return;
	}
	if (!substitute(s, i, text, value, sizeof(value)))
		return;
	last_code = run_command(value);
	command_ran = true;
	if (last_code >= RC_ERROR && s->name && !s->continue_on_error &&
	    !s->stop) {
		say("%s stopped at line %d with return code %d", s->name,
		    i + 1, last_code);
		s->stop = true;
		s->code = last_code;
	}
	if (logged_off)
		s->stop = true;
}

/* Handle one statement; returns the number of the line after it. */
static int statement(struct script *s, int i, const char *text, bool run)
{
	text = skip_blanks(text);
	if (!*text || *text == '*')
		return i + 1;
	if (take_word(&text, "DO"))
		return do_statement(s, i, text, run);
	if (take_word(&text, "IF"))
		return if_statement(s, i, text, run);
	if (run) {
		const char *p = text;

		if (take_word(&p, "ELSE"))
			script_error(s, i, "ELSE without IF", "");
		else if (take_word(&p, "END"))
			script_error(s, i, "END without DO", "");
		else if (!take_word(&p, "PARM"))
			control_or_command(s, i, text);
	}
	return i + 1;
}

static int run_all(struct script *s)
{
	int i = 0;

	s->variables = getmain(VARIABLES_MAX * sizeof(struct variable));
	if (!s->variables)
		return fail("EXEC", -E_LIMIT);
	while (i < s->count && !s->stop)
		i = statement(s, i, s->line[i], true);
	freemain(s->variables);
	return s->code;
}

/* ---- Scripts --------------------------------------------------------- */

/* Read a script. Each line gets a final zero. */
static long load_script(const char *dataset, struct script *s)
{
	struct dataset_info info;
	long length = 0, result = dataset_info(dataset, &info);
	char *to;
	int d;

	if (result < 0)
		return result;
	if (info.records > LINES_MAX || info.size > 1000000 ||
	    info.format == FORMAT_STREAM)
		return -E_ARGUMENT;
	d = dataset_open(dataset, OPEN_INPUT, 0, 0);
	if (d < 0)
		return d;
	s->text = getmain(info.size + info.records + 1);
	s->line = getmain((info.records + 1) * sizeof(char *));
	if (!s->text || !s->line) {
		dataset_close(d, false);
		return -E_LIMIT;
	}
	for (to = s->text; s->count < (int)info.records; s->count++) {
		length = get_record(d, to, RECORD_MAX);
		if (length < 0)
			break;
		s->line[s->count] = to;
		to += length;
		*to++ = '\0';
	}
	dataset_close(d, false);
	return length < 0 ? length : 0;
}

/* Give the words of the parameter to the names after PARM. */
static bool set_parameters(struct script *s, const char *parameter)
{
	char name[LINE_MAX], next[LINE_MAX], value[LINE_MAX];
	const char *text;
	bool more;
	int i;

	for (i = 0; i < s->count; i++) {
		text = skip_blanks(s->line[i]);
		if (!*text || *text == '*')
			continue;
		if (!take_word(&text, "PARM"))
			return true;
		more = next_word(&text, name, sizeof(name), false);
		while (more) {
			more = next_word(&text, next, sizeof(next), false);
			value[0] = '\0';
			if (more)
				next_word(&parameter, value, sizeof(value),
					  true);
			else	/* the last one gets all that is left */
				format(value, sizeof(value), "%s",
				       skip_blanks(parameter));
			if (!set_variable(s, i, name, value))
				return false;
			memcpy(name, next, sizeof(name));
		}
		return true;
	}
	return true;
}

static int run_script(const char *dataset, const char *name,
		      const char *parameter)
{
	struct script s = { .name = name };
	long result;
	int i = 0;

	if (depth == DEPTH_MAX) {
		say("%s: scripts are nested more than %d deep", name,
		    DEPTH_MAX);
		return RC_SEVERE;
	}
	depth++;
	result = load_script(dataset, &s);
	s.variables = getmain(VARIABLES_MAX * sizeof(struct variable));
	if (result == 0 && !s.variables)
		result = -E_LIMIT;
	if (result < 0) {
		s.code = fail(name, result);
	} else if (set_parameters(&s, parameter)) {
		while (i < s.count && !s.stop)
			i = statement(&s, i, s.line[i], true);
	}
	if (s.variables)
		freemain(s.variables);
	if (s.line)
		freemain(s.line);
	if (s.text)
		freemain(s.text);
	depth--;
	return s.code;
}

int run_line(const char *typed)
{
	char line[LINE_MAX], *lines[1] = { line };
	struct script s = { .line = lines, .count = 1 };
	int code;

	format(line, sizeof(line), "%s", typed);
	command_ran = false;
	code = run_all(&s);
	return code ? code : command_ran ? last_code : 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * SPOOL: the service that runs batch jobs and prints.
 *
 * Requests are text: a word, then what it needs.
 *     SUBMIT command           reply: the job's number
 *     JOBS                     reply: a line for each job
 *     CANCEL number
 *     PRINT title              reply: a number for the next two
 *     DATA number              then records, each with its length first
 *     END number
 *
 * What waits is kept in SYSTEM.JOBS, so it is still there after an IPL:
 * Jnnnnn holds a job and Pnnnnn something to print.
 */
#include <tims/tims.h>

#define JOBS_MAX	64
#define PER_USER	16
#define SLOTS		3		/* jobs that run at once */
#define LINES_AT_ONCE	50

enum state { UNUSED, WAITING, RUNNING, RECEIVING, TO_PRINT, PRINTING };

struct job {
	enum state state;
	int number;
	char user[9];
	unsigned int privileges;
	char text[200];			/* the command, or a title */
	int session;			/* while it runs */
	bool cancelled;
	int dataset;			/* while it is received or printed */
	ecb_t ended;
};

static struct job jobs[JOBS_MAX];
static int last_number;
static char buffer[MESSAGE_MAX + 1], reply[MESSAGE_MAX], record[RECORD_MAX];

static void member_name(const struct job *job, char *name)
{
	format(name, FULL_NAME_SIZE, "SYSTEM.JOBS(%c%05d)",
	       job->state == WAITING || job->state == RUNNING ? 'J' : 'P',
	       job->number);
}

/* Numbers go on after an IPL, so that no job's output replaces another's. */
static void save_number(void)
{
	char line[8];
	int d = dataset_open("SYSTEM.JOBS(NUMBER)", OPEN_OUTPUT, 0, 0);

	if (d < 0)
		return;
	put_record(d, line, format(line, sizeof(line), "%d", last_number));
	dataset_close(d, true);
}

static void load_number(void)
{
	int d = dataset_open("SYSTEM.JOBS(NUMBER)", OPEN_INPUT, 0, 0);
	char line[8];
	long length, number;

	if (d < 0)
		return;
	length = get_record(d, line, sizeof(line) - 1);
	dataset_close(d, false);
	line[length > 0 && length < 8 ? length : 0] = '\0';
	if (parse_number(line, &number))
		last_number = (int)number;
}

static struct job *new_job(const struct received *r)
{
	struct job *job = NULL;
	int mine = 0;

	for (int i = 0; i < JOBS_MAX; i++)
		if (jobs[i].state == UNUSED)
			job = job ? job : &jobs[i];
		else if (strcmp(jobs[i].user, r->user) == 0)
			mine++;
	if (!job || mine >= PER_USER)
		return NULL;
	memset(job, 0, sizeof(*job));
	last_number = last_number % 99999 + 1;
	job->number = last_number;
	save_number();
	memcpy(job->user, r->user, sizeof(job->user));
	job->privileges = r->privileges;
	return job;
}

/* ---- Jobs ------------------------------------------------------------ */

/* Records: user, privileges, state, command. */
static long save_job(const struct job *job)
{
	char name[FULL_NAME_SIZE], line[256];
	size_t length;
	long result;
	int d;

	member_name(job, name);
	d = dataset_open(name, OPEN_OUTPUT, FORMAT_VARIABLE, 0);
	if (d < 0)
		return d;
	length = format(line, sizeof(line), "%s %u %s", job->user,
			job->privileges,
			job->state == RUNNING ? "RUNNING" : "WAITING");
	result = put_record(d, line, length);
	if (result == 0)
		result = put_record(d, job->text, strlen(job->text));
	return dataset_close(d, result == 0) < 0 ? -E_IO : result;
}

static void forget(struct job *job)
{
	char name[FULL_NAME_SIZE];

	member_name(job, name);
	dataset_delete(name);
	job->state = UNUSED;
}

static void start_jobs(void)
{
	char parameter[PARAMETER_SIZE], name[9];
	int running = 0;

	for (int i = 0; i < JOBS_MAX; i++)
		running += jobs[i].state == RUNNING;
	while (running < SLOTS) {
		struct job *next = NULL;
		struct job_request request = { .program = NULL };

		for (int i = 0; i < JOBS_MAX; i++)
			if (jobs[i].state == WAITING &&
			    (!next || jobs[i].number < next->number))
				next = &jobs[i];
		if (!next)
			return;
		memset(&request, 0, sizeof(request));
		format(name, sizeof(name), "J%05d", next->number);
		memcpy(request.name, name, sizeof(name));
		memcpy(request.user, next->user, sizeof(next->user));
		request.privileges = next->privileges;
		format(parameter, sizeof(parameter), "%s %s", name,
		       next->text);
		request.parameter = parameter;
		request.ecb = &next->ended;
		next->ended = 0;
		next->state = RUNNING;
		save_job(next);
		next->session = (int)SVC(SVC_JOBSTART, &request, 0, 0);
		if (next->session < 0) {
			format(parameter, sizeof(parameter),
			       "Job %s could not be started", name);
			SVC(SVC_NOTIFY, next->user, parameter, 0);
			forget(next);
			continue;
		}
		running++;
	}
}

static void finish_job(struct job *job)
{
	uint32_t code = job->ended & ECB_CODE;
	char text[121];

	if (!(code & ECB_ABENDED))
		format(text, sizeof(text), "Job J%05d ended with return code "
		       "%d", job->number, (int)code);
	else if (SYSTEM_CODE(code) == 0x13e)
		format(text, sizeof(text), "Job J%05d was cancelled",
		       job->number);
	else
		format(text, sizeof(text), "Job J%05d failed: abend S%03x",
		       job->number, SYSTEM_CODE(code));
	SVC(SVC_NOTIFY, job->user, text, 0);
	forget(job);
}

/* ---- Printing -------------------------------------------------------- */

static struct job *next_to_print(void)
{
	struct job *next = NULL;

	for (int i = 0; i < JOBS_MAX; i++) {
		if (jobs[i].state == PRINTING)
			return &jobs[i];
		if (jobs[i].state == TO_PRINT &&
		    (!next || jobs[i].number < next->number))
			next = &jobs[i];
	}
	return next;
}

/* Print a little of the next thing. False if there is nothing to do. */
static bool print_some(void)
{
	static bool no_printer;
	struct job *job = no_printer ? NULL : next_to_print();
	char name[FULL_NAME_SIZE], line[133], now[20];
	long length, result = 0;

	if (!job)
		return false;
	if (job->state == TO_PRINT) {
		format_time(now, clock_now());
		length = (long)format(line, sizeof(line), "%s   %s   %s UTC",
				      job->user, job->text, now);
		result = SVC(SVC_PRINT, line, length, 1);
		if (result == -E_NOT_FOUND) {
			no_printer = true;	/* keep it for next time */
			return false;
		}
		SVC(SVC_PRINT, "", 0, 0);
		member_name(job, name);
		job->dataset = dataset_open(name, OPEN_INPUT, 0, 0);
		get_record(job->dataset, record, sizeof(record));
		job->state = PRINTING;
	}
	for (int i = 0; i < LINES_AT_ONCE && result >= 0; i++) {
		length = get_record(job->dataset, record, sizeof(record));
		if (length < 0) {
			dataset_close(job->dataset, false);
			forget(job);
			return true;
		}
		for (long at = 0; result >= 0; at += 132) {
			long part = length - at < 132 ? length - at : 132;

			result = SVC(SVC_PRINT, record + at, part, 0);
			if (at + part >= length)
				break;
		}
	}
	if (result < 0) {
		dataset_close(job->dataset, false);
		job->state = TO_PRINT;
		no_printer = true;
	}
	return true;
}

/* ---- Requests -------------------------------------------------------- */

static const char *after_word(const char *text, const char *word)
{
	size_t length = strlen(word);

	if (memcmp(text, word, length) != 0 ||
	    (text[length] != ' ' && text[length] != '\0'))
		return NULL;
	return text[length] ? text + length + 1 : text + length;
}

/* A user's own job, or any job for an operator */
static struct job *find_job(const struct received *r, const char *text)
{
	long number;

	if (*text == 'J' || *text == 'j')
		text++;
	if (!parse_number(text, &number))
		return NULL;
	for (int i = 0; i < JOBS_MAX; i++)
		if (jobs[i].state != UNUSED && jobs[i].number == number &&
		    (strcmp(jobs[i].user, r->user) == 0 ||
		     r->privileges & PRIVILEGE_OPERATOR))
			return &jobs[i];
	return NULL;
}

static long submit(const struct received *r, const char *command)
{
	struct job *job;
	long result;

	if (!command[0] || strlen(command) >= sizeof(job->text))
		return -E_ARGUMENT;
	job = new_job(r);
	if (!job)
		return -E_LIMIT;
	memcpy(job->text, command, strlen(command) + 1);
	job->state = WAITING;
	result = save_job(job);
	if (result < 0) {
		job->state = UNUSED;
		return result;
	}
	return (long)format(reply, sizeof(reply), "J%05d", job->number);
}

static long list(const struct received *r)
{
	static const char *const states[] = {
		"", "WAITING", "RUNNING", "RECEIVING", "TO PRINT", "PRINTING"
	};
	size_t length = 0;

	for (int i = 0; i < JOBS_MAX; i++) {
		const struct job *j = &jobs[i];

		if (j->state == UNUSED ||
		    (strcmp(j->user, r->user) != 0 &&
		     !(r->privileges & PRIVILEGE_OPERATOR)))
			continue;
		length += format(reply + length, 80, "%c%05d  %-8s %-9s ",
				 j->state <= RUNNING ? 'J' : 'P', j->number,
				 j->user, states[j->state]);
		length += format(reply + length, 50, "%s", j->text);
		reply[length++] = '\n';
		if (length > sizeof(reply) - 140)
			break;
	}
	return (long)length;
}

static long cancel(const struct received *r, const char *text)
{
	struct job *job = find_job(r, text);

	if (!job)
		return -E_NOT_FOUND;
	if (job->state == RUNNING) {
		job->cancelled = true;
		return SVC(SVC_JOBKILL, job->session, 0, 0);
	}
	if (job->state != WAITING && job->state != TO_PRINT)
		return -E_BUSY;
	forget(job);
	return 0;
}

static long print_begin(const struct received *r, const char *title)
{
	char name[FULL_NAME_SIZE];
	struct job *job;

	/* Anything the same user left unfinished was abandoned. */
	for (int i = 0; i < JOBS_MAX; i++)
		if (jobs[i].state == RECEIVING &&
		    strcmp(jobs[i].user, r->user) == 0) {
			dataset_close(jobs[i].dataset, false);
			jobs[i].state = UNUSED;
		}
	job = new_job(r);
	if (!job)
		return -E_LIMIT;
	format(job->text, sizeof(job->text), "%s", title);
	job->state = RECEIVING;
	member_name(job, name);
	job->dataset = dataset_open(name, OPEN_OUTPUT, FORMAT_VARIABLE, 0);
	if (job->dataset < 0) {
		job->state = UNUSED;
		return job->dataset;
	}
	/* The first record is for us, in case of an IPL before printing. */
	format(record, sizeof(record), "%s %s", job->user, job->text);
	put_record(job->dataset, record, strlen(record));
	return (long)format(reply, sizeof(reply), "%d", job->number);
}

static long print_data(const struct received *r, const char *text)
{
	struct job *job;
	char number[8];
	size_t at = 0, length;
	long result = 0;

	for (; at < 7 && text[at] && text[at] != ' '; at++)
		number[at] = text[at];
	number[at] = '\0';
	job = find_job(r, number);
	if (!job || job->state != RECEIVING)
		return -E_NOT_FOUND;
	text += at + 1;
	length = r->length - (size_t)(text - buffer);
	for (at = 0; at + 2 <= length && result == 0; ) {
		size_t part = (size_t)((unsigned char)text[at] << 8 |
				       (unsigned char)text[at + 1]);

		if (part > length - at - 2)
			return -E_ARGUMENT;
		result = put_record(job->dataset, text + at + 2, part);
		at += 2 + part;
	}
	return result;
}

static long print_end(const struct received *r, const char *text)
{
	struct job *job = find_job(r, text);
	long result;

	if (!job || job->state != RECEIVING)
		return -E_NOT_FOUND;
	result = dataset_close(job->dataset, true);
	job->state = result < 0 ? UNUSED : TO_PRINT;
	return result;
}

static long handle(const struct received *r)
{
	const char *rest;

#ifdef TEST_CRASH
	if (after_word(buffer, "CRASH"))
		*(volatile char *)0 = 1;
#endif
	if ((rest = after_word(buffer, "SUBMIT")))
		return submit(r, rest);
	if (after_word(buffer, "JOBS"))
		return list(r);
	if ((rest = after_word(buffer, "CANCEL")))
		return cancel(r, rest);
	if ((rest = after_word(buffer, "PRINT")))
		return print_begin(r, rest);
	if ((rest = after_word(buffer, "DATA")))
		return print_data(r, rest);
	if ((rest = after_word(buffer, "END")))
		return print_end(r, rest);
	return -E_ARGUMENT;
}

/* ---- Start ------------------------------------------------------------ */

/* Take the next word of a line, which is changed. */
static char *word(char **line)
{
	char *start = *line, *p = start;

	while (*p && *p != ' ')
		p++;
	*line = *p ? p + 1 : p;
	*p = '\0';
	return start;
}

/* Bring back what waited when the system went down. */
static void recover(void)
{
	static char lines[2][256];
	struct dataset_info info;
	char *p, *privileges, *state;
	long length, number;
	int count = 0;

	format(info.name, sizeof(info.name), "SYSTEM.JOBS");
	while (dataset_next(info.name, &info) == 0 &&
	       memcmp(info.name, "SYSTEM.JOBS(", 12) == 0 &&
	       count < JOBS_MAX) {
		struct job *job = &jobs[count];
		int d = dataset_open(info.name, OPEN_INPUT, 0, 0);

		lines[0][0] = lines[1][0] = '\0';
		for (int i = 0; i < 2; i++) {
			length = get_record(d, lines[i], sizeof(lines[i]) - 1);
			if (length > (long)sizeof(lines[i]) - 1)
				length = sizeof(lines[i]) - 1;
			lines[i][length > 0 ? length : 0] = '\0';
		}
		dataset_close(d, false);
		format(record, 6, "%s", info.name + 13);
		if (!parse_number(record, &number))
			continue;
		memset(job, 0, sizeof(*job));
		job->number = (int)number;
		if (job->number > last_number)
			last_number = job->number;
		p = lines[0];
		format(job->user, sizeof(job->user), "%s", word(&p));
		if (info.name[12] == 'P') {
			format(job->text, sizeof(job->text), "%s", p);
			job->state = TO_PRINT;
			count++;
			continue;
		}
		privileges = word(&p);
		state = word(&p);
		if (parse_number(privileges, &number))
			job->privileges = (unsigned int)number;
		format(job->text, sizeof(job->text), "%s", lines[1]);
		if (strcmp(state, "RUNNING") == 0) {
			/* Only we were restarted, and it still runs? */
			format(record, sizeof(record), "J%05d", job->number);
			job->session = (int)SVC(SVC_JOBWATCH, record,
						&job->ended, 0);
			if (job->session > 0) {
				job->state = RUNNING;
				count++;
				continue;
			}
			/* Doing half of it again could do harm. */
			say("Job J%05d of %s was interrupted", job->number,
			    job->user);
			dataset_delete(info.name);
			continue;
		}
		job->state = WAITING;
		count++;
	}
}

int program(const char *parameter)
{
	ecb_t message = 0;
	struct received r = {
		.buffer = buffer, .size = MESSAGE_MAX, .ecb = &message
	};
	bool idle;

	(void)parameter;
	if (SVC(SVC_SERVICE, "SPOOL", 0, 0) < 0)
		return 8;
	load_number();
	recover();
	for (;;) {
		ecb_t *list[1 + SLOTS];
		unsigned long count = 0;
		long id;

		id = SVC(SVC_RECEIVE, &r, 0, 0);
		if (id > 0) {
			long result;

			buffer[r.length] = '\0';
			result = handle(&r);
			SVC(SVC_REPLY, id, reply, result);
			continue;
		}
		if (id != -E_WAIT)
			return 12;
		for (int i = 0; i < JOBS_MAX; i++)
			if (jobs[i].state == RUNNING &&
			    jobs[i].ended & ECB_POSTED)
				finish_job(&jobs[i]);
		start_jobs();
		idle = !print_some();
		if (!idle)
			continue;
		list[count++] = &message;
		for (int i = 0; i < JOBS_MAX; i++)
			if (jobs[i].state == RUNNING)
				list[count++] = &jobs[i].ended;
		wait_any(list, count);
	}
}

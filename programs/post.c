/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * POST: the service that decides when users' mail goes to the internet and
 * comes from there. COURIER does the work, in a job of the user's. So one
 * slow provider does not keep the others waiting, and no stranger's mail
 * is ever read by a program with special rights.
 *
 * Requests:
 *     SEND user     from the service MAIL: there is something in the queue
 *     CHECK         from a user: send and collect now; the reply comes
 *                   when it is done
 */
#include <tims/mailbox.h>

#define USERS_MAX	64
#define COURIERS_MAX	4
#define TICK		20		/* seconds */

struct customer {
	char name[9];			/* empty if not in use */
	bool send, collect, now;	/* what is to be done */
	unsigned long collect_at;	/* seconds */
	long waiting;			/* a request, or 0 */
	int courier;			/* 1 to COURIERS_MAX, or 0 */
	bool serving;			/* it does what waiting asks for */
	bool present;
};

static struct customer customers[USERS_MAX];
static ecb_t ended[COURIERS_MAX];
static char request[MESSAGE_MAX + 1];
static struct mail_options options;

static unsigned long seconds(void)
{
	return clock_now() / CLOCK_SECOND;
}

static void act_for(const char *user)
{
	SVC(SVC_ACTFOR, user, 0, 0);
}

static struct customer *find(const char *name)
{
	for (int i = 0; i < USERS_MAX; i++)
		if (strcmp(customers[i].name, name) == 0)
			return &customers[i];
	return NULL;
}

static void answer(struct customer *c, const char *text, long result)
{
	if (c->waiting)
		SVC(SVC_REPLY, c->waiting, text, result < 0 ? result
		    : (long)strlen(text));
	c->waiting = 0;
}

/* When is the first message in someone's queue due? 0 if there is none. */
static unsigned long queue_due(const char *user)
{
	char name[FULL_NAME_SIZE] = "", line[120];
	struct dataset_info info;
	unsigned long first = 0;

	while (mail_queue_next(user, 'Q', name, &info)) {
		unsigned long next = 1;
		const char *p = line;
		long n;
		int d = dataset_open(name, OPEN_INPUT, 0, 0);

		if (d < 0)
			continue;
		n = get_record(d, line, sizeof(line) - 1);
		dataset_close(d, false);
		line[n < 0 ? 0 : n < 119 ? n : 119] = '\0';
		while (*p && memcmp(p, "NEXT ", 5) != 0)
			p++;
		if (*p)
			for (next = 0, p += 5; *p >= '0' && *p <= '9'; p++)
				next = next * 10 + (unsigned long)(*p - '0');
		if (!first || next < first)
			first = next ? next : 1;
	}
	return first;
}

/* See who has an account, and whose time has come. */
static void look_around(void)
{
	char name[FULL_NAME_SIZE] = "SYSTEM.USERS";
	struct dataset_info info;

	mail_options_load(&options);
	for (int i = 0; i < USERS_MAX; i++)
		customers[i].present = false;
	for (;;) {
		char user[9], account[FULL_NAME_SIZE];
		struct customer *c;
		unsigned long due;
		size_t n = 0;
		long result;

		user_list_access(true);
		result = dataset_next(name, &info);
		user_list_access(false);
		if (result < 0 || memcmp(info.name, "SYSTEM.USERS(", 13) != 0)
			break;
		format(name, sizeof(name), "%s", info.name);
		for (const char *p = name + 13; *p && *p != ')' && n < 8; p++)
			user[n++] = *p;
		user[n] = '\0';
		format(account, sizeof(account), "%s.MAIL.ACCOUNT", user);
		act_for(user);
		result = dataset_info(account, &info);
		due = result == 0 ? queue_due(user) : 0;
		act_for("");
		if (result < 0)
			continue;
		c = find(user);
		if (!c) {
			c = find("");
			if (!c)
				continue;
			memset(c, 0, sizeof(*c));
			format(c->name, sizeof(c->name), "%s", user);
			c->collect_at = seconds();
		}
		c->present = true;
		if (due && due <= seconds())
			c->send = true;
		if (c->collect_at <= seconds())
			c->collect = true;
	}
	for (int i = 0; i < USERS_MAX; i++)
		if (!customers[i].present && !customers[i].courier &&
		    !customers[i].waiting)
			customers[i].name[0] = '\0';
}

static void start_couriers(void)
{
	/* Begin with another one each time, so that nobody always waits. */
	static int first;

	for (int i = 0; i < USERS_MAX; i++) {
		struct customer *c = &customers[(first + i) % USERS_MAX];
		struct job_request job = { .program = "COURIER" };
		char parameter[40];
		int slot = 0;

		if (!c->name[0] || c->courier || (!c->send && !c->collect))
			continue;
		for (int n = COURIERS_MAX; n > 0; n--) {
			bool used = false;

			for (int k = 0; k < USERS_MAX; k++)
				used = used || customers[k].courier == n;
			if (!used)
				slot = n;
		}
		if (!slot)
			return;
		format(parameter, sizeof(parameter), "%s%s%s%s", c->name,
		       c->send ? " SEND" : "", c->collect ? " COLLECT" : "",
		       c->now ? " NOW" : "");
		format(job.name, sizeof(job.name), "COURIER%d", slot);
		format(job.user, sizeof(job.user), "%s", c->name);
		job.parameter = parameter;
		job.ecb = &ended[slot - 1];
		ended[slot - 1] = 0;
		if (SVC(SVC_JOBSTART, &job, 0, 0) < 0)
			return;		/* later, then */
		c->courier = slot;
		if (c->collect)
			c->collect_at = seconds() +
				(unsigned long)options.collect * 60;
		c->serving = c->now;
		c->send = c->collect = c->now = false;
		first = (first + i + 1) % USERS_MAX;
	}
}

/* Pass on what the courier has to say, and come back when it wants. */
static void finish(struct customer *c, uint32_t code)
{
	char name[FULL_NAME_SIZE], line[200];
	static char text[600];
	size_t used = 0;
	long length;
	int d;

	c->courier = 0;
	text[0] = '\0';
	format(name, sizeof(name), "%s.MAIL.STATUS", c->name);
	act_for(c->name);
	d = dataset_open(name, OPEN_INPUT, 0, 0);
	act_for("");
	while (d >= 0 && !code &&
	       (length = get_record(d, line, sizeof(line) - 1)) >= 0) {
		long n;

		line[length < 199 ? length : 199] = '\0';
		if (memcmp(line, "NOTICE ", 7) == 0) {
			line[7 + 119] = '\0';
			SVC(SVC_NOTIFY, c->name, line + 7, 0);
		} else if (memcmp(line, "DELAY ", 6) == 0) {
			if (parse_number(line + 6, &n) && n > 0 &&
			    c->collect_at < seconds() + (unsigned long)n)
				c->collect_at = seconds() + (unsigned long)n;
		} else {
			used += format(text + used, sizeof(text) - used,
				       "%s\n", line);
		}
	}
	if (d >= 0)
		dataset_close(d, false);
	if (c->serving)
		answer(c, code ? "The courier has failed\n" : text, 0);
}

static void take_request(long id, const struct received *r)
{
	struct customer *c;

	request[r->length] = '\0';
	if (!r->user[0] && memcmp(request, "SEND ", 5) == 0) {
		c = find(request + 5);
		if (c)
			c->send = true;
		SVC(SVC_REPLY, id, "", c ? 0 : -E_NOT_FOUND);
		return;
	}
	c = find(r->user);
	if (strcmp(request, "CHECK") != 0 || !r->user[0]) {
		SVC(SVC_REPLY, id, "", -E_ARGUMENT);
	} else if (!c) {
		SVC(SVC_REPLY, id, "", -E_NOT_FOUND);
	} else if (c->waiting) {
		SVC(SVC_REPLY, id, "", -E_BUSY);
	} else {
		c->waiting = id;
		c->send = c->collect = c->now = true;
	}
}

int program(const char *parameter)
{
	ecb_t message = 0, timer = 0;
	ecb_t *events[2 + COURIERS_MAX] = { &message, &timer };
	struct received r = {
		.buffer = request, .size = MESSAGE_MAX, .ecb = &message
	};
	long id;

	(void)parameter;
	if (SVC(SVC_SERVICE, "POST", 0, 0) < 0)
		return 8;
	for (int i = 0; i < COURIERS_MAX; i++)
		events[2 + i] = &ended[i];
	timer_start(&timer, 200);	/* let NETWORK start first */
	for (;;) {
		id = SVC(SVC_RECEIVE, &r, 0, 0);
		if (id > 0) {
			look_around();	/* the account may be new */
			take_request(id, &r);
			start_couriers();
			continue;
		}
		if (id != -E_WAIT)
			return 12;
		wait_any(events, 2 + COURIERS_MAX);
		if (timer & ECB_POSTED) {
			timer_start(&timer, TICK * 100);
			look_around();
		}
		for (int i = 0; i < USERS_MAX; i++) {
			struct customer *c = &customers[i];
			ecb_t code;

			if (!c->courier)
				continue;
			code = ended[c->courier - 1];
			if (!(code & ECB_POSTED))
				continue;
			ended[c->courier - 1] = 0;
			finish(c, code & ECB_CODE);
		}
		start_couriers();
	}
}

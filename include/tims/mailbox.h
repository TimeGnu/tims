/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Mail on this system.
 *
 * A user's messages are members of the library user.MAIL.INBOX. The name
 * is N and a number while a message is new, and M once it has been read.
 * A message is headers, an empty record and the text, as on the
 * internet:
 *     From: BOB
 *     To: ALICE
 *     Subject: Lunch
 *     Date: Thu, 31 Dec 2026 12:00:00 +0000
 *
 * A message from the internet is as it came, after a line that begins with
 * "Received:". As those from users begin with "From:", nobody outside can
 * pass for one of them.
 *
 * To send one, put it in a dataset of yours without From and Date, and
 * ask the service MAIL to "SEND dataset". It adds them, so nobody can
 * write in another's name.
 */
#ifndef TIMS_MAILBOX_H
#define TIMS_MAILBOX_H

#include <tims/tims.h>

#define MAIL_LINE_MAX	998		/* as on the internet */
#define INBOX_MAX	2000		/* messages */

/* Go through a mailbox. Start with an empty name; returns false at the end. */
bool mailbox_next(const char *user, char *name, struct dataset_info *info);

/* Count the messages, or only the new ones. */
int mailbox_count(const char *user, bool only_new);

/* The number of a message from its name, and whether it is new. */
int mailbox_number(const char *name, bool *is_new);

/*
 * Put a message in a mailbox: open the dataset that it gives the name of,
 * write and close it, and then store it under the next number. To write
 * somewhere else first means that nobody sees half a message, and that two
 * who deliver at once do not get the same number. Each has a letter.
 */
void mailbox_draft_name(const char *user, char writer, char *name);
long mailbox_store(const char *user, char writer);

/*
 * Go through user.MAIL.QUEUE, like mailbox_next(). A message there is called
 * Q and a number; one that is being changed begins with another letter.
 */
bool mail_queue_next(const char *user, char letter, char *name,
		     struct dataset_info *info);
long mail_queue_number(const char *name);

/*
 * A user's account with an internet provider, in user.MAIL.ACCOUNT. Nobody
 * else can read that, but it is not encrypted on the disk.
 */
struct mail_account {
	char address[256], name[64];
	char smtp[128], pop3[128];	/* hosts; empty if there is none */
	long smtp_port, pop3_port;
	char user[128], password[128];	/* no password: none is needed */
	bool encrypt;			/* insist on that: RFC 8314 */
	bool clear;			/* may send it unencrypted */
	bool keep;			/* leave messages on the server */
};

long mail_account_load(const char *user, struct mail_account *a);
long mail_account_save(const char *user, const struct mail_account *a);

/* What an operator has set in SYSTEM.MAIL */
struct mail_options {
	char host[128];			/* our name on the internet, if any */
	long retry;			/* minutes before trying again */
	long give_up;			/* days until we stop trying */
	long collect;			/* minutes between collections */
	long largest;			/* KB that we collect */
};

void mail_options_load(struct mail_options *o);

/*
 * If a line is the header with this name, return what it says; otherwise
 * NULL. Case does not matter.
 */
const char *mail_header(const char *line, const char *header);

#endif

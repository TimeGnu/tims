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
 * If a line is the header with this name, return what it says; otherwise
 * NULL. Case does not matter.
 */
const char *mail_header(const char *line, const char *header);

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include <tims/mailbox.h>

#include "command.h"

char user[9];
unsigned int privileges;
bool logged_off;

int fail(const char *what, long error)
{
	say("%s: %s", what, error_text(error));
	return RC_ERROR;
}

int program(const char *parameter)
{
	char line[LINE_MAX], now[20];
	int code = 0, mail;

	if (*parameter)
		return run_batch(parameter);
	if (!logon())
		return 0;
	format_time(now, clock_now());
	say("%s logged on at %s UTC", user, now);
	mail = mailbox_count(user, true);
	if (mail)
		say("You have %d new message%s. Enter MAIL to read", mail,
		    mail > 1 ? "s" : "");
	while (!logged_off) {
		if (code)
			say("READY (%d)", code);
		else
			say("READY");
		tmode(TMODE_COMMAND);
		if (read_line(line, sizeof(line)) < 0)
			break;
		code = run_line(line);
	}
	say("%s logged off", user);
	return 0;
}

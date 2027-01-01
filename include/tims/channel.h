/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * A connection that may be encrypted with TLS. A program has one at a time.
 *
 * The encryption happens in the program, with the user's rights, so that
 * not even the service NETWORK sees what is sent.
 *
 * Certificates are always checked against those in SYSTEM.TRUST, and in
 * SYSTEM.TRUST.LOCAL if an operator has made that, and against the name of
 * the host. There is no way to go on if that fails.
 */
#ifndef TIMS_CHANNEL_H
#define TIMS_CHANNEL_H

#include <tims/net.h>

/* Limits are in seconds, and for each time that we wait. */
long channel_open(const char *host, int port, bool secure,
		  unsigned long limit);

/* Encrypt from here on, as after STARTTLS. If it fails, it is closed. */
long channel_secure(const char *host, unsigned long limit);
bool channel_is_secure(void);

/* Get ready to encrypt; the others do that by themselves. */
long channel_prepare(void);

long channel_send(const void *data, size_t length, unsigned long limit);

/*
 * Receive up to size bytes. 0 means the end: the other side has said so if
 * the connection is encrypted, or else it has just closed it. With a limit
 * of 0 this does not wait; then -E_WAIT means to wait for channel_ecb(),
 * perhaps among others, and call it again.
 */
long channel_receive(void *to, size_t size, unsigned long limit);
ecb_t *channel_ecb(void);

/* Has anything come that channel_receive() has not returned yet? */
bool channel_pending(void);

void channel_close(void);

/*
 * After an error, what went wrong, in more words than error_text(). And
 * while it is encrypted, how.
 */
const char *channel_text(void);

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * TCP connections, through the service NETWORK.
 *
 * Its requests are a line of text, and data after it if there is any:
 *     OPEN host port           reply: a connection number
 *     SEND number, data        the reply comes when there is room for more
 *     RECEIVE number           the reply, data, comes when there is some;
 *                              nothing at all means the end
 *     CLOSE number
 *     LOOKUP host              reply: an address
 *     PING host                reply: milliseconds
 *     STATUS                   reply: lines of text
 */
#ifndef TIMS_NET_H
#define TIMS_NET_H

#include <tims/tims.h>

#define NET_DATA_MAX	3900

/* All of these wait, and return an error if something goes wrong. */
long net_open(const char *host, int port);
long net_send(long connection, const void *data, size_t length);
long net_close(long connection);

/*
 * Receive while doing something else: start, wait for the ECB (perhaps
 * among others), and get the result, which is the length or an error.
 */
struct net_receive {
	ecb_t ecb;
	char data[NET_DATA_MAX];
};

long net_receive_start(long connection, struct net_receive *r);
long net_receive_result(const struct net_receive *r);

/* The same for sending, up to NET_DATA_MAX bytes */
struct net_sending {
	ecb_t ecb;
	char request[MESSAGE_MAX];
};

long net_send_start(long connection, struct net_sending *s, const void *data,
		    size_t length);
long net_send_result(const struct net_sending *s);

/* Any request that is only a line. Adds a zero to the reply. */
long net_request(char *reply, size_t size, const char *request, ...)
	__attribute__((format(printf, 3, 4)));

#endif

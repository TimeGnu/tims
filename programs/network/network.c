/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * NETWORK: the service that speaks TCP/IP, with lwIP. For its requests
 * see include/tims/net.h.
 *
 * Everything happens in one task. It waits for a packet, a request or a
 * timer, and lwIP calls back when something has come of it. A request
 * that cannot be answered yet stays with the connection until it can.
 *
 * SYSTEM.NETWORK says how the system is connected.
 */
#include "lwip/dns.h"
#include "lwip/icmp.h"
#include "lwip/inet_chksum.h"
#include "lwip/init.h"
#include "lwip/ip.h"
#include "lwip/netif.h"
#include "lwip/raw.h"
#include "lwip/tcp.h"
#include "lwip/timeouts.h"

#include <tims/net.h>

#define CONNECTIONS_MAX	48
#define PER_CALLER	8
#define PINGS_MAX	8
#define BLOCK_MAX	20480
#define OPEN_SECONDS	30
#define PING_SECONDS	5
#define MTU		1500

/* Each block on the link: offset of the next, then packets like this. */
struct packet_header {
	uint16_t length;		/* with this header */
	uint16_t type;
	uint16_t zero;
};

#define TYPE_IP		0x0800

struct connection {
	bool used;
	int owner;			/* the task that opened it */
	char user[9], host[128];
	uint16_t port;
	struct tcp_pcb *pcb;		/* NULL once lwIP is done with it */
	struct pbuf *received;		/* not yet asked for */
	bool ended;			/* the other side sends no more */
	long error;			/* why there is no pcb */
	long opening, receiving, sending;	/* requests to answer, or 0 */
	unsigned long deadline;		/* for opening */
	char unsent[NET_DATA_MAX];	/* did not fit; for sending */
	size_t unsent_length;
};

struct ping {
	long request;			/* 0 if unused */
	unsigned long sent;		/* 0 until the address is known */
	unsigned long deadline;
};

struct lookup {
	bool used;
	long request;
	struct connection *connection;	/* or for one of these */
	struct ping *ping;
};

static struct connection connections[CONNECTIONS_MAX];
static struct ping pings[PINGS_MAX];
static struct lookup lookups[DNS_TABLE_SIZE];
static struct netif netif;
static struct raw_pcb *ping_pcb;
static bool link_up;
static struct received request;
static char buffer[MESSAGE_MAX + 1], reply[MESSAGE_MAX];
static uint8_t block[BLOCK_MAX];
static unsigned long packets_in, packets_out;
static long loss;		/* lose one packet in this many, for tests */

static bool lose_packet(void)
{
	return loss && network_random() % (unsigned long)loss == 0;
}

/* ---- What lwIP needs from us ----------------------------------------- */

u32_t sys_now(void)
{
	return (u32_t)(clock_now() / (CLOCK_SECOND / 1000));
}

unsigned int network_random(void)
{
	unsigned int n;

	SVC(SVC_RANDOM, &n, sizeof(n), 0);
	return n;
}

void network_failed(const char *why)
{
	say("lwIP: %s", why);
	task_abend(1);
}

/* ---- The link --------------------------------------------------------- */

static err_t link_output(struct netif *n, struct pbuf *p, const ip4_addr_t *to)
{
	static uint8_t out[2 + sizeof(struct packet_header) + MTU + 2];
	struct packet_header header = {
		(uint16_t)(sizeof(header) + p->tot_len), TYPE_IP, 0
	};
	uint16_t next = (uint16_t)(2 + header.length);

	(void)n;
	(void)to;
	if (p->tot_len > MTU)
		return ERR_BUF;
	memcpy(out, &next, 2);
	memcpy(out + 2, &header, sizeof(header));
	pbuf_copy_partial(p, out + 2 + sizeof(header), p->tot_len, 0);
	memset(out + next, 0, 2);
	packets_out++;
	if (lose_packet())
		return ERR_OK;
	return SVC(SVC_LINKWRITE, out, next + 2, 0) < 0 ? ERR_IF : ERR_OK;
}

static err_t link_start(struct netif *n)
{
	n->name[0] = 'c';
	n->name[1] = 't';
	n->mtu = MTU;
	n->output = link_output;
	n->flags |= NETIF_FLAG_LINK_UP;
	return ERR_OK;
}

/* Hand the packets of a block to lwIP. Trust none of the lengths. */
static void take_block(size_t length)
{
	size_t at = 0, end;

	while (at + 2 <= length) {
		uint16_t next;

		memcpy(&next, block + at, 2);
		if (next == 0)
			return;
		end = next;		/* counted from the block's start */
		if (end <= at + 2 || end > length)
			return;
		at += 2;
		while (at + sizeof(struct packet_header) <= end) {
			struct packet_header h;
			size_t size;
			struct pbuf *p;

			memcpy(&h, block + at, sizeof(h));
			if (h.length <= sizeof(h) || at + h.length > end)
				return;
			size = h.length - sizeof(h);
			p = h.type == TYPE_IP && size <= MTU && !lose_packet()
				? pbuf_alloc(PBUF_RAW, (u16_t)size, PBUF_POOL)
				: NULL;
			if (p) {
				pbuf_take(p, block + at + sizeof(h),
					  (u16_t)size);
				packets_in++;
				if (netif.input(p, &netif) != ERR_OK)
					pbuf_free(p);
			}
			at += h.length;
		}
		at = end;
	}
}

/* ---- Answers ---------------------------------------------------------- */

static void answer(long *id, const void *data, long length)
{
	if (*id)
		SVC(SVC_REPLY, *id, data, length);
	*id = 0;
}

static long explain(err_t error)
{
	switch (error) {
	case ERR_OK: return 0;
	case ERR_MEM:
	case ERR_BUF: return -E_LIMIT;
	case ERR_RST: return -E_REFUSED;
	case ERR_RTE:
	case ERR_IF: return -E_NETWORK;
	case ERR_ABRT:
	case ERR_TIMEOUT: return -E_TIMEOUT;
	default: return -E_CLOSED;
	}
}

static int number_of(const struct connection *c)
{
	return (int)(c - connections) + 1;
}

/* Give the program what has come, if it has asked. */
static void give_received(struct connection *c)
{
	u16_t length;

	if (!c->receiving)
		return;
	if (c->received) {
		length = c->received->tot_len < NET_DATA_MAX
			? c->received->tot_len : NET_DATA_MAX;
		pbuf_copy_partial(c->received, reply, length, 0);
		c->received = pbuf_free_header(c->received, length);
		if (c->pcb)
			tcp_recved(c->pcb, length);
		answer(&c->receiving, reply, length);
	} else if (c->ended) {
		answer(&c->receiving, reply, 0);
	} else if (!c->pcb) {
		answer(&c->receiving, reply, c->error);
	}
}

/* Pass on as much as lwIP has room for. */
static void give_unsent(struct connection *c)
{
	size_t part;
	err_t error;

	if (!c->sending)
		return;
	while (c->pcb && c->unsent_length > 0) {
		part = tcp_sndbuf(c->pcb);
		if (part > c->unsent_length)
			part = c->unsent_length;
		if (part == 0)
			return;		/* on_sent() will be back */
		error = tcp_write(c->pcb, c->unsent, (u16_t)part,
				  TCP_WRITE_FLAG_COPY);
		if (error == ERR_MEM)
			return;
		if (error != ERR_OK) {
			answer(&c->sending, NULL, explain(error));
			return;
		}
		c->unsent_length -= part;
		memmove(c->unsent, c->unsent + part, c->unsent_length);
	}
	if (c->pcb)
		tcp_output(c->pcb);
	answer(&c->sending, NULL, c->pcb ? 0 : c->error);
}

/* ---- Connections ------------------------------------------------------ */

static void release(struct connection *c)
{
	struct tcp_pcb *pcb = c->pcb;

	answer(&c->opening, NULL, -E_CLOSED);
	answer(&c->receiving, NULL, -E_CLOSED);
	answer(&c->sending, NULL, -E_CLOSED);
	if (c->received)
		pbuf_free(c->received);
	if (pcb) {
		tcp_arg(pcb, NULL);
		tcp_recv(pcb, NULL);
		tcp_sent(pcb, NULL);
		tcp_err(pcb, NULL);
		if (tcp_close(pcb) != ERR_OK)
			tcp_abort(pcb);
	}
	for (int i = 0; i < DNS_TABLE_SIZE; i++)
		if (lookups[i].connection == c)
			lookups[i].connection = NULL;
	memset(c, 0, sizeof(*c));
}

/* lwIP has given up the connection, and the pcb is gone already. */
static void on_error(void *argument, err_t error)
{
	struct connection *c = argument;

	if (!c)
		return;
	c->pcb = NULL;
	c->error = explain(error);
	if (c->opening) {
		answer(&c->opening, NULL, c->error);
		release(c);
		return;
	}
	if (c->error == -E_REFUSED)
		c->error = -E_CLOSED;	/* it was a reset, long after */
	give_received(c);
	give_unsent(c);
}

static err_t on_received(void *argument, struct tcp_pcb *pcb, struct pbuf *p,
			 err_t error)
{
	struct connection *c = argument;

	(void)pcb;
	(void)error;
	if (!c) {
		if (p)
			pbuf_free(p);
		return ERR_OK;
	}
	if (!p)
		c->ended = true;
	else if (c->received)
		pbuf_cat(c->received, p);
	else
		c->received = p;
	give_received(c);
	return ERR_OK;
}

static err_t on_sent(void *argument, struct tcp_pcb *pcb, u16_t length)
{
	(void)pcb;
	(void)length;
	if (argument)
		give_unsent(argument);
	return ERR_OK;
}

static err_t on_connected(void *argument, struct tcp_pcb *pcb, err_t error)
{
	struct connection *c = argument;

	(void)pcb;
	(void)error;
	if (c)
		answer(&c->opening, reply,
		       (long)format(reply, sizeof(reply), "%d", number_of(c)));
	return ERR_OK;
}

static void connect_to(struct connection *c, const ip_addr_t *address)
{
	err_t error = ERR_MEM;

	c->pcb = tcp_new();
	if (c->pcb) {
		tcp_arg(c->pcb, c);
		tcp_err(c->pcb, on_error);
		tcp_recv(c->pcb, on_received);
		tcp_sent(c->pcb, on_sent);
		ip_set_option(c->pcb, SOF_KEEPALIVE);
		error = tcp_connect(c->pcb, address, c->port, on_connected);
	}
	if (error != ERR_OK) {
		answer(&c->opening, NULL, explain(error));
		release(c);
	}
}

/* ---- Ping ------------------------------------------------------------- */

static void send_ping(struct ping *ping, const ip_addr_t *address)
{
	struct pbuf *p = pbuf_alloc(PBUF_IP, sizeof(struct icmp_echo_hdr) + 32,
				    PBUF_RAM);
	struct icmp_echo_hdr *echo;
	err_t error = ERR_MEM;

	if (p) {
		echo = p->payload;
		memset(echo, 0, p->len);
		ICMPH_TYPE_SET(echo, ICMP_ECHO);
		echo->id = 0x5449;		/* TI */
		echo->seqno = (u16_t)(ping - pings);
		echo->chksum = inet_chksum(echo, p->len);
		ping->sent = clock_now();
		error = raw_sendto(ping_pcb, p, address);
		pbuf_free(p);
	}
	if (error != ERR_OK)
		answer(&ping->request, NULL, explain(error));
}

static u8_t on_ping(void *argument, struct raw_pcb *pcb, struct pbuf *p,
		    const ip_addr_t *from)
{
	struct icmp_echo_hdr echo;
	unsigned long took;
	struct ping *ping;

	(void)argument;
	(void)pcb;
	(void)from;
	if (pbuf_copy_partial(p, &echo, sizeof(echo), IP_HLEN) !=
		    sizeof(echo) || ICMPH_TYPE(&echo) != ICMP_ER ||
	    echo.id != 0x5449 || echo.seqno >= PINGS_MAX)
		return 0;		/* not for us */
	ping = &pings[echo.seqno];
	took = (clock_now() - ping->sent) / (CLOCK_SECOND / 100000);
	answer(&ping->request, reply, (long)format(reply, sizeof(reply),
		"%lu.%02lu", took / 100, took % 100));
	pbuf_free(p);
	return 1;
}

/* ---- Names ------------------------------------------------------------ */

static void found(struct lookup *l, const ip_addr_t *address)
{
	struct lookup it = *l;

	l->used = false;
	if (it.connection) {
		if (address) {
			connect_to(it.connection, address);
		} else {
			answer(&it.connection->opening, NULL, -E_HOST);
			release(it.connection);
		}
	} else if (it.ping) {
		if (address)
			send_ping(it.ping, address);
		else
			answer(&it.ping->request, NULL, -E_HOST);
	} else if (address) {
		answer(&it.request, reply, (long)format(reply, sizeof(reply),
			"%s", ipaddr_ntoa(address)));
	} else {
		answer(&it.request, NULL, -E_HOST);
	}
}

static void on_name(const char *name, const ip_addr_t *address, void *argument)
{
	(void)name;
	found(argument, address);
}

static void find_host(const char *host, const struct lookup *what)
{
	struct lookup *l = NULL;
	ip_addr_t address;
	err_t error;

	for (int i = 0; i < DNS_TABLE_SIZE && !l; i++)
		if (!lookups[i].used)
			l = &lookups[i];
	if (!l) {
		struct lookup none = *what;

		found(&none, NULL);
		return;
	}
	*l = *what;
	l->used = true;
	error = dns_gethostbyname(host, &address, on_name, l);
	if (error != ERR_INPROGRESS)
		found(l, error == ERR_OK ? &address : NULL);
}

/* ---- Requests --------------------------------------------------------- */

/* Take a word from the request. */
static bool take(char **from, char *to, size_t size)
{
	size_t length = 0;

	for (; **from && **from != ' ' && **from != '\n'; (*from)++)
		if (length + 1 < size)
			to[length++] = **from;
	to[length] = '\0';
	if (**from)
		(*from)++;
	return length > 0;
}

static struct connection *take_connection(char **from)
{
	char word[8];
	long number;

	if (!take(from, word, sizeof(word)) || !parse_number(word, &number) ||
	    number < 1 || number > CONNECTIONS_MAX ||
	    !connections[number - 1].used ||
	    connections[number - 1].owner != request.caller)
		return NULL;
	return &connections[number - 1];
}

static long open_connection(long id, char *rest)
{
	struct connection *c = NULL;
	char port[8];
	long number;
	int mine = 0;

	for (int i = 0; i < CONNECTIONS_MAX; i++)
		if (!connections[i].used)
			c = c ? c : &connections[i];
		else if (connections[i].owner == request.caller)
			mine++;
	if (!c || mine >= PER_CALLER)
		return -E_LIMIT;
	if (!take(&rest, c->host, sizeof(c->host)) ||
	    !take(&rest, port, sizeof(port)) || !parse_number(port, &number) ||
	    number < 1 || number > 65535)
		return -E_ARGUMENT;
	c->used = true;
	c->owner = request.caller;
	memcpy(c->user, request.user, sizeof(c->user));
	c->port = (uint16_t)number;
	c->opening = id;
	c->deadline = clock_now() + OPEN_SECONDS * CLOCK_SECOND;
	find_host(c->host, &(struct lookup) { .connection = c });
	return -E_WAIT;
}

static long send_data(long id, char *rest)
{
	struct connection *c = take_connection(&rest);
	size_t length = request.length - (size_t)(rest - buffer);

	if (!c || length > NET_DATA_MAX)
		return -E_ARGUMENT;
	if (c->sending || c->opening)
		return -E_BUSY;
	if (!c->pcb)
		return c->error;
	memcpy(c->unsent, rest, length);
	c->unsent_length = length;
	c->sending = id;
	give_unsent(c);
	return -E_WAIT;
}

static long receive(long id, char *rest)
{
	struct connection *c = take_connection(&rest);

	if (!c)
		return -E_ARGUMENT;
	if (c->receiving || c->opening)
		return -E_BUSY;
	c->receiving = id;
	give_received(c);
	return -E_WAIT;
}

static long ping(long id, char *rest)
{
	char host[128];
	struct ping *p = NULL;

	for (int i = 0; i < PINGS_MAX && !p; i++)
		if (!pings[i].request)
			p = &pings[i];
	if (!p)
		return -E_LIMIT;
	if (!take(&rest, host, sizeof(host)))
		return -E_ARGUMENT;
	p->request = id;
	p->deadline = clock_now() + PING_SECONDS * CLOCK_SECOND;
	find_host(host, &(struct lookup) { .ping = p });
	return -E_WAIT;
}

/* Users see their own connections, and operators see all of them. */
static long status(void)
{
	size_t length = 0;

	length += format(reply, sizeof(reply), "ADDRESS %s, ",
			 link_up ? ip4addr_ntoa(netif_ip4_addr(&netif))
				 : "none");
	length += format(reply + length, 80, "GATEWAY %s, ",
			 ip4addr_ntoa(netif_ip4_gw(&netif)));
	length += format(reply + length, 80, "NAMESERVER %s\n",
			 ipaddr_ntoa(dns_getserver(0)));
	length += format(reply + length, 80, "%lu packets in, %lu out\n",
			 packets_in, packets_out);
	for (int i = 0; i < CONNECTIONS_MAX; i++) {
		const struct connection *c = &connections[i];

		if (!c->used || length > sizeof(reply) - 100 ||
		    (strcmp(c->user, request.user) != 0 &&
		     !(request.privileges & PRIVILEGE_OPERATOR)))
			continue;
		length += format(reply + length, 100, "%-3d %-8s %-9s %s:%u\n",
				 number_of(c), c->user,
				 c->opening ? "OPENING" :
				 c->pcb && !c->ended ? "OPEN" : "ENDED",
				 c->host, c->port);
	}
	return (long)length;
}

/* Returns -E_WAIT if the answer comes later, or has been given. */
static long handle(long id)
{
	char *rest = buffer, word[16], host[128];
	struct connection *c;

	take(&rest, word, sizeof(word));
	if (strcmp(word, "STATUS") == 0)
		return status();
	if (!link_up)
		return -E_NETWORK;
	if (strcmp(word, "OPEN") == 0)
		return open_connection(id, rest);
	if (strcmp(word, "SEND") == 0)
		return send_data(id, rest);
	if (strcmp(word, "RECEIVE") == 0)
		return receive(id, rest);
	if (strcmp(word, "PING") == 0)
		return ping(id, rest);
	if (strcmp(word, "CLOSE") == 0) {
		c = take_connection(&rest);
		if (!c)
			return -E_ARGUMENT;
		release(c);
		return 0;
	}
	if (strcmp(word, "LOOKUP") == 0) {
		if (!take(&rest, host, sizeof(host)))
			return -E_ARGUMENT;
		find_host(host, &(struct lookup) { .request = id });
		return -E_WAIT;
	}
	return -E_ARGUMENT;
}

/* ---- Start ------------------------------------------------------------ */

/* Read SYSTEM.NETWORK: words and addresses; * begins a comment. */
static bool configure(void)
{
	ip4_addr_t address, gateway, mask;
	int d = dataset_open("SYSTEM.NETWORK", OPEN_INPUT, 0, 0);
	char line[128], word[16], value[64];
	long length;
	int servers = 0;

	if (d < 0) {
		say("SYSTEM.NETWORK: %s", error_text(d));
		return false;
	}
	ip4_addr_set_any(&address);
	ip4_addr_set_any(&gateway);
	IP4_ADDR(&mask, 255, 255, 255, 255);
	while ((length = get_record(d, line, sizeof(line) - 1)) >= 0) {
		char *p = line;
		ip4_addr_t given;

		line[length < 127 ? length : 127] = '\0';
		if (*p == '*' || !take(&p, word, sizeof(word)))
			continue;
		while (*p == ' ')
			p++;
		take(&p, value, sizeof(value));
		make_upper(word);
		if (strcmp(word, "LOSS") == 0) {
			if (!parse_number(value, &loss) || loss < 2)
				loss = 0;
		} else if (!ip4addr_aton(value, &given)) {
			say("SYSTEM.NETWORK: not an address: %s", value);
		} else if (strcmp(word, "ADDRESS") == 0) {
			address = given;
		} else if (strcmp(word, "GATEWAY") == 0) {
			gateway = given;
		} else if (strcmp(word, "NAMESERVER") == 0) {
			if (servers < DNS_MAX_SERVERS)
				dns_setserver((u8_t)servers++, &given);
		} else {
			say("SYSTEM.NETWORK: unknown word %s", word);
		}
	}
	dataset_close(d, false);
	if (ip4_addr_isany(&address) || ip4_addr_isany(&gateway)) {
		say("SYSTEM.NETWORK: ADDRESS or GATEWAY is missing");
		return false;
	}
	netif_add(&netif, &address, &mask, &gateway, NULL, link_start,
		  ip_input);
	netif_set_default(&netif);
	netif_set_up(&netif);
	ping_pcb = raw_new(IP_PROTO_ICMP);
	if (ping_pcb) {
		raw_recv(ping_pcb, on_ping, NULL);
		raw_bind(ping_pcb, IP_ADDR_ANY);
	}
	return true;
}

/* Deal with the task that has ended. */
static void caller_ended(int caller)
{
	for (int i = 0; i < CONNECTIONS_MAX; i++)
		if (connections[i].used && connections[i].owner == caller)
			release(&connections[i]);
}

static void check_deadlines(void)
{
	unsigned long now = clock_now();

	for (int i = 0; i < PINGS_MAX; i++)
		if (pings[i].request && pings[i].deadline < now)
			answer(&pings[i].request, NULL, -E_TIMEOUT);
	for (int i = 0; i < CONNECTIONS_MAX; i++)
		if (connections[i].opening && connections[i].deadline < now) {
			answer(&connections[i].opening, NULL, -E_TIMEOUT);
			release(&connections[i]);
		}
}

int program(const char *parameter)
{
	static ecb_t message, packet, timer;
	ecb_t *const events[3] = { &packet, &message, &timer };
	unsigned long wait;
	long result;

	(void)parameter;
	request.buffer = buffer;
	request.size = MESSAGE_MAX;
	request.ecb = &message;
	if (SVC(SVC_SERVICE, "NETWORK", true, 0) < 0)
		return 8;
	lwip_init();
	link_up = SVC(SVC_LINKREAD, block, sizeof(block), &packet) !=
			-E_NOT_FOUND && configure();
	if (link_up)
		say("%s is up", ip4addr_ntoa(netif_ip4_addr(&netif)));

	for (;;) {
		while (link_up && (result = SVC(SVC_LINKREAD, block,
						sizeof(block), &packet)) > 0)
			take_block((size_t)result);
		while ((result = SVC(SVC_RECEIVE, &request, 0, 0)) > 0) {
			long id = result;

			if (id >= CALLER_ENDED) {
				caller_ended((int)(id - CALLER_ENDED));
				continue;
			}
			buffer[request.length] = '\0';
			result = handle(id);
			if (result != -E_WAIT)
				SVC(SVC_REPLY, id, reply, result);
		}
		if (result != -E_WAIT)
			return 12;
		sys_check_timeouts();
		check_deadlines();
		wait = sys_timeouts_sleeptime() / 10 + 1;
		timer_start(&timer, wait < 50 ? wait : 50);
		wait_any(events, 3);
	}
}

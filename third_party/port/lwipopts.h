/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* How TIMS configures lwIP: one task, IPv4, TCP, DNS and ping */
#ifndef TIMS_LWIPOPTS_H
#define TIMS_LWIPOPTS_H

#define NO_SYS			1
#define SYS_LIGHTWEIGHT_PROT	0
#define LWIP_NETCONN		0
#define LWIP_SOCKET		0
#define LWIP_STATS		0

#define LWIP_IPV4		1
#define LWIP_IPV6		0
#define LWIP_ARP		0	/* the link is point to point */
#define LWIP_ETHERNET		0
#define LWIP_RAW		1
#define LWIP_UDP		1
#define LWIP_TCP		1
#define LWIP_DNS		1
#define LWIP_DHCP		0
#define LWIP_IGMP		0
#define IP_FORWARD		0
#define LWIP_SINGLE_NETIF	1

#define MEM_ALIGNMENT		8
#define MEM_SIZE		(1024 * 1024)
#define PBUF_POOL_SIZE		128
#define PBUF_POOL_BUFSIZE	1600
#define MEMP_NUM_TCP_PCB	64
#define MEMP_NUM_TCP_SEG	512
#define MEMP_NUM_PBUF		256
#define MEMP_NUM_UDP_PCB	8
#define MEMP_NUM_RAW_PCB	4
#define MEMP_NUM_SYS_TIMEOUT	16

#define TCP_MSS			1460
#define TCP_WND			(22 * TCP_MSS)
#define TCP_SND_BUF		(22 * TCP_MSS)
#define TCP_SND_QUEUELEN	((4 * (TCP_SND_BUF) + (TCP_MSS - 1)) / (TCP_MSS))
#define LWIP_TCP_KEEPALIVE	1
#define TCP_LISTEN_BACKLOG	0

#define DNS_TABLE_SIZE		16
#define DNS_MAX_NAME_LENGTH	256
#define DNS_MAX_SERVERS		2

#endif

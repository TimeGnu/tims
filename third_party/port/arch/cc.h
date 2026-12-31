/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* What lwIP asks about the compiler and system */
#ifndef TIMS_LWIP_CC_H
#define TIMS_LWIP_CC_H

#include <tims/tims.h>

#define LWIP_NO_INTTYPES_H	1
#define LWIP_NO_CTYPE_H		1
#define LWIP_NO_UNISTD_H	1
#define BYTE_ORDER		BIG_ENDIAN

#define X8_F	"02x"
#define U16_F	"u"
#define S16_F	"d"
#define X16_F	"x"
#define U32_F	"u"
#define S32_F	"d"
#define X32_F	"x"
#define SZT_F	"zu"

unsigned int network_random(void);
#define LWIP_RAND()	network_random()

/* A broken assertion ends the service, and TIMS starts it again. */
void network_failed(const char *why);
#define LWIP_PLATFORM_DIAG(x)
#define LWIP_PLATFORM_ASSERT(x)	network_failed(x)

#endif

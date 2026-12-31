/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/* Datasets, as programs and the supervisor both see them */
#ifndef TIMS_DATASET_H
#define TIMS_DATASET_H

#include <stdint.h>

#define DATASET_NAME_MAX	44	/* USER.QUALIFIER.QUALIFIER */
#define MEMBER_NAME_MAX		8
#define FULL_NAME_SIZE		56	/* NAME(MEMBER) and a zero */
#define RECORD_MAX		32760

enum dataset_format {
	FORMAT_VARIABLE = 1,
	FORMAT_FIXED,
	FORMAT_STREAM,
	FORMAT_LIBRARY		/* holds members; has no data itself */
};

enum open_mode {
	OPEN_INPUT = 1,
	OPEN_OUTPUT,		/* replaces the contents when closed */
	OPEN_APPEND
};

struct open_request {
	char name[FULL_NAME_SIZE];
	uint8_t mode;
	uint8_t format;		/* for OPEN_OUTPUT; 0 means VARIABLE */
	uint16_t record_length;	/* for FORMAT_FIXED */
};

struct dataset_info {
	char name[FULL_NAME_SIZE];
	uint8_t format;
	uint8_t reserved;
	uint16_t record_length;
	uint32_t blocks;	/* of 4 KB */
	uint64_t size, records;
	uint64_t created, changed;	/* time-of-day clock */
};

#endif

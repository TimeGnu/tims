/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include <tims/tims.h>

int dataset_open(const char *name, int mode, int format, int record_length)
{
	struct open_request request = {
		.mode = (uint8_t)mode,
		.format = (uint8_t)format,
		.record_length = (uint16_t)record_length,
	};
	size_t length = strlen(name);

	if (length >= sizeof(request.name))
		return -E_NAME;
	memcpy(request.name, name, length);
	return (int)SVC(SVC_OPEN, &request, 0, 0);
}

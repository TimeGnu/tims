/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_PRINTER_H
#define TIMS_PRINTER_H

#include "types.h"

#define PRINTER_COLUMNS	132

/* Find a 1403 or 3211 line printer, if there is one. */
void printer_init(void);

/* Print one line, on a new page if asked. Waits for the printer. */
int printer_line(const char *text, u64 length, bool new_page);

#endif

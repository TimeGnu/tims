/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#ifndef TIMS_EBCDIC_H
#define TIMS_EBCDIC_H

#include "types.h"

/*
 * Convert UTF-8 to EBCDIC (code page 1047). A character the device
 * cannot show becomes one question mark. The result is never longer
 * than the input; its length is returned.
 */
size_t utf8_to_ebcdic(u8 *to, const char *from, size_t length);

/* One character, which becomes one or two bytes. Returns how many. */
size_t ebcdic_character(char *to, u8 c);

/* Convert typed EBCDIC to UTF-8, byte for byte. */
void ebcdic_to_utf8(char *to, const u8 *from, size_t length);

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
#include "ebcdic.h"

/* Printable ASCII, from space to tilde, in code page 1047 */
static const u8 ascii_to_ebcdic[95] = {
	/*   ! " # $ % & ' */ 0x40, 0x5a, 0x7f, 0x7b, 0x5b, 0x6c, 0x50, 0x7d,
	/* ( ) * + , - . / */ 0x4d, 0x5d, 0x5c, 0x4e, 0x6b, 0x60, 0x4b, 0x61,
	/* 0 1 2 3 4 5 6 7 */ 0xf0, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7,
	/* 8 9 : ; < = > ? */ 0xf8, 0xf9, 0x7a, 0x5e, 0x4c, 0x7e, 0x6e, 0x6f,
	/* @ A B C D E F G */ 0x7c, 0xc1, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7,
	/* H I J K L M N O */ 0xc8, 0xc9, 0xd1, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6,
	/* P Q R S T U V W */ 0xd7, 0xd8, 0xd9, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6,
	/* X Y Z [ \ ] ^ _ */ 0xe7, 0xe8, 0xe9, 0xad, 0xe0, 0xbd, 0x5f, 0x6d,
	/* ` a b c d e f g */ 0x79, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
	/* h i j k l m n o */ 0x88, 0x89, 0x91, 0x92, 0x93, 0x94, 0x95, 0x96,
	/* p q r s t u v w */ 0x97, 0x98, 0x99, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6,
	/* x y z { | } ~   */ 0xa7, 0xa8, 0xa9, 0xc0, 0x4f, 0xd0, 0xa1,
};

/* The rest of Latin-1, from 0xa0 */
static const u8 latin_to_ebcdic[97] =
	"\x41\xaa\x4a\xb1\x9f\xb2\x6a\xb5\xbb\xb4\x9a\x8a\xb0\xca\xaf\xbc"
	"\x90\x8f\xea\xfa\xbe\xa0\xb6\xb3\x9d\xda\x9b\x8b\xb7\xb8\xb9\xab"
	"\x64\x65\x62\x66\x63\x67\x9e\x68\x74\x71\x72\x73\x78\x75\x76\x77"
	"\xac\x69\xed\xee\xeb\xef\xec\xbf\x80\xfd\xfe\xfb\xfc\xba\xae\x59"
	"\x44\x45\x42\x46\x43\x47\x9c\x48\x54\x51\x52\x53\x58\x55\x56\x57"
	"\x8c\x49\xcd\xce\xcb\xcf\xcc\xe1\x70\xdd\xde\xdb\xdc\x8d\x8e\xdf";

#define EBCDIC_SUBSTITUTE 0x6f

size_t utf8_to_ebcdic(u8 *to, const char *from, size_t length)
{
	size_t used = 0;
	size_t i;

	for (i = 0; i < length; i++) {
		u8 c = (u8)from[i];

		if ((c & 0xc0) == 0x80)
			continue;	/* rest of a multi-byte character */
		if (c >= ' ' && c <= '~')
			to[used++] = ascii_to_ebcdic[c - ' '];
		else if ((c == 0xc2 || c == 0xc3) && i + 1 < length &&
			 ((u8)from[i + 1] & 0xc0) == 0x80 &&
			 (c == 0xc3 || (u8)from[i + 1] >= 0xa0))
			to[used++] = latin_to_ebcdic[((c & 3) << 6 |
						      ((u8)from[i + 1] & 0x3f))
						     - 0xa0];
		else
			to[used++] = EBCDIC_SUBSTITUTE;
	}
	return used;
}

void ebcdic_to_utf8(char *to, const u8 *from, size_t length)
{
	static char table[256];
	size_t i;

	if (!table[0x40]) {
		for (i = 0; i < sizeof(table); i++)
			table[i] = ' ';
		for (i = 0; i < sizeof(ascii_to_ebcdic); i++)
			table[ascii_to_ebcdic[i]] = (char)(' ' + i);
	}
	for (i = 0; i < length; i++)
		to[i] = table[from[i]];
}

size_t ebcdic_character(char *to, u8 c)
{
	ebcdic_to_utf8(to, &c, 1);
	if (*to != ' ' || c == 0x40)
		return 1;
	for (unsigned int i = 0; i < 96; i++)
		if (latin_to_ebcdic[i] == c) {
			i += 0xa0;
			to[0] = (char)(0xc0 | i >> 6);
			to[1] = (char)(0x80 | (i & 0x3f));
			return 2;
		}
	return 1;
}

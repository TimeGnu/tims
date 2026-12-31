/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
OUTPUT_FORMAT("elf64-s390")
OUTPUT_ARCH(s390:64-bit)
ENTRY(_start)

SECTIONS
{
	. = 0x10000;
	.text : {
		__text_start = .;
		*(.head) *(.text .text.*)
		__text_end = .;
	}
	.rodata : { *(.rodata .rodata.*) }
	.data : { *(.data .data.*) *(.got .got.*) }
	. = ALIGN(8);
	__bss_start = .;
	.bss : { *(.bss .bss.*) *(COMMON) }
	. = ALIGN(8);
	__bss_end = .;
	/DISCARD/ : { *(.comment) *(.eh_frame) *(.note .note.*) }
}

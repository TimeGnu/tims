/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Program loader. Programs are ELF files built with -static-pie, so
 * several can share an address space at whatever address is free.
 */
#include <tims/svc.h>

#include "dataset.h"
#include "loader.h"
#include "storage.h"

struct elf_header {
	u8 ident[16];
	u16 type, machine;
	u32 version;
	u64 entry, segments, sections;
	u32 flags;
	u16 header_size, segment_size, segment_count;
	u16 section_size, section_count, names;
};

struct elf_segment {
	u32 type, flags;
	u64 offset, address, physical, file_size, memory_size, align;
};

struct elf_dynamic {
	u64 tag, value;
};

struct elf_relocation {
	u64 offset, info;
	u64 addend;
};

#define ELF_SHARED		3
#define ELF_S390		22
#define SEGMENT_LOAD		1
#define SEGMENT_DYNAMIC		2
#define DYNAMIC_RELA		7
#define DYNAMIC_RELA_SIZE	8
#define RELOCATE_RELATIVE	12

struct builtin {
	char name[16];
	const u8 *image;
	u64 size;
};

extern const struct builtin builtin_programs[];

int program_get(const char *name, struct program *program)
{
	char full[FULL_NAME_SIZE] = "SYSTEM.PROGRAMS(";
	const struct builtin *b;
	u64 length = strlen(name);

	memset(program, 0, sizeof(*program));
	for (b = builtin_programs; b->image; b++)
		if (strlen(b->name) == length &&
		    memcmp(b->name, name, length) == 0) {
			program->image = b->image;
			program->size = b->size;
			return 0;
		}
	if (length <= MEMBER_NAME_MAX) {	/* a plain program name */
		memcpy(full + 16, name, length);
		full[16 + length] = ')';
		name = full;
	}
	return dataset_read_all(name, (u64 *)&program->image,
				&program->frames, &program->size);
}

void program_put(struct program *program)
{
	if (program->frames)
		frames_put((u64)program->image, program->frames);
}

static bool inside(u64 offset, u64 length, u64 size)
{
	return offset <= size && length <= size - offset;
}

/* Add the load address to every pointer the linker recorded. */
static int relocate(struct space *space, u64 base, u64 extent,
		    const struct elf_segment *dynamic)
{
	struct elf_dynamic entry;
	struct elf_relocation rela;
	u64 table = 0, table_size = 0, at;

	if (!inside(dynamic->address, dynamic->memory_size, extent))
		return -E_NOT_PROGRAM;
	for (at = 0; at < dynamic->memory_size; at += sizeof(entry)) {
		if (!space_read(space, &entry, base + dynamic->address + at,
				sizeof(entry), 0))
			return -E_LIMIT;
		if (entry.tag == DYNAMIC_RELA)
			table = entry.value;
		else if (entry.tag == DYNAMIC_RELA_SIZE)
			table_size = entry.value;
	}
	if (!inside(table, table_size, extent))
		return -E_NOT_PROGRAM;
	for (at = 0; at < table_size; at += sizeof(rela)) {
		if (!space_read(space, &rela, base + table + at,
				sizeof(rela), 0))
			return -E_LIMIT;
		if ((u32)rela.info != RELOCATE_RELATIVE ||
		    !inside(rela.offset, 8, extent))
			return -E_NOT_PROGRAM;
		rela.addend += base;
		if (!space_write(space, base + rela.offset, &rela.addend, 8, 0))
			return -E_LIMIT;
	}
	return 0;
}

int program_load(struct space *space, const u8 *image, u64 size, u8 key,
		 int owner, u64 *entry)
{
	struct elf_header header;
	struct elf_segment segment, dynamic = { .type = 0 };
	u64 base, extent = 0;
	int i, pass;

	if (size < sizeof(header))
		return -E_NOT_PROGRAM;
	memcpy(&header, image, sizeof(header));
	if (memcmp(header.ident, "\177ELF\2\2\1", 7) != 0 ||
	    header.type != ELF_SHARED || header.machine != ELF_S390 ||
	    header.segment_size != sizeof(segment) ||
	    !inside(header.segments,
		    (u64)header.segment_count * sizeof(segment), size))
		return -E_NOT_PROGRAM;

	/* First check every segment and measure, then copy. */
	base = 0;
	for (pass = 0; pass < 2; pass++) {
		for (i = 0; i < header.segment_count; i++) {
			memcpy(&segment, image + header.segments +
			       (u64)i * sizeof(segment), sizeof(segment));
			if (segment.type == SEGMENT_DYNAMIC)
				dynamic = segment;
			if (segment.type != SEGMENT_LOAD)
				continue;
			if (!inside(segment.offset, segment.file_size, size) ||
			    segment.file_size > segment.memory_size ||
			    !inside(segment.address, segment.memory_size,
				    SPACE_SIZE))
				return -E_NOT_PROGRAM;
			if (segment.address + segment.memory_size > extent)
				extent = segment.address + segment.memory_size;
			if (pass == 1 &&
			    !space_write(space, base + segment.address,
					 image + segment.offset,
					 segment.file_size, 0))
				return -E_LIMIT;
		}
		if (pass == 0) {
			if (header.entry >= extent)
				return -E_NOT_PROGRAM;
			base = space_reserve(space, extent, key, owner);
			if (!base)
				return -E_LIMIT;
		}
	}
	*entry = base + header.entry;
	return dynamic.type ? relocate(space, base, extent, &dynamic) : 0;
}

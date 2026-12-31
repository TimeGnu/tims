/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Address spaces.
 *
 * The supervisor itself runs with translation off and is not mapped
 * here at all, so no program can even address it. Within a space, the
 * storage key of each frame separates the command processor from the
 * programs it runs.
 */
#include "space.h"
#include "storage.h"

#define SEGMENTS	2048
#define SEGMENT_FRAMES	4
#define SEGMENT_SIZE	0x100000UL
#define PAGES		256
#define INVALID_SEGMENT	0x20UL
#define INVALID_PAGE	0x400UL
#define TABLE_LENGTH	3UL		/* a full segment table */

static void purge_translations(void)
{
	asm volatile("ptlb" : : : "memory");
}

static void set_key(u64 frame, u8 key)
{
	asm volatile("sske %0,%1" : : "d" ((u64)key << 4), "a" (frame));
}

static u8 get_key(u64 frame)
{
	u64 key = 0;

	asm volatile("iske %0,%1" : "+d" (key) : "a" (frame));
	return (u8)key;
}

bool space_create(struct space *space, u64 frame_limit)
{
	int i;

	memset(space, 0, sizeof(*space));
	space->segments = (u64 *)frames_get(SEGMENT_FRAMES);
	if (!space->segments)
		return false;
	for (i = 0; i < SEGMENTS; i++)
		space->segments[i] = INVALID_SEGMENT;
	space->control = (u64)space->segments | TABLE_LENGTH;
	space->frame_limit = frame_limit;
	return true;
}

/* Find the page table entry for an address, making a table if asked. */
static u64 *find_page(struct space *space, u64 address, bool create)
{
	u64 *segment = &space->segments[address / SEGMENT_SIZE];
	u64 *table;
	int i;

	if (*segment & INVALID_SEGMENT) {
		if (!create)
			return NULL;
		table = (u64 *)frames_get(1);
		if (!table)
			return NULL;
		for (i = 0; i < PAGES; i++)
			table[i] = INVALID_PAGE;
		*segment = (u64)table;
	}
	table = (u64 *)(*segment & PAGE_MASK);
	return &table[address / PAGE_SIZE % PAGES];
}

static void unmap(struct space *space, u64 start, u64 end)
{
	u64 *page;

	for (; start < end; start += PAGE_SIZE) {
		page = find_page(space, start, false);
		if (!page || *page & INVALID_PAGE)
			continue;
		frames_put(*page & PAGE_MASK, 1);
		*page = INVALID_PAGE;
		space->frames--;
	}
	purge_translations();
}

void space_destroy(struct space *space)
{
	int i;

	for (i = 0; i < AREAS_MAX; i++)
		if (space->areas[i].end)
			unmap(space, space->areas[i].start,
			      space->areas[i].end);
	for (i = 0; i < SEGMENTS; i++)
		if (!(space->segments[i] & INVALID_SEGMENT))
			frames_put(space->segments[i] & PAGE_MASK, 1);
	frames_put((u64)space->segments, SEGMENT_FRAMES);
	space->segments = NULL;
	purge_translations();
}

u64 space_reserve(struct space *space, u64 size, u8 key, int owner)
{
	struct area *slot = NULL;
	u64 start = SPACE_LOWEST;
	bool moved;
	int i;

	if (size == 0 || size > SPACE_SIZE)
		return 0;
	size = (size + PAGE_SIZE - 1) & PAGE_MASK;
	for (i = 0; i < AREAS_MAX && !slot; i++)
		if (!space->areas[i].end)
			slot = &space->areas[i];
	if (!slot)
		return 0;

	/* First fit, with an unmapped page between areas to catch overruns. */
	do {
		moved = false;
		for (i = 0; i < AREAS_MAX; i++) {
			struct area *a = &space->areas[i];

			if (a->end && start < a->end + PAGE_SIZE &&
			    a->start < start + size + PAGE_SIZE) {
				start = a->end + PAGE_SIZE;
				moved = true;
			}
		}
	} while (moved);
	if (start + size > SPACE_SIZE)
		return 0;

	*slot = (struct area) {
		.start = start, .end = start + size, .owner = owner, .key = key,
	};
	return start;
}

bool space_release(struct space *space, u64 start, u8 key)
{
	int i;

	for (i = 0; i < AREAS_MAX; i++) {
		struct area *a = &space->areas[i];

		if (a->end && a->start == start && a->key == key) {
			unmap(space, a->start, a->end);
			a->end = 0;
			return true;
		}
	}
	return false;
}

void space_release_owner(struct space *space, int owner)
{
	int i;

	for (i = 0; i < AREAS_MAX; i++) {
		struct area *a = &space->areas[i];

		if (a->end && a->owner == owner) {
			unmap(space, a->start, a->end);
			a->end = 0;
		}
	}
}

bool space_fault(struct space *space, u64 address)
{
	u64 *page, frame;
	int i;

	for (i = 0; i < AREAS_MAX; i++)
		if (space->areas[i].end && address >= space->areas[i].start &&
		    address < space->areas[i].end)
			break;
	if (i == AREAS_MAX || space->frames >= space->frame_limit)
		return false;
	page = find_page(space, address, true);
	if (!page)
		return false;
	if (*page & INVALID_PAGE) {
		frame = frames_get(1);
		if (!frame)
			return false;
		set_key(frame, space->areas[i].key);
		*page = frame;
		space->frames++;
	}
	return true;
}

/* Real address for a program's address, or 0 if access is not allowed. */
static u64 locate(struct space *space, u64 address, u8 key, enum access access)
{
	u64 *page;
	u8 frame_key;

	if (address < SPACE_LOWEST || address >= SPACE_SIZE)
		return 0;
	page = find_page(space, address, false);
	if (!page || *page & INVALID_PAGE) {
		if (!space_fault(space, address))
			return 0;
		page = find_page(space, address, false);
	}
	frame_key = get_key(*page & PAGE_MASK);
	if (key != 0 && frame_key >> 4 != key &&
	    (access == ACCESS_STORE || frame_key & 0x08))
		return 0;
	return (*page & PAGE_MASK) | (address & ~PAGE_MASK);
}

static u64 piece(u64 address, u64 length)
{
	u64 room = PAGE_SIZE - (address & ~PAGE_MASK);

	return length < room ? length : room;
}

bool space_read(struct space *space, void *to, u64 from, u64 length, u8 key)
{
	while (length > 0) {
		u64 part = piece(from, length);
		u64 real = locate(space, from, key, ACCESS_FETCH);

		if (!real)
			return false;
		memcpy(to, (void *)real, part);
		to = (char *)to + part;
		from += part;
		length -= part;
	}
	return true;
}

bool space_write(struct space *space, u64 to, const void *from, u64 length,
		 u8 key)
{
	while (length > 0) {
		u64 part = piece(to, length);
		u64 real = locate(space, to, key, ACCESS_STORE);

		if (!real)
			return false;
		memcpy((void *)real, from, part);
		from = (const char *)from + part;
		to += part;
		length -= part;
	}
	return true;
}

bool space_read_string(struct space *space, char *to, u64 from, u64 size,
		       u8 key)
{
	while (size-- > 0) {
		if (!space_read(space, to, from++, 1, key))
			return false;
		if (*to++ == '\0')
			return true;
	}
	return false;
}

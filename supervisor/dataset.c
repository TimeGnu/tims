/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Datasets: named records on top of the volume.
 *
 * On disk a dataset is a run of bytes. A FIXED record is just its bytes;
 * a VARIABLE record has a two-byte length in front; a STREAM has no
 * records at all.
 *
 * Output goes to new blocks, and the catalog entry changes only when the
 * dataset is closed. Until then everyone, including a crash, sees the
 * old contents.
 */
#include "dataset.h"
#include "clock.h"
#include "cpu.h"
#include "storage.h"

#define OPEN_MAX	128
#define GROW_MAX	256		/* blocks to ask for at once */
#define NO_BLOCK	0xffffffffU

struct open_dataset {
	int task;			/* 0 if this slot is free */
	u8 mode;
	struct catalog_entry entry;
	u64 position;			/* next byte to read or write */
	struct extent *extents;		/* one frame */
	u32 old_extents;		/* already in the catalog */
	u32 old_last_count;		/* blocks in the last of those */
	u8 *buffer;			/* one frame */
	u32 buffered;			/* which block of the dataset */
	bool changed;
	bool failed;			/* output is incomplete */
};

static struct open_dataset opened[OPEN_MAX];

/* ---- Names and access ------------------------------------------------ */

static bool name_character(char c)
{
	return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
	       c == '-' || c == '_' || c == '#' || c == '$' || c == '@';
}

int dataset_key(const char *name, struct catalog_key *key)
{
	int length = 0, qualifier = 0, i;

	memset(key, 0, sizeof(*key));
	for (; *name && *name != '('; name++) {
		if (length == DATASET_NAME_MAX)
			return -E_NAME;
		if (*name == '.') {
			if (qualifier == 0)
				return -E_NAME;
			qualifier = 0;
		} else if (!name_character(*name) || ++qualifier > NAME_MAX) {
			return -E_NAME;
		}
		key->dataset[length++] = *name;
	}
	if (qualifier == 0)
		return -E_NAME;
	if (*name == '(') {
		for (i = 0, name++; *name && *name != ')'; name++) {
			if (i == MEMBER_NAME_MAX || !name_character(*name))
				return -E_NAME;
			key->member[i++] = *name;
		}
		if (i == 0 || *name++ != ')' || *name)
			return -E_NAME;
	}
	return 0;
}

static void key_name(const struct catalog_key *key, char *name)
{
	int i;

	for (i = 0; i < DATASET_NAME_MAX && key->dataset[i]; i++)
		*name++ = key->dataset[i];
	if (key->member[0]) {
		*name++ = '(';
		for (i = 0; i < MEMBER_NAME_MAX && key->member[i]; i++)
			*name++ = key->member[i];
		*name++ = ')';
	}
	*name = '\0';
}

static bool owned_by(const struct catalog_key *key, const char *user)
{
	u64 length = strlen(user);

	return length > 0 && memcmp(key->dataset, user, length) == 0 &&
	       (key->dataset[length] == '.' || key->dataset[length] == '\0');
}

static bool is_user_list(const struct catalog_key *key)
{
	return memcmp(key->dataset, "SYSTEM.USERS", 12) == 0;
}

/*
 * Users own what starts with their name. Everyone may read SYSTEM
 * datasets, except for the list of users. Only a trusted program can
 * reach that, and only while it says that it means to, so that it cannot
 * be talked into it with a dataset name.
 */
static bool allowed(const struct catalog_key *key, bool change)
{
	const struct session *session = current->session;

	if (!session)			/* the supervisor itself */
		return true;

	if (is_user_list(key))
		return current->user_list;
	/* What a service does for a user, it does with that user's rights. */
	if (current->acting_for[0])
		return owned_by(key, current->acting_for);
	/* Jobs that wait are nobody else's business. */
	if (memcmp(key->dataset, "SYSTEM.JOBS", 11) == 0)
		return owned_by(key, session->user);
	if (owned_by(key, session->user))
		return true;
	if (owned_by(key, "SYSTEM"))
		return !change || session->privileges & PRIVILEGE_STORAGE;
	return false;
}

/* ---- Blocks ---------------------------------------------------------- */

static u64 block_count(const struct open_dataset *d)
{
	u64 blocks = 0;

	for (u32 i = 0; i < d->entry.extent_count; i++)
		blocks += d->extents[i].count;
	return blocks;
}

static u32 locate(const struct open_dataset *d, u32 index)
{
	for (u32 i = 0; i < d->entry.extent_count; i++) {
		if (index < d->extents[i].count)
			return d->extents[i].start + index;
		index -= d->extents[i].count;
	}
	return 0;
}

static int grow(struct open_dataset *d)
{
	u32 n = d->entry.extent_count;
	struct extent *last = n ? &d->extents[n - 1] : NULL;
	u32 near = last ? last->start + last->count : 0;
	u64 want = block_count(d);
	struct extent more;

	more = volume_reserve(near, want < 4 ? 4 : want > GROW_MAX ? GROW_MAX
							: (u32)want);
	if (more.count == 0)
		return -E_SPACE;
	if (last && more.start == near) {
		last->count += more.count;
	} else if (n == EXTENTS_MAX) {
		volume_unreserve(more);
		return -E_SPACE;
	} else {
		d->extents[n] = more;
		d->entry.extent_count++;
	}
	return 0;
}

static int flush(struct open_dataset *d)
{
	int result = 0;

	if (d->changed)
		result = volume_write(locate(d, d->buffered), d->buffer);
	d->changed = false;
	if (result < 0)
		d->failed = true;
	return result;
}

/* Bring one block of the dataset into its buffer. */
static int load(struct open_dataset *d, u32 index)
{
	int result;

	if (d->buffered == index)
		return 0;
	result = flush(d);
	if (result < 0)
		return result;
	while (index >= block_count(d)) {
		result = grow(d);
		if (result < 0)
			return result;
	}
	d->buffered = NO_BLOCK;
	if ((u64)index * BLOCK_SIZE < d->entry.size) {
		result = volume_read(locate(d, index), d->buffer);
		if (result < 0)
			return result;
	} else {
		memset(d->buffer, 0, BLOCK_SIZE);
	}
	d->buffered = index;
	return 0;
}

/*
 * Move bytes between the dataset, at its position, and the supervisor's
 * storage (if local is not NULL) or the program's.
 */
static int move(struct open_dataset *d, void *local, u64 address, u64 length,
		bool write)
{
	struct space *space = &current->session->space;

	while (length > 0) {
		u64 offset = d->position % BLOCK_SIZE;
		u64 part = BLOCK_SIZE - offset;
		int result = load(d, (u32)(d->position / BLOCK_SIZE));
		bool good = true;

		if (result < 0)
			return result;
		if (part > length)
			part = length;
		if (local && write)
			memcpy(d->buffer + offset, local, part);
		else if (local)
			memcpy(local, d->buffer + offset, part);
		else if (write)
			good = space_read(space, d->buffer + offset, address,
					  part, current->key);
		else
			good = space_write(space, address, d->buffer + offset,
					   part, current->key);
		if (!good)
			return -E_ADDRESS;
		d->changed |= write;
		d->position += part;
		length -= part;
		address += part;
		if (local)
			local = (u8 *)local + part;
	}
	return 0;
}

/* ---- Open and close -------------------------------------------------- */

static void release(struct open_dataset *d)
{
	if (d->extents)
		frames_put((u64)d->extents, 1);
	if (d->buffer)
		frames_put((u64)d->buffer, 1);
	d->extents = NULL;
	d->buffer = NULL;
	d->task = 0;
}

/* Any number may read a dataset, but a writer must be alone. */
static bool in_use(const struct catalog_key *key, bool exclusive)
{
	for (int i = 0; i < OPEN_MAX; i++)
		if (opened[i].task && (exclusive ||
				       opened[i].mode != OPEN_INPUT) &&
		    memcmp(&opened[i].entry.key, key, sizeof(*key)) == 0)
			return true;
	return false;
}

/* Make sure a member's library exists. */
static int need_library(const struct catalog_key *key)
{
	struct catalog_entry library;
	struct catalog_key name = *key;
	int result;

	memset(name.member, 0, sizeof(name.member));
	result = catalog_find(&name, &library);
	if (result == 0)
		return library.format == FORMAT_LIBRARY ? 0 : -E_EXISTS;
	if (result != -E_NOT_FOUND)
		return result;
	memset(&library, 0, sizeof(library));
	library.key = name;
	library.format = FORMAT_LIBRARY;
	library.created = library.changed = tod_clock();
	return catalog_put(&library, NULL);
}

static int prepare(struct open_dataset *d, const struct open_request *request)
{
	struct catalog_key key = d->entry.key;
	struct catalog_entry old;
	int result = catalog_find(&key, &old);

	if (result < 0 && result != -E_NOT_FOUND)
		return result;
	if (result == 0 && old.format == FORMAT_LIBRARY)
		return -E_ARGUMENT;

	if (request->mode != OPEN_OUTPUT && result == 0) {
		d->entry = old;
		d->old_extents = old.extent_count;
		result = catalog_extents(&old, d->extents);
		if (result < 0)
			return result;
		if (request->mode == OPEN_APPEND) {
			d->position = old.size;
			if (old.extent_count)
				d->old_last_count =
					d->extents[old.extent_count - 1].count;
		}
		return 0;
	}
	if (request->mode == OPEN_INPUT)
		return -E_NOT_FOUND;

	d->entry.format = request->format ? request->format : FORMAT_VARIABLE;
	d->entry.record_length = 0;
	if (d->entry.format == FORMAT_FIXED) {
		d->entry.record_length = request->record_length;
		if (request->record_length == 0 ||
		    request->record_length > RECORD_MAX)
			return -E_ARGUMENT;
	} else if (d->entry.format >= FORMAT_LIBRARY) {
		return -E_ARGUMENT;
	}
	d->entry.created = result == 0 ? old.created : tod_clock();
	return key.member[0] ? need_library(&key) : 0;
}

int dataset_open(const struct open_request *request)
{
	struct open_dataset *d = NULL;
	struct catalog_key key;
	int result = dataset_key(request->name, &key), i;

	if (result < 0)
		return result;
	if (request->mode < OPEN_INPUT || request->mode > OPEN_APPEND)
		return -E_ARGUMENT;
	if (!allowed(&key, request->mode != OPEN_INPUT))
		return -E_ACCESS;
	if (in_use(&key, request->mode != OPEN_INPUT))
		return -E_BUSY;
	for (i = 1; i < OPEN_MAX && !d; i++)
		if (!opened[i].task)
			d = &opened[i];
	if (!d)
		return -E_LIMIT;

	/* Take the slot before anything that may wait. */
	memset(d, 0, sizeof(*d));
	d->task = current->id;
	d->mode = request->mode;
	d->entry.key = key;
	d->buffered = NO_BLOCK;
	d->extents = (void *)frames_get(1);
	d->buffer = (void *)frames_get(1);
	result = d->extents && d->buffer ? prepare(d, request) : -E_LIMIT;
	if (result < 0) {
		release(d);
		return result;
	}
	return (int)(d - opened);
}

/* Give back the blocks from a given one on that were never cataloged. */
static void trim(struct open_dataset *d, u64 needed)
{
	while (d->entry.extent_count > 0 && block_count(d) > needed) {
		u32 n = d->entry.extent_count;
		struct extent *last = &d->extents[n - 1];
		u32 keep = 0, spare = (u32)(block_count(d) - needed);

		if (n < d->old_extents)
			return;
		if (n == d->old_extents)
			keep = d->old_last_count;
		if (spare > last->count - keep)
			spare = last->count - keep;
		if (spare == 0)
			return;
		last->count -= spare;
		volume_unreserve((struct extent) {
			last->start + last->count, spare });
		if (last->count == 0)
			d->entry.extent_count--;
	}
}

static int close(struct open_dataset *d, bool keep)
{
	int result = 0;

	if (d->mode != OPEN_INPUT) {
		if (keep)
			result = flush(d);
		if (keep && !d->failed && result == 0) {
			d->entry.size = d->position;
			trim(d, (d->position + BLOCK_SIZE - 1) / BLOCK_SIZE);
			d->entry.changed = tod_clock();
			result = catalog_put(&d->entry, d->extents);
			keep = result == 0;
		} else {
			keep = false;
		}
		if (!keep) {
			trim(d, 0);
			if (result == 0 && d->failed)
				result = -E_IO;
		}
	}
	release(d);
	return result;
}

static struct open_dataset *find_open(int number)
{
	if (number < 1 || number >= OPEN_MAX ||
	    opened[number].task != current->id)
		return NULL;
	return &opened[number];
}

int dataset_close(int number, bool keep)
{
	struct open_dataset *d = find_open(number);

	return d ? close(d, keep) : -E_ARGUMENT;
}

bool dataset_is_open_output(int number)
{
	struct open_dataset *d = find_open(number);

	return d && d->mode != OPEN_INPUT &&
	       d->entry.format == FORMAT_VARIABLE;
}

int dataset_put_output(struct session *session, const char *text, u64 length)
{
	struct open_dataset *d;
	u16 prefix = (u16)length;
	int result = -E_IO;

	/* Several tasks may write, and a write may have to wait. */
	lock_get(&session->output_lock);
	d = &opened[session->output];
	if (session->output && d->task && !d->failed) {
		result = move(d, &prefix, 0, sizeof(prefix), true);
		if (result == 0 && length)
			result = move(d, (void *)text, 0, length, true);
		if (result < 0)
			d->failed = true;
		else
			d->entry.records++;
	}
	lock_put(&session->output_lock);
	return result;
}

void dataset_close_output(struct session *session)
{
	int number = session->output;

	session->output = 0;
	if (number && opened[number].task)
		close(&opened[number], true);
}

void dataset_task_ended(struct task *task, bool normal)
{
	for (int i = 1; i < OPEN_MAX; i++)
		if (opened[i].task == task->id)
			close(&opened[i], normal);
}

/* ---- Records --------------------------------------------------------- */

int dataset_get(int number, u64 buffer, u64 size)
{
	struct open_dataset *d = find_open(number);
	u64 left, length, end;
	u16 prefix;
	int result;

	if (!d || d->mode != OPEN_INPUT)
		return -E_ARGUMENT;
	left = d->entry.size - d->position;
	if (left == 0)
		return -E_END;
	switch (d->entry.format) {
	case FORMAT_VARIABLE:
		result = move(d, &prefix, 0, sizeof(prefix), false);
		if (result < 0)
			return result;
		length = prefix;
		break;
	case FORMAT_FIXED:
		length = d->entry.record_length;
		break;
	default:
		length = size < left ? size : left;
		if (length > 0x40000000)
			length = 0x40000000;
		break;
	}
	end = d->position + length;
	if (end > d->entry.size)
		return -E_IO;
	result = move(d, NULL, buffer, length < size ? length : size, false);
	d->position = end;
	return result < 0 ? result : (int)length;
}

int dataset_put(int number, u64 buffer, u64 length)
{
	static const u8 zeros[256];
	struct open_dataset *d = find_open(number);
	u16 prefix = (u16)length;
	int result = 0;
	u64 pad = 0;

	if (!d || d->mode == OPEN_INPUT)
		return -E_ARGUMENT;
	if (d->failed)
		return -E_IO;
	if (d->entry.format == FORMAT_VARIABLE) {
		if (length > RECORD_MAX)
			return -E_ARGUMENT;
		result = move(d, &prefix, 0, sizeof(prefix), true);
	} else if (d->entry.format == FORMAT_FIXED) {
		if (length > d->entry.record_length)
			return -E_ARGUMENT;
		pad = d->entry.record_length - length;
	} else if (length > 0x40000000) {
		return -E_ARGUMENT;
	}
	if (result == 0)
		result = move(d, NULL, buffer, length, true);
	while (result == 0 && pad > 0) {
		u64 part = pad < sizeof(zeros) ? pad : sizeof(zeros);

		result = move(d, (void *)zeros, 0, part, true);
		pad -= part;
	}
	if (result < 0)
		d->failed = true;	/* half a record may be there */
	else
		d->entry.records++;
	return result;
}

/* ---- Catalog services ------------------------------------------------ */

static void describe(const struct catalog_entry *entry,
		     struct dataset_info *info)
{
	memset(info, 0, sizeof(*info));
	key_name(&entry->key, info->name);
	info->format = entry->format;
	info->record_length = entry->record_length;
	info->blocks = (u32)((entry->size + BLOCK_SIZE - 1) / BLOCK_SIZE);
	info->size = entry->size;
	info->records = entry->records;
	info->created = entry->created;
	info->changed = entry->changed;
}

int dataset_info(const char *name, struct dataset_info *info)
{
	struct catalog_entry entry;
	struct catalog_key key;
	int result = dataset_key(name, &key);

	if (result < 0)
		return result;
	if (!allowed(&key, false))
		return -E_ACCESS;
	result = catalog_find(&key, &entry);
	if (result == 0)
		describe(&entry, info);
	return result;
}

int dataset_next(const char *after, struct dataset_info *info)
{
	struct catalog_entry entry;
	struct catalog_key key;
	int result;

	memset(&key, 0, sizeof(key));
	if (*after) {
		result = dataset_key(after, &key);
		if (result < 0)
			return result;
	}
	while ((result = catalog_next(&key, &entry)) == 0) {
		key = entry.key;
		if (allowed(&key, false)) {
			describe(&entry, info);
			return 0;
		}
	}
	return result;
}

/* The first member of a library, if there is one */
static int first_member(const struct catalog_key *library,
			struct catalog_entry *entry)
{
	int result = catalog_next(library, entry);

	if (result == 0 && memcmp(entry->key.dataset, library->dataset,
				  DATASET_NAME_MAX) != 0)
		return -E_NOT_FOUND;
	return result;
}

int dataset_delete(const char *name)
{
	struct catalog_entry entry;
	struct catalog_key key;
	int result = dataset_key(name, &key);

	if (result < 0)
		return result;
	if (!allowed(&key, true))
		return -E_ACCESS;
	if (in_use(&key, true))
		return -E_BUSY;
	result = catalog_find(&key, &entry);
	/* A library must be empty, so that nothing goes by accident. */
	if (result == 0 && entry.format == FORMAT_LIBRARY &&
	    first_member(&key, &entry) == 0)
		return -E_EXISTS;
	return result < 0 ? result : catalog_remove(&key);
}

int dataset_rename(const char *from, const char *to)
{
	struct catalog_key old, new;
	struct catalog_entry entry;
	int result = dataset_key(from, &old);

	if (result == 0)
		result = dataset_key(to, &new);
	if (result < 0)
		return result;
	if (!allowed(&old, true) || !allowed(&new, true))
		return -E_ACCESS;
	if (in_use(&old, true) || in_use(&new, true))
		return -E_BUSY;
	result = catalog_find(&old, &entry);
	if (result < 0)
		return result;
	if (entry.format == FORMAT_LIBRARY) {
		if (new.member[0])
			return -E_NAME;
		if (first_member(&old, &entry) == 0)
			return -E_ARGUMENT;
	}
	if (new.member[0])
		result = need_library(&new);
	return result < 0 ? result : catalog_rename(&old, &new);
}

int dataset_read_all(const char *name, u64 *address, u64 *frames, u64 *size)
{
	static const u64 largest = 16 << 20;
	struct open_request request = { .mode = OPEN_INPUT };
	struct open_dataset *d;
	int number, result;

	memcpy(request.name, name, strlen(name) + 1);
	number = dataset_open(&request);
	if (number < 0)
		return number;
	d = &opened[number];
	*size = d->entry.size;
	*frames = (*size + PAGE_SIZE - 1) / PAGE_SIZE;
	*address = 0;
	result = d->entry.format != FORMAT_STREAM || *size == 0 ||
		 *size > largest ? -E_NOT_PROGRAM : 0;
	if (result == 0) {
		*address = frames_get(*frames);
		result = *address ? move(d, (void *)*address, 0, *size, false)
				  : -E_LIMIT;
	}
	close(d, false);
	if (result < 0 && *address)
		frames_put(*address, *frames);
	return result;
}

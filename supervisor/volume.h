/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * The system disk: a label, a journal, the catalog and dataset space.
 * tools/mkdisk.py writes the same structures, so change both together.
 */
#ifndef TIMS_VOLUME_H
#define TIMS_VOLUME_H

#include <tims/dataset.h>

#include "types.h"

#define BLOCK_SIZE	4096UL
#define INLINE_EXTENTS	8
#define EXTENTS_MAX	512		/* one block full */

struct extent {
	u32 start, count;
};

/* Names are padded with zeros. The dataset itself has an empty member. */
struct catalog_key {
	char dataset[DATASET_NAME_MAX];
	char member[MEMBER_NAME_MAX];
};

struct catalog_entry {
	struct catalog_key key;
	u8 format, reserved;
	u16 record_length;
	u64 size, records, created, changed;
	u32 extent_count;
	u32 extent_block;		/* holds them all if over 8 */
	struct extent extents[INLINE_EXTENTS];
	u8 spare[32];
};

_Static_assert(sizeof(struct catalog_entry) == 192, "catalog entry");

/* Find the system volume and make it usable. Stops TIMS if it cannot. */
void volume_init(u32 subchannel);

u64 volume_free_blocks(void);

/* Read or write dataset blocks. Return 0 or a negative error. */
int volume_read(u32 block, void *to);
int volume_write(u32 block, const void *from);

/* Reserve up to count adjoining blocks, preferably at near. */
struct extent volume_reserve(u32 near, u32 count);

/* Return blocks that no catalog entry ever pointed to. */
void volume_unreserve(struct extent extent);

/*
 * Catalog. Each change is complete on disk when the call returns, or,
 * after a crash, either entirely there or not there at all.
 */
int catalog_find(const struct catalog_key *key, struct catalog_entry *entry);
int catalog_next(const struct catalog_key *after, struct catalog_entry *entry);

/*
 * Add or replace an entry. If extents is not NULL it is the full list of
 * extent_count; blocks of a replaced entry that are not in it are freed.
 */
int catalog_put(struct catalog_entry *entry, const struct extent *extents);
int catalog_remove(const struct catalog_key *key);
int catalog_rename(const struct catalog_key *from,
		   const struct catalog_key *to);

/* All extents of an entry; room for EXTENTS_MAX. */
int catalog_extents(const struct catalog_entry *entry, struct extent *to);

#endif

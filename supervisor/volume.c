/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 The TIMS contributors */
/*
 * Volume layout, in 4 KB blocks:
 *     0            boot block
 *     1            label
 *     2-           supervisor
 *     then         journal, and everything else
 *
 * The catalog is a B-tree. Changed catalog blocks stay in memory until
 * commit() has written copies of all of them to the journal; only then
 * are they written in place. After a crash, a complete journal is
 * played back and an incomplete one is ignored.
 *
 * The map of free blocks is not kept on disk. It is worked out from the
 * catalog at IPL, so a crash cannot leave it wrong.
 */
#include "volume.h"
#include "console.h"
#include "io.h"
#include "storage.h"
#include "task.h"
#include "waitcode.h"

#define SECTORS			8		/* per 4 KB block */
#define CCW_READ		0x42
#define CCW_WRITE		0x41
#define CCW_LOCATE		0x43
#define CCW_DEFINE_EXTENT	0x63
#define FBA_MASK_WRITE		0xc0		/* permit any write */
#define LOCATE_READ		0x06
#define LOCATE_WRITE		0x01

struct label {
	char magic[8];			/* TIMSVOL1 */
	char name[8];
	u64 blocks;
	u32 journal_start, journal_blocks;
	u32 catalog_root;
	u32 data_start;
};

struct journal_header {
	char magic[8];			/* TIMSJRNL */
	u32 count;
	u32 checksum;			/* of the copies */
	u32 blocks[100];
};

#define NODE_MAGIC	0x4e4f4445U	/* NODE */
#define LEAF_MAX	21
#define BRANCH_MAX	72

struct branch {
	struct catalog_key key;		/* nothing smaller is below */
	u32 block;
};

struct node {
	u32 magic;
	u16 level, count;		/* leaves are level 0 */
	u32 reserved[2];
	union {
		struct catalog_entry leaf[LEAF_MAX];
		struct branch branch[BRANCH_MAX];
	};
};

_Static_assert(sizeof(struct branch) == 56, "branch");
_Static_assert(sizeof(struct node) <= BLOCK_SIZE, "node");

#define BUFFERS		64
#define DIRTY_MAX	48

struct buffer {
	u32 block;			/* 0: unused */
	bool dirty;
	u64 last_use;
	void *data;
};

static struct lock disk_lock, catalog_lock;
static u32 disk;			/* subchannel */
static struct label *label;		/* cached copy of block 1 */
static u32 total_blocks;
static u64 *taken;			/* one bit per block */
static u32 free_blocks;
static struct buffer buffers[BUFFERS];
static u64 use_count;
static struct extent to_free[EXTENTS_MAX + 64];
static u32 to_free_count;
static bool broken;		/* a write failed: change nothing more */

/* ---- Disk ---------------------------------------------------------- */

static int transfer(u32 block, void *data, bool write)
{
	static struct {
		struct { u8 mask, zero[3]; u32 start, first, last; } extent;
		struct { u8 operation, zero; u16 count; u32 first; } locate;
		struct ccw program[3];
	} __attribute__((aligned(8))) r;
	enum io_result result;

	if (block >= total_blocks)
		return -E_IO;
	lock_get(&disk_lock);
	memset(&r, 0, sizeof(r));
	r.extent.mask = write ? FBA_MASK_WRITE : 0;
	r.extent.last = total_blocks * SECTORS - 1;
	r.locate.operation = write ? LOCATE_WRITE : LOCATE_READ;
	r.locate.count = SECTORS;
	r.locate.first = block * SECTORS;
	r.program[0] = (struct ccw) { CCW_DEFINE_EXTENT, CCW_CHAIN_COMMAND, 16,
				      (u32)(u64)&r.extent };
	r.program[1] = (struct ccw) { CCW_LOCATE, CCW_CHAIN_COMMAND, 8,
				      (u32)(u64)&r.locate };
	r.program[2] = (struct ccw) { write ? CCW_WRITE : CCW_READ, 0,
				      BLOCK_SIZE, (u32)(u64)data };
	result = io_wait(disk, r.program);
	lock_put(&disk_lock);
	if (result != IO_OK) {
		console_line("Disk error at block %u", (u64)block);
		return -E_IO;
	}
	return 0;
}

int volume_read(u32 block, void *to)
{
	return transfer(block, to, false);
}

int volume_write(u32 block, const void *from)
{
	return transfer(block, (void *)from, true);
}

/* ---- Free space ----------------------------------------------------- */

static bool is_taken(u32 block)
{
	return taken[block / 64] >> block % 64 & 1;
}

static void take(struct extent extent)
{
	for (u32 i = 0; i < extent.count; i++) {
		u32 block = extent.start + i;

		if (block >= total_blocks || is_taken(block)) {
			console_line("Catalog damage: block %u", (u64)block);
			stop(WAIT_NO_VOLUME);
		}
		taken[block / 64] |= 1UL << block % 64;
		free_blocks--;
	}
}

void volume_unreserve(struct extent extent)
{
	for (u32 i = extent.start; i < extent.start + extent.count; i++)
		taken[i / 64] &= ~(1UL << i % 64);
	free_blocks += extent.count;
}

struct extent volume_reserve(u32 near, u32 count)
{
	struct extent found = { 0, 0 };
	u32 i, looked, run;

	if (near < label->data_start || near >= total_blocks)
		near = label->data_start;
	/* The first run that is long enough, or else the longest. */
	for (i = near, looked = 0; looked < total_blocks; looked += run + 1) {
		if (i >= total_blocks)
			i = label->data_start;
		for (run = 0; run < count && i + run < total_blocks &&
			      !is_taken(i + run); run++)
			;
		if (run > found.count)
			found = (struct extent) { i, run };
		if (run == count)
			break;
		i += run + 1;
	}
	take(found);
	return found;
}

u64 volume_free_blocks(void)
{
	return free_blocks;
}

/* Free blocks once the change that drops them is safely on disk. */
static void free_later(struct extent extent)
{
	to_free[to_free_count++] = extent;
}

/* ---- Catalog blocks in memory --------------------------------------- */

static struct buffer *buffer_get(u32 block)
{
	struct buffer *oldest = NULL;
	int i;

	for (i = 0; i < BUFFERS; i++) {
		struct buffer *b = &buffers[i];

		if (b->block == block) {
			b->last_use = ++use_count;
			return b;
		}
		/* The label, block 1, is always in use. */
		if (!b->dirty && b->block != 1 &&
		    (!oldest || b->last_use < oldest->last_use))
			oldest = b;
	}
	oldest->block = 0;
	oldest->last_use = ++use_count;
	return oldest;
}

static void *read_block(u32 block)
{
	struct buffer *b = buffer_get(block);

	if (b->block != block) {
		if (volume_read(block, b->data) < 0)
			return NULL;
		b->block = block;
	}
	return b->data;
}

static struct node *read_node(u32 block)
{
	struct node *node = read_block(block);

	if (node && node->magic != NODE_MAGIC) {
		console_line("Catalog damage: block %u", (u64)block);
		return NULL;
	}
	return node;
}

/* The block must be in memory already. */
static void mark_changed(u32 block)
{
	buffer_get(block)->dirty = true;
}

/* A new, empty block. Callers have checked that there is space. */
static void *new_block(u32 *block)
{
	struct buffer *b;

	*block = volume_reserve(label->catalog_root, 1).start;
	b = buffer_get(*block);
	b->block = *block;
	b->dirty = true;
	memset(b->data, 0, BLOCK_SIZE);
	return b->data;
}

static u32 checksum(u32 sum, const void *data)
{
	const u32 *word = data;

	for (u64 i = 0; i < BLOCK_SIZE / 4; i++)
		sum = (sum << 5 | sum >> 27) + word[i];
	return sum;
}

/* Make every change since the last commit permanent, or none of them. */
static int commit(void)
{
	static u8 page[BLOCK_SIZE] __attribute__((aligned(4096)));
	struct journal_header *header = (void *)page;
	u32 at = label->journal_start;
	int i;

	if (broken)
		return -E_IO;
	memset(page, 0, sizeof(page));
	memcpy(header->magic, "TIMSJRNL", 8);
	for (i = 0; i < BUFFERS; i++) {
		if (!buffers[i].dirty)
			continue;
		header->blocks[header->count++] = buffers[i].block;
		header->checksum = checksum(header->checksum,
					    buffers[i].data);
		if (volume_write(at + header->count, buffers[i].data) < 0)
			goto failed;
	}
	if (volume_write(at, page) < 0)		/* now it counts */
		goto failed;
	for (i = 0; i < BUFFERS; i++) {
		if (!buffers[i].dirty)
			continue;
		if (volume_write(buffers[i].block, buffers[i].data) < 0)
			goto failed;
		buffers[i].dirty = false;
	}
	header->count = 0;
	if (volume_write(at, page) < 0)
		goto failed;
	for (u32 j = 0; j < to_free_count; j++)
		volume_unreserve(to_free[j]);
	to_free_count = 0;
	return 0;

failed:
	broken = true;
	console_line("Catalog changes are disabled until the next IPL");
	return -E_IO;
}

/* Finish whatever commit() was doing when the system went down. */
static void play_journal(void)
{
	static u8 page[BLOCK_SIZE] __attribute__((aligned(4096)));
	struct journal_header header;
	u32 at = label->journal_start, sum = 0, i;
	int pass;

	if (volume_read(at, page) < 0)
		stop(WAIT_NO_VOLUME);
	memcpy(&header, page, sizeof(header));
	if (memcmp(header.magic, "TIMSJRNL", 8) != 0 || header.count == 0 ||
	    header.count > DIRTY_MAX)
		return;
	for (pass = 0; pass < 2; pass++) {
		for (i = 0; i < header.count; i++) {
			if (volume_read(at + 1 + i, page) < 0)
				stop(WAIT_NO_VOLUME);
			if (pass == 0)
				sum = checksum(sum, page);
			else if (volume_write(header.blocks[i], page) < 0)
				stop(WAIT_NO_VOLUME);
		}
		if (sum != header.checksum)
			return;
	}
	memset(page, 0, sizeof(page));
	if (volume_write(at, page) < 0)
		stop(WAIT_NO_VOLUME);
	console_line("Journal: finished an interrupted catalog change");
}

/* ---- B-tree --------------------------------------------------------- */

static int compare(const struct catalog_key *a, const struct catalog_key *b)
{
	return memcmp(a, b, sizeof(*a));
}

/* First leaf entry not below key; *equal tells if it is the key. */
static int leaf_position(const struct node *node, const struct catalog_key *key,
			 bool *equal)
{
	int i, c = 1;

	for (i = 0; i < node->count; i++) {
		c = compare(&node->leaf[i].key, key);
		if (c >= 0)
			break;
	}
	*equal = i < node->count && c == 0;
	return i;
}

/* The branch whose subtree would hold key */
static int branch_position(const struct node *node,
			   const struct catalog_key *key)
{
	int i;

	for (i = 1; i < node->count; i++)
		if (compare(&node->branch[i].key, key) > 0)
			break;
	return i - 1;
}

static int tree_find(const struct catalog_key *key,
		     struct catalog_entry *entry)
{
	u32 block = label->catalog_root;
	struct node *node;
	bool equal;
	int i;

	for (;;) {
		node = read_node(block);
		if (!node)
			return -E_IO;
		if (node->level == 0)
			break;
		block = node->branch[branch_position(node, key)].block;
	}
	i = leaf_position(node, key, &equal);
	if (!equal)
		return -E_NOT_FOUND;
	*entry = node->leaf[i];
	return 0;
}

static int tree_next(u32 block, const struct catalog_key *after,
		     struct catalog_entry *entry)
{
	struct node *node = read_node(block);
	bool equal;
	int i, result;

	if (!node)
		return -E_IO;
	if (node->level == 0) {
		i = leaf_position(node, after, &equal) + equal;
		if (i >= node->count)
			return -E_NOT_FOUND;
		*entry = node->leaf[i];
		return 0;
	}
	for (i = branch_position(node, after); ; i++) {
		/* Look it up again: reading below may have pushed it out. */
		node = read_node(block);
		if (!node)
			return -E_IO;
		if (i >= node->count)
			return -E_NOT_FOUND;
		result = tree_next(node->branch[i].block, after, entry);
		if (result != -E_NOT_FOUND)
			return result;
	}
}

static u64 item_size(const struct node *node)
{
	return node->level ? sizeof(struct branch)
			   : sizeof(struct catalog_entry);
}

static u8 *item(struct node *node, int i)
{
	return (u8 *)node->leaf + (u64)i * item_size(node);
}

/* Put an item at a place in a node, splitting the node if it is full. */
static bool place(u32 block, int at, const void *what, struct branch *split)
{
	struct node *node = read_node(block), *right;
	int max = node->level ? BRANCH_MAX : LEAF_MAX;
	int half = node->count / 2, i;
	u64 size = item_size(node);
	bool full = node->count == max;

	mark_changed(block);
	if (full) {
		right = new_block(&split->block);
		right->magic = NODE_MAGIC;
		right->level = node->level;
		right->count = (u16)(node->count - half);
		memcpy(item(right, 0), item(node, half), right->count * size);
		node->count = (u16)half;
		if (at > half) {
			node = right;
			at -= half;
		}
	}
	for (i = node->count; i > at; i--)
		memcpy(item(node, i), item(node, i - 1), size);
	memcpy(item(node, at), what, size);
	node->count++;
	if (full)
		memcpy(&split->key, item(right, 0), sizeof(split->key));
	return full;
}

/* Returns 1 if the node was split, 0 if not, or an error. */
static int tree_put(u32 block, const struct catalog_entry *entry,
		    struct branch *split)
{
	struct node *node = read_node(block);
	struct branch below;
	bool equal;
	int i, result;

	if (!node)
		return -E_IO;
	if (node->level == 0) {
		i = leaf_position(node, &entry->key, &equal);
		if (!equal)
			return place(block, i, entry, split);
		node->leaf[i] = *entry;
		mark_changed(block);
		return 0;
	}
	i = branch_position(node, &entry->key);
	result = tree_put(node->branch[i].block, entry, &below);
	if (result != 1)
		return result;
	return place(block, i + 1, &below, split);
}

/* Returns 1 if the node is now empty, 0 if not, or an error. */
static int tree_remove(u32 block, const struct catalog_key *key)
{
	struct node *node = read_node(block);
	bool equal;
	u32 below;
	int i, result;

	if (!node)
		return -E_IO;
	if (node->level == 0) {
		i = leaf_position(node, key, &equal);
		if (!equal)
			return -E_NOT_FOUND;
	} else {
		i = branch_position(node, key);
		below = node->branch[i].block;
		result = tree_remove(below, key);
		if (result != 1)
			return result;
		free_later((struct extent) { below, 1 });
		node = read_node(block);
	}
	mark_changed(block);
	for (node->count--; i < node->count; i++)
		memcpy(item(node, i), item(node, i + 1), item_size(node));
	return node->count == 0;
}

static int put_entry(const struct catalog_entry *entry)
{
	struct branch split;
	struct node *root;
	u32 old_root = label->catalog_root, new_root;
	int result = tree_put(old_root, entry, &split);

	if (result != 1)
		return result;
	root = new_block(&new_root);
	root->magic = NODE_MAGIC;
	root->level = (u16)(read_node(old_root)->level + 1);
	root->count = 2;
	root->branch[0].block = old_root;
	root->branch[1] = split;
	label->catalog_root = new_root;
	mark_changed(1);
	return 0;
}

static int remove_entry(const struct catalog_key *key)
{
	int result = tree_remove(label->catalog_root, key);
	struct node *root;

	if (result < 0)
		return result;
	/* A root with a single branch is one level too many. */
	for (;;) {
		root = read_node(label->catalog_root);
		if (!root)
			return -E_IO;
		if (root->level == 0 || root->count > 1)
			return 0;
		free_later((struct extent) { label->catalog_root, 1 });
		label->catalog_root = root->branch[0].block;
		mark_changed(1);
	}
}

/* ---- Catalog -------------------------------------------------------- */

int catalog_find(const struct catalog_key *key, struct catalog_entry *entry)
{
	int result;

	lock_get(&catalog_lock);
	result = tree_find(key, entry);
	lock_put(&catalog_lock);
	return result;
}

int catalog_next(const struct catalog_key *after, struct catalog_entry *entry)
{
	int result;

	lock_get(&catalog_lock);
	result = tree_next(label->catalog_root, after, entry);
	lock_put(&catalog_lock);
	return result;
}

static int read_extents(const struct catalog_entry *entry, struct extent *to)
{
	const void *from = entry->extents;

	if (entry->extent_count > EXTENTS_MAX)
		return -E_IO;
	if (entry->extent_count > INLINE_EXTENTS) {
		from = read_block(entry->extent_block);
		if (!from)
			return -E_IO;
	}
	memcpy(to, from, entry->extent_count * sizeof(*to));
	return 0;
}

int catalog_extents(const struct catalog_entry *entry, struct extent *to)
{
	int result;

	lock_get(&catalog_lock);
	result = read_extents(entry, to);
	lock_put(&catalog_lock);
	return result;
}

/* Free an entry's blocks, except for those that keep[] still uses. */
static int free_entry(const struct catalog_entry *entry,
		      const struct extent *keep, u32 keep_count)
{
	static struct extent old[EXTENTS_MAX];
	int result = read_extents(entry, old);
	u32 i, j;

	if (result < 0)
		return result;
	for (i = 0; i < entry->extent_count; i++) {
		for (j = 0; j < keep_count; j++)
			if (keep[j].start == old[i].start)
				break;
		/* Extents only ever grow at the end, or go entirely. */
		if (j == keep_count)
			free_later(old[i]);
	}
	if (entry->extent_count > INLINE_EXTENTS)
		free_later((struct extent) { entry->extent_block, 1 });
	return 0;
}

/* Commit a change, or make sure that half of one never gets written. */
static int finish(int result)
{
	if (result == 0)
		return commit();
	if (result == -E_IO)
		broken = true;
	to_free_count = 0;
	return result;
}

int catalog_put(struct catalog_entry *entry, const struct extent *extents)
{
	struct catalog_entry old;
	void *list;
	int result;

	lock_get(&catalog_lock);
	result = free_blocks < 16 ? -E_SPACE : broken ? -E_IO : 0;
	if (result == 0 && extents) {
		result = tree_find(&entry->key, &old);
		if (result == 0)
			result = free_entry(&old, extents,
					    entry->extent_count);
		else if (result == -E_NOT_FOUND)
			result = 0;
		memset(entry->extents, 0, sizeof(entry->extents));
		entry->extent_block = 0;
		if (entry->extent_count > INLINE_EXTENTS) {
			list = new_block(&entry->extent_block);
			memcpy(list, extents,
			       entry->extent_count * sizeof(*extents));
		} else {
			memcpy(entry->extents, extents,
			       entry->extent_count * sizeof(*extents));
		}
	}
	if (result == 0)
		result = put_entry(entry);
	result = finish(result);
	lock_put(&catalog_lock);
	return result;
}

int catalog_remove(const struct catalog_key *key)
{
	struct catalog_entry old;
	int result;

	lock_get(&catalog_lock);
	result = broken ? -E_IO : tree_find(key, &old);
	if (result == 0)
		result = free_entry(&old, NULL, 0);
	if (result == 0)
		result = remove_entry(key);
	result = finish(result);
	lock_put(&catalog_lock);
	return result;
}

int catalog_rename(const struct catalog_key *from,
		   const struct catalog_key *to)
{
	struct catalog_entry entry, other;
	int result;

	lock_get(&catalog_lock);
	result = free_blocks < 16 ? -E_SPACE : broken ? -E_IO : 0;
	if (result == 0 && tree_find(to, &other) == 0)
		result = -E_EXISTS;
	if (result == 0)
		result = tree_find(from, &entry);
	if (result == 0) {
		entry.key = *to;
		result = remove_entry(from);
	}
	if (result == 0)
		result = put_entry(&entry);
	result = finish(result);
	lock_put(&catalog_lock);
	return result;
}

/* ---- IPL ------------------------------------------------------------ */

/* Mark every block that the catalog uses. */
static void take_tree(u32 block)
{
	struct node *node = read_node(block);
	static struct extent list[EXTENTS_MAX];
	u32 count, i, j;

	if (!node)
		stop(WAIT_NO_VOLUME);
	take((struct extent) { block, 1 });
	count = node->count;
	for (i = 0; i < count; i++) {
		node = read_node(block);
		if (!node)
			stop(WAIT_NO_VOLUME);
		if (node->level > 0) {
			take_tree(node->branch[i].block);
			continue;
		}
		if (node->leaf[i].extent_count > INLINE_EXTENTS)
			take((struct extent) {
				node->leaf[i].extent_block, 1 });
		j = node->leaf[i].extent_count;
		if (read_extents(&node->leaf[i], list) < 0)
			stop(WAIT_NO_VOLUME);
		while (j > 0)
			take(list[--j]);
	}
}

void volume_init(u32 subchannel)
{
	int i;

	disk = subchannel;
	total_blocks = 2;		/* until the label tells us */
	for (i = 0; i < BUFFERS; i++) {
		buffers[i].data = (void *)frames_get(1);
		if (!buffers[i].data)
			stop(WAIT_NO_VOLUME);
	}
	label = (void *)frames_get(1);
	if (io_enable(disk) != IO_OK || !label ||
	    volume_read(1, label) < 0 ||
	    memcmp(label->magic, "TIMSVOL1", 8) != 0) {
		console_line("The IPL device is not a TIMS volume");
		stop(WAIT_NO_VOLUME);
	}
	total_blocks = (u32)label->blocks;
	play_journal();

	/* The label is changed and journaled like any catalog block. */
	frames_put((u64)label, 1);
	label = read_block(1);
	if (!label)
		stop(WAIT_NO_VOLUME);

	taken = (u64 *)frames_get((total_blocks / 8 + PAGE_SIZE) / PAGE_SIZE);
	if (!taken)
		stop(WAIT_NO_VOLUME);
	free_blocks = total_blocks;
	take((struct extent) { 0, label->data_start });
	take_tree(label->catalog_root);
	console_line("Volume %s: %u of %u MB free", label->name,
		     (u64)free_blocks / 256, (u64)total_blocks / 256);
}

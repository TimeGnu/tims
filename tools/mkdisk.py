#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
"""Build, update or check a TIMS system volume on an FBA disk image.

    mkdisk.py build IMAGE SUPERVISOR [NAME=FILE ...] [--text NAME=FILE ...]
                    [--default NAME=FILE ...]
    mkdisk.py check IMAGE
    mkdisk.py list IMAGE
    mkdisk.py get IMAGE NAME

"build" keeps everything on an existing image except the supervisor and
the datasets given on the command line, so it is also how to upgrade.

The layout is described in supervisor/volume.c, which must agree with
this file. There is no separate boot loader: at IPL the channel reads the
first 24 bytes of the disk and carries on with the CCWs it finds there,
which load the supervisor straight into storage.
"""
import argparse
import glob
import os
import struct
import sys
import time

SECTOR = 512
BLOCK = 4096
LOAD_ADDRESS = 0x10000
SECTORS_PER_READ = 127          # a CCW count must fit in 16 bits
SUPERVISOR_AT = 2
SUPERVISOR_BLOCKS = 256         # room to grow without moving anything
JOURNAL_BLOCKS = 64

READ_IPL, READ, LOCATE, TRANSFER = 0x02, 0x42, 0x43, 0x08
CHAIN, SUPPRESS = 0x40, 0x20
LOCATE_READ = 0x06

LABEL = struct.Struct(">8s8sQIIII")
ENTRY = struct.Struct(">44s8sBBHQQQQII64s32x")
NODE = struct.Struct(">IHH8x")
BRANCH = struct.Struct(">52sI")
JOURNAL = struct.Struct(">8sII")
NODE_MAGIC = 0x4E4F4445
LEAF_MAX, BRANCH_MAX = 21, 72
INLINE_EXTENTS, EXTENTS_MAX = 8, 512
VARIABLE, FIXED, STREAM, LIBRARY = 1, 2, 3, 4
FORMATS = {1: "VARIABLE", 2: "FIXED", 3: "STREAM", 4: "LIBRARY"}

assert ENTRY.size == 192 and NODE.size == 16 and BRANCH.size == 56


class DiskError(Exception):
    pass


def ccw(command, address, flags, count):
    """Return a format-0 CCW, the only kind IPL accepts."""
    if address >= 1 << 24:
        raise DiskError("the supervisor does not fit below 16 MB")
    return struct.pack(">IBBH", command << 24 | address, flags, 0, count)


def boot_block(sectors):
    reads = []
    done = 0
    while done < sectors:
        count = min(SECTORS_PER_READ, sectors - done)
        reads.append((SUPERVISOR_AT * BLOCK // SECTOR + done, count,
                      LOAD_ADDRESS + done * SECTOR))
        done += count

    program_at = 24
    parameters_at = program_at + 16 * len(reads)

    # Bytes 0-23: a disabled 31-bit PSW and the first two CCWs.
    block = struct.pack(">II", 0x00080000, 0x80000000 | LOAD_ADDRESS)
    block += ccw(READ_IPL, 0, CHAIN | SUPPRESS, SECTOR)
    block += ccw(TRANSFER, program_at, 0, 1)

    # A LOCATE and READ pair for each piece of the supervisor.
    parameters = b""
    for number, (first, count, address) in enumerate(reads):
        last = number == len(reads) - 1
        block += ccw(LOCATE, parameters_at + 8 * number, CHAIN, 8)
        block += ccw(READ, address, 0 if last else CHAIN, count * SECTOR)
        parameters += struct.pack(">BBHI", LOCATE_READ, 0, count, first)
    block += parameters
    if len(block) > SECTOR:
        raise DiskError("the supervisor is too large to boot")
    return block


def split_name(name):
    dataset, _, member = name.upper().partition("(")
    member = member.rstrip(")")
    return dataset.encode().ljust(44, b"\0"), member.encode().ljust(8, b"\0")


def join_name(key):
    dataset = key[:44].rstrip(b"\0").decode()
    member = key[44:].rstrip(b"\0").decode()
    return f"{dataset}({member})" if member else dataset


class Dataset:
    def __init__(self, form, data=b"", record_length=0, records=0,
                 created=None, changed=None):
        now = int((time.time() + 2208988800) * 4096000000)
        self.form = form
        self.data = data
        self.record_length = record_length
        self.records = records
        self.created = created or now
        self.changed = changed or now


class Reader:
    """Read a volume and verify all of its structures on the way."""

    def __init__(self, path):
        with open(path, "rb") as f:
            self.image = bytearray(f.read())
        self.replay()
        magic, name, blocks, journal, _, root, start = \
            LABEL.unpack_from(self.image, BLOCK)
        if magic != b"TIMSVOL1":
            raise DiskError("not a TIMS volume")
        if blocks * BLOCK > len(self.image):
            raise DiskError("the image is shorter than the volume")
        self.name, self.blocks = name.rstrip(b"\0").decode(), blocks
        self.used = {}
        for block in range(start):
            self.used[block] = "system area"
        self.datasets = {}
        self.last_key = b""
        self.walk(root, None)

    def block(self, number):
        return bytes(self.image[number * BLOCK:(number + 1) * BLOCK])

    def replay(self):
        """Finish an interrupted catalog change, as TIMS does at IPL."""
        magic, _, _, at, _, _, _ = LABEL.unpack_from(self.image, BLOCK)
        if magic != b"TIMSVOL1":
            return
        header = self.block(at)
        magic, count, wanted = JOURNAL.unpack_from(header)
        if magic != b"TIMSJRNL" or not 0 < count <= 48:
            return
        total = 0
        copies = [self.block(at + 1 + i) for i in range(count)]
        for copy in copies:
            for word in struct.unpack(">1024I", copy):
                total = ((total << 5 | total >> 27) + word) & 0xFFFFFFFF
        if total != wanted:
            return
        for i, copy in enumerate(copies):
            number, = struct.unpack_from(">I", header, 16 + 4 * i)
            self.image[number * BLOCK:(number + 1) * BLOCK] = copy

    def use(self, start, count, owner):
        for block in range(start, start + count):
            if block >= self.blocks:
                raise DiskError(f"{owner}: block {block} is off the disk")
            if block in self.used:
                raise DiskError(f"block {block} belongs to both {owner} "
                                f"and {self.used[block]}")
            self.used[block] = owner

    def walk(self, number, level):
        self.use(number, 1, "catalog")
        node = self.block(number)
        magic, this_level, count = NODE.unpack_from(node)
        if magic != NODE_MAGIC or level not in (None, this_level):
            raise DiskError(f"block {number} is not the right catalog node")
        for i in range(count):
            if this_level:
                _, below = BRANCH.unpack_from(node, 16 + i * BRANCH.size)
                self.walk(below, this_level - 1)
            else:
                self.entry(node[16 + i * 192:16 + (i + 1) * 192])

    def entry(self, raw):
        key = raw[:52]
        if key <= self.last_key:
            raise DiskError(f"catalog is out of order at {join_name(key)}")
        self.last_key = key
        name = join_name(key)
        (_, _, form, _, record_length, size, records, created, changed,
         extent_count, extent_block, inline) = ENTRY.unpack(raw)
        if form not in FORMATS or extent_count > EXTENTS_MAX:
            raise DiskError(f"{name}: damaged catalog entry")
        table = inline
        if extent_count > INLINE_EXTENTS:
            self.use(extent_block, 1, name)
            table = self.block(extent_block)
        data = b""
        for i in range(extent_count):
            start, count = struct.unpack_from(">II", table, 8 * i)
            self.use(start, count, name)
            data += self.image[start * BLOCK:(start + count) * BLOCK]
        if size > len(data):
            raise DiskError(f"{name}: {size} bytes do not fit its blocks")
        data = bytes(data[:size])
        if form == VARIABLE and len(split_records(name, data)) != records:
            raise DiskError(f"{name}: wrong number of records")
        if form == FIXED and records * record_length != size:
            raise DiskError(f"{name}: wrong number of records")
        self.datasets[key] = Dataset(form, data, record_length, records,
                                     created, changed)

    def check_libraries(self):
        for key in self.datasets:
            library = self.datasets.get(key[:44] + bytes(8))
            if key[44:] != bytes(8) and (not library or
                                         library.form != LIBRARY):
                raise DiskError(f"{join_name(key)}: library is missing")


def split_records(name, data):
    records = []
    at = 0
    while at < len(data):
        if at + 2 > len(data):
            raise DiskError(f"{name}: damaged record")
        length, = struct.unpack_from(">H", data, at)
        if at + 2 + length > len(data):
            raise DiskError(f"{name}: damaged record")
        records.append(data[at + 2:at + 2 + length])
        at += 2 + length
    return records


def write_volume(path, supervisor, datasets, blocks, name):
    if len(supervisor) > SUPERVISOR_BLOCKS * BLOCK:
        raise DiskError("the supervisor is too large")
    journal = SUPERVISOR_AT + SUPERVISOR_BLOCKS
    data_start = following = journal + JOURNAL_BLOCKS
    temporary = path + ".new"

    with open(temporary, "wb") as f:
        def put(block, data):
            if block * BLOCK + len(data) > blocks * BLOCK:
                raise DiskError("the disk is too small")
            f.seek(block * BLOCK)
            f.write(data)

        f.write(boot_block(-(-len(supervisor) // SECTOR)))
        put(SUPERVISOR_AT, supervisor)

        entries = []
        for key in sorted(datasets):
            d = datasets[key]
            count = -(-len(d.data) // BLOCK)
            inline = struct.pack(">II", following, count) if count else b""
            put(following, d.data)
            following += count
            entries.append((key, ENTRY.pack(
                key[:44], key[44:], d.form, 0, d.record_length, len(d.data),
                d.records, d.created, d.changed, 1 if count else 0, 0,
                inline)))

        # Build the tree from the leaves up, with room left in each node.
        level, limit = 0, LEAF_MAX * 2 // 3
        while True:
            groups = [entries[i:i + limit]
                      for i in range(0, len(entries), limit)] or [[]]
            above = []
            for group in groups:
                put(following, NODE.pack(NODE_MAGIC, level, len(group)) +
                    b"".join(item for _, item in group))
                key = group[0][0] if group else bytes(52)
                above.append((key, BRANCH.pack(key, following)))
                following += 1
            if len(groups) == 1:
                break
            entries, limit, level = above, BRANCH_MAX * 2 // 3, level + 1

        put(1, LABEL.pack(b"TIMSVOL1", name.encode().ljust(8, b"\0"),
                          blocks, journal, JOURNAL_BLOCKS, following - 1,
                          data_start))
        f.truncate(blocks * BLOCK)
    os.replace(temporary, path)
    return blocks - following


def users_of(path):
    """Processes that have a file open, as far as we may see."""
    path = os.path.realpath(path)
    found = []
    for link in glob.glob("/proc/[0-9]*/fd/*"):
        try:
            if os.readlink(link) == path:
                found.append(link.split("/")[2])
        except OSError:
            pass
    return sorted(set(found))


def build(args):
    if users_of(args.image):
        raise DiskError(f"{args.image} is in use by process "
                        f"{', '.join(users_of(args.image))}. Shut TIMS down "
                        "and leave Hercules first")
    datasets = {}
    blocks = args.megabytes << 20 >> 12
    if os.path.exists(args.image) and not args.fresh:
        old = Reader(args.image)
        datasets, blocks = old.datasets, old.blocks

    def add(name, dataset):
        name, member = split_name(name)
        if member != bytes(8):
            datasets.setdefault(name + bytes(8), Dataset(LIBRARY))
        datasets[name + member] = dataset

    for item in args.streams:
        name, _, path = item.partition("=")
        with open(path, "rb") as f:
            add(name, Dataset(STREAM, f.read()))
    for item in args.default + args.text:
        name, _, path = item.partition("=")
        if (item in args.default and
                b"".join(split_name(name)) in datasets):
            continue
        with open(path, encoding="utf-8") as f:
            lines = [line.encode() for line in f.read().splitlines()]
        data = b"".join(struct.pack(">H", len(x)) + x for x in lines)
        add(name, Dataset(VARIABLE, data, records=len(lines)))
    with open(args.supervisor, "rb") as f:
        supervisor = f.read()
    left = write_volume(args.image, supervisor, datasets, blocks, args.name)
    print(f"{args.image}: {len(datasets)} datasets, {left // 256} MB free")


def check(args):
    volume = Reader(args.image)
    volume.check_libraries()
    print(f"{args.image}: volume {volume.name} is sound, "
          f"{len(volume.datasets)} datasets, "
          f"{volume.blocks - len(volume.used)} blocks free")


def list_datasets(args):
    for key, d in Reader(args.image).datasets.items():
        print(f"{join_name(key):<56} {FORMATS[d.form]:<9}{len(d.data):>10}")


def get(args):
    name, member = split_name(args.dataset)
    d = Reader(args.image).datasets.get(name + member)
    if d is None:
        raise DiskError(f"{args.dataset}: not found")
    if d.form == VARIABLE:
        data = b"".join(r + b"\n" for r in split_records(args.dataset, d.data))
    else:
        data = d.data
    sys.stdout.buffer.write(data)


def main():
    parser = argparse.ArgumentParser(description="TIMS system volumes")
    commands = parser.add_subparsers(required=True)
    p = commands.add_parser("build", help="create or upgrade a volume")
    p.add_argument("image")
    p.add_argument("supervisor")
    p.add_argument("streams", nargs="*", metavar="NAME=FILE")
    p.add_argument("--text", nargs="*", default=[], metavar="NAME=FILE")
    p.add_argument("--default", nargs="*", default=[], metavar="NAME=FILE",
                   help="like --text, but only if there is none yet")
    p.add_argument("--megabytes", type=int, default=64)
    p.add_argument("--name", default="TIMS01")
    p.add_argument("--fresh", action="store_true",
                   help="do not keep what is on an existing image")
    p.set_defaults(run=build)
    for name, run in (("check", check), ("list", list_datasets),
                      ("get", get)):
        p = commands.add_parser(name)
        p.add_argument("image")
        if name == "get":
            p.add_argument("dataset")
        p.set_defaults(run=run)
    args = parser.parse_args()
    try:
        args.run(args)
    except (DiskError, OSError) as error:
        sys.exit(f"mkdisk: {error}")


if __name__ == "__main__":
    main()

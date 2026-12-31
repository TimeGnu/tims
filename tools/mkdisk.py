#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 The TIMS contributors
"""Build a bootable TIMS disk image for an FBA device.

Layout, in 512-byte blocks:
    0        boot block: IPL PSW, channel program and its parameters
    1-15     reserved (the volume label will go here)
    16-      supervisor

There is no separate boot loader. At IPL the channel reads the first 24
bytes of block 0 and carries on with the CCWs it finds there. Those read
the rest of the block, then the supervisor, straight into storage.
"""
import argparse
import struct

BLOCK = 512
FIRST_BLOCK = 16
LOAD_ADDRESS = 0x10000
BLOCKS_PER_READ = 127           # a CCW count must fit in 16 bits

READ_IPL, READ, LOCATE, TRANSFER = 0x02, 0x42, 0x43, 0x08
CHAIN, SUPPRESS = 0x40, 0x20
LOCATE_READ = 0x06


def ccw(command, address, flags, count):
    """Return a format-0 CCW, the only kind IPL accepts."""
    if address >= 1 << 24:
        raise SystemExit("mkdisk: supervisor does not fit below 16 MB")
    return struct.pack(">IBBH", command << 24 | address, flags, 0, count)


def boot_block(blocks):
    reads = []
    done = 0
    while done < blocks:
        count = min(BLOCKS_PER_READ, blocks - done)
        reads.append((FIRST_BLOCK + done, count,
                      LOAD_ADDRESS + done * BLOCK))
        done += count

    program_at = 24
    parameters_at = program_at + 16 * len(reads)

    # Bytes 0-23: a disabled 31-bit PSW and the first two CCWs.
    block = struct.pack(">II", 0x00080000, 0x80000000 | LOAD_ADDRESS)
    block += ccw(READ_IPL, 0, CHAIN | SUPPRESS, BLOCK)
    block += ccw(TRANSFER, program_at, 0, 1)

    # A LOCATE and READ pair for each piece of the supervisor.
    parameters = b""
    for number, (first, count, address) in enumerate(reads):
        last = number == len(reads) - 1
        block += ccw(LOCATE, parameters_at + 8 * number, CHAIN, 8)
        block += ccw(READ, address, 0 if last else CHAIN, count * BLOCK)
        parameters += struct.pack(">BBHI", LOCATE_READ, 0, count, first)
    block += parameters

    if len(block) > BLOCK:
        raise SystemExit("mkdisk: supervisor is too large to boot")
    return block.ljust(BLOCK, b"\0")


def main():
    parser = argparse.ArgumentParser(description="Build a TIMS boot disk.")
    parser.add_argument("supervisor", help="flat supervisor binary")
    parser.add_argument("image", help="disk image to create")
    parser.add_argument("--megabytes", type=int, default=64)
    args = parser.parse_args()

    with open(args.supervisor, "rb") as f:
        supervisor = f.read()
    blocks = -(-len(supervisor) // BLOCK)
    size = args.megabytes << 20
    if (FIRST_BLOCK + blocks) * BLOCK > size:
        raise SystemExit("mkdisk: disk is too small")

    with open(args.image, "wb") as f:
        f.write(boot_block(blocks))
        f.seek(FIRST_BLOCK * BLOCK)
        f.write(supervisor)
        f.truncate(size)
    print(f"{args.image}: {args.megabytes} MB, supervisor {blocks} blocks")


if __name__ == "__main__":
    main()

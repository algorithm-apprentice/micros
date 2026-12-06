#!/usr/bin/env -S python3.15 -E -S -B

"""Translate the checked userland seed into a fresh ADR-0152 disk image."""

import argparse
import os
from pathlib import Path
import struct
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import generate_ramfs_seed as ramfs_seed


BLOCK_SIZE = 4096
DISK_BLOCKS = 512
INODE_COUNT = 128
INODE_MAP = 1
ZONE_MAP = 2
INODE_TABLE = 3
FIRST_DATA = 7
JOURNAL_BLOCKS = 13
DIRECT_COUNT = 8
NAME_MAX = 56
DIRENT = struct.Struct("<IHH56s")
INODE = struct.Struct("<6I4Q8II9I")
FNV_OFFSET = 14695981039346656037
FNV_PRIME = 1099511628211


def checksum(data):
    value = FNV_OFFSET
    for byte in data:
        value = ((value ^ byte) * FNV_PRIME) & ((1 << 64) - 1)
    return value


def seed_nodes(seed):
    data_offset = ramfs_seed.DATA_OFFSET
    if not data_offset <= len(seed) <= ramfs_seed.IMAGE_SIZE_MAX:
        raise ValueError("userland seed size is outside its bounds")
    magic, version, header_size, entry_size, capacity, count, reserved, size, image_size, digest, *tail = (
        ramfs_seed.HEADER.unpack_from(seed)
    )
    expected_header = (
        ramfs_seed.MAGIC, ramfs_seed.VERSION, ramfs_seed.HEADER_SIZE,
        ramfs_seed.ENTRY_SIZE, ramfs_seed.ENTRY_CAPACITY,
    )
    if (
        (magic, version, header_size, entry_size, capacity) != expected_header
        or not 1 <= count <= capacity or reserved or any(tail)
        or image_size != len(seed) or data_offset + size != len(seed)
        or digest != ramfs_seed.image_digest(seed)
        or any(seed[header_size + count * entry_size:data_offset])
    ):
        raise ValueError("invalid checked userland seed header")
    nodes = []
    names = set()
    payload_offset = 0
    for index in range(count):
        parent, length, mode, offset, extent, name, *tail = ramfs_seed.ENTRY.unpack_from(
            seed, header_size + index * entry_size,
        )
        directory = (mode & 0xF000) == 0x4000
        if (
            mode & ~0xF1FF or (mode & 0xF000) not in (0x4000, 0x8000)
            or length > NAME_MAX or any(name[length:]) or any(tail)
            or (directory and (offset or extent))
            or (not directory and offset != payload_offset)
            or extent > size - payload_offset
        ):
            raise ValueError(f"invalid seed entry {index}")
        name = name[:length]
        if index == 0:
            if parent != 0 or name or not directory:
                raise ValueError("invalid seed root")
        elif (parent >= index or not nodes[parent][4] or not name or name in (b".", b"..")
              or b"/" in name or b"\0" in name or (parent, name) in names):
            raise ValueError(f"invalid seed path at entry {index}")
        names.add((parent, name))
        nodes.append((parent, name, mode, seed[data_offset + offset:data_offset + offset + extent], directory))
        payload_offset += extent
    if payload_offset != size:
        raise ValueError("unused userland seed payload")
    return nodes


def build_image(seed):
    nodes = seed_nodes(seed)
    disk = bytearray(DISK_BLOCKS * BLOCK_SIZE)
    next_block = FIRST_DATA
    children = [[] for _ in nodes]

    def mark(map_block, index):
        disk[map_block * BLOCK_SIZE + index // 8] |= 1 << (index % 8)

    def allocate(content):
        nonlocal next_block
        if next_block >= DISK_BLOCKS - JOURNAL_BLOCKS:
            raise ValueError("root image exceeds its disk budget")
        block = next_block
        next_block += 1
        mark(ZONE_MAP, block)
        offset = block * BLOCK_SIZE
        disk[offset:offset + len(content)] = content
        return block

    for index, (parent, name, _, _, directory) in enumerate(nodes[1:], 2):
        children[parent].append((index, name, directory))
    mark(INODE_MAP, 0)
    for block in (*range(FIRST_DATA), *range(DISK_BLOCKS - JOURNAL_BLOCKS, DISK_BLOCKS)):
        mark(ZONE_MAP, block)
    for ino, (parent, _, mode, data, directory) in enumerate(nodes, 1):
        links = 1
        if directory:
            entries = ((ino, b".", True), (parent + 1, b"..", True), *children[ino - 1])
            data = b"".join(DIRENT.pack(number, len(name), 2 if is_dir else 1, name)
                            for number, name, is_dir in entries)
            data = data.ljust((len(data) + BLOCK_SIZE - 1) // BLOCK_SIZE * BLOCK_SIZE, b"\0")
            links = 2 + sum(is_dir for _, _, is_dir in children[ino - 1])
        blocks = [allocate(data[offset:offset + BLOCK_SIZE]) for offset in range(0, len(data), BLOCK_SIZE)]
        direct = (blocks[:DIRECT_COUNT] + [0] * DIRECT_COUNT)[:DIRECT_COUNT]
        indirect = blocks[DIRECT_COUNT:]
        indirect_block = allocate(struct.pack(f"<{len(indirect)}I", *indirect)) if indirect else 0
        mark(INODE_MAP, ino)
        INODE.pack_into(disk, INODE_TABLE * BLOCK_SIZE + ino * INODE.size,
                        mode, 1, 0, 0, links, 0, len(data), 0, 0, 0, *direct, indirect_block, *([0] * 9))
    struct.pack_into("<10I2Q", disk, 0, 0x3153464D, 1, BLOCK_SIZE, DISK_BLOCKS,
                     INODE_COUNT, INODE_MAP, ZONE_MAP, INODE_TABLE, FIRST_DATA, 1, 0, 1)
    struct.pack_into("<Q", disk, BLOCK_SIZE - 8, checksum(disk[:BLOCK_SIZE - 8]))
    return disk


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seed", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    try:
        disk = build_image(args.seed.read_bytes())
        args.output.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(dir=args.output.parent) as temporary:
            image = Path(temporary) / "mfs.img"
            image.write_bytes(disk)
            os.replace(image, args.output)
    except (OSError, ValueError, struct.error) as error:
        parser.exit(2, f"MFS root image: {error}\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

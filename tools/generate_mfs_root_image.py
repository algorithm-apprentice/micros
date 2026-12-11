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

from tools import check_application_elf
from tools import generate_ramfs_seed as ramfs_seed
from tools.user_elf_parse import load_elf


BLOCK_SIZE = 4096
ONDISK_VERSION = 2
DISK_BLOCKS = 512
MIN_DISK_BLOCKS = 64
MAX_DISK_BLOCKS = 32768
INODE_COUNT = 1024
INODE_MAP = 1
ZONE_MAP = 2
INODE_TABLE = 3
INODE_TABLE_BLOCKS = 32
FIRST_DATA = 35
JOURNAL_BLOCKS = 13
DIRECT_COUNT = 8
INDIRECT_ENTRIES = BLOCK_SIZE // 4
SINGLE_INDIRECT_END = DIRECT_COUNT + INDIRECT_ENTRIES
NAME_MAX = 56
DIRENT = struct.Struct("<IHH56s")
INODE = struct.Struct("<6I4Q8III8I")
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


def _merge_extra_nodes(nodes, extra_entries, extra_hardlinks=(), mode_overrides=()):
    nodes = list(nodes)
    paths = [""] * len(nodes)
    path_to_index = {"": 0}
    occupied_paths = {""}
    for index in range(1, len(nodes)):
        parent, name, _, _, _ = nodes[index]
        parent_path = paths[parent]
        full = f"{parent_path}/{name.decode('ascii')}"
        paths[index] = full
        path_to_index[full] = index
        occupied_paths.add(full)

    def ensure_dir(dir_path):
        if dir_path in path_to_index:
            idx = path_to_index[dir_path]
            if not nodes[idx][4]:
                raise ValueError(f"path component is not a directory: {dir_path}")
            return idx
        if dir_path in occupied_paths:
            raise ValueError(f"path component is not a directory: {dir_path}")
        parent_path, _, leaf = dir_path.rpartition("/")
        parent_idx = ensure_dir(parent_path)
        name_bytes = leaf.encode("ascii")
        if not name_bytes or len(name_bytes) > NAME_MAX or name_bytes in (b".", b".."):
            raise ValueError(f"invalid directory component: {dir_path}")
        idx = len(nodes)
        nodes.append((parent_idx, name_bytes, 0o40755, b"", True))
        paths.append(dir_path)
        path_to_index[dir_path] = idx
        occupied_paths.add(dir_path)
        return idx

    for guest_path, mode, data, is_dir in extra_entries:
        if (
            not guest_path.startswith("/")
            or "//" in guest_path
            or "\0" in guest_path
            or guest_path == "/"
            or (not is_dir and guest_path.endswith("/"))
        ):
            raise ValueError(f"invalid guest path: {guest_path}")
        clean = guest_path.rstrip("/")
        if is_dir:
            ensure_dir(clean)
            continue
        if clean in occupied_paths:
            raise ValueError(f"duplicate guest path: {clean}")
        parent_path, _, leaf = clean.rpartition("/")
        parent_idx = ensure_dir(parent_path)
        name_bytes = leaf.encode("ascii")
        if (
            not name_bytes
            or len(name_bytes) > NAME_MAX
            or b"\0" in name_bytes
            or name_bytes in (b".", b"..")
        ):
            raise ValueError(f"invalid file name: {clean}")
        idx = len(nodes)
        nodes.append((parent_idx, name_bytes, mode, data, False))
        paths.append(clean)
        path_to_index[clean] = idx
        occupied_paths.add(clean)

    hardlinks = []
    for link_path, target_path in extra_hardlinks:
        if (
            not link_path.startswith("/")
            or "//" in link_path
            or "\0" in link_path
            or link_path == "/"
            or link_path.endswith("/")
        ):
            raise ValueError(f"invalid hardlink path: {link_path}")
        if (
            not target_path.startswith("/")
            or "//" in target_path
            or "\0" in target_path
            or target_path == "/"
            or target_path.endswith("/")
        ):
            raise ValueError(f"invalid hardlink target: {target_path}")
        if target_path not in path_to_index:
            raise ValueError(f"hardlink target does not exist: {target_path}")
        target_idx = path_to_index[target_path]
        if nodes[target_idx][4]:
            raise ValueError(f"cannot hardlink directory: {target_path}")
        if link_path in occupied_paths:
            raise ValueError(f"duplicate hardlink path: {link_path}")
        parent_path, _, leaf = link_path.rpartition("/")
        parent_idx = ensure_dir(parent_path)
        name_bytes = leaf.encode("ascii")
        if (
            not name_bytes
            or len(name_bytes) > NAME_MAX
            or b"\0" in name_bytes
            or name_bytes in (b".", b"..")
        ):
            raise ValueError(f"invalid hardlink name: {link_path}")
        occupied_paths.add(link_path)
        hardlinks.append((parent_idx, name_bytes, target_idx))

    for guest_path, perm in mode_overrides:
        if (
            not guest_path.startswith("/")
            or "//" in guest_path
            or "\0" in guest_path
            or (guest_path != "/" and guest_path.endswith("/"))
        ):
            raise ValueError(f"invalid mode target path: {guest_path}")
        if not isinstance(perm, int) or isinstance(perm, bool) or perm < 0 or perm > 0o7777:
            raise ValueError(f"invalid mode value for {guest_path}: {perm!r}")
        key = "" if guest_path == "/" else guest_path
        if key not in path_to_index:
            if key in occupied_paths:
                raise ValueError(
                    f"cannot --set-mode on hardlink path; set mode on canonical target instead: {guest_path}"
                )
            raise ValueError(f"mode target does not exist: {guest_path}")
        idx = path_to_index[key]
        parent_idx, name_bytes, old_mode, data, is_dir = nodes[idx]
        nodes[idx] = (parent_idx, name_bytes, (old_mode & ~0o7777) | perm, data, is_dir)

    if len(nodes) >= INODE_COUNT:
        raise ValueError("MFS root image exceeds inode capacity")
    return nodes, hardlinks


def build_image(
    seed,
    *,
    extra_entries=(),
    extra_hardlinks=(),
    mode_overrides=(),
    disk_blocks=DISK_BLOCKS,
):
    if not MIN_DISK_BLOCKS <= disk_blocks <= MAX_DISK_BLOCKS:
        raise ValueError("MFS disk blocks outside valid range")
    nodes, hardlinks = _merge_extra_nodes(
        seed_nodes(seed), extra_entries, extra_hardlinks, mode_overrides
    )
    disk = bytearray(disk_blocks * BLOCK_SIZE)
    next_block = FIRST_DATA
    children = [[] for _ in nodes]
    link_counts = [1] * len(nodes)

    def mark(map_block, index):
        disk[map_block * BLOCK_SIZE + index // 8] |= 1 << (index % 8)

    def allocate(content):
        nonlocal next_block
        if len(content) > BLOCK_SIZE:
            raise ValueError("MFS block payload exceeds block size")
        if next_block >= disk_blocks - JOURNAL_BLOCKS:
            raise ValueError("root image exceeds its disk budget")
        block = next_block
        next_block += 1
        mark(ZONE_MAP, block)
        offset = block * BLOCK_SIZE
        disk[offset:offset + len(content)] = content
        return block

    for index, (parent, name, _, _, directory) in enumerate(nodes[1:], 2):
        children[parent].append((index, name, directory))
    for parent_idx, name_bytes, target_idx in hardlinks:
        children[parent_idx].append((target_idx + 1, name_bytes, False))
        link_counts[target_idx] += 1
    mark(INODE_MAP, 0)
    for block in (*range(FIRST_DATA), *range(disk_blocks - JOURNAL_BLOCKS, disk_blocks)):
        mark(ZONE_MAP, block)
    for ino, (parent, _, mode, data, directory) in enumerate(nodes, 1):
        links = link_counts[ino - 1]
        if directory:
            entries = ((ino, b".", True), (parent + 1, b"..", True), *children[ino - 1])
            data = b"".join(DIRENT.pack(number, len(name), 2 if is_dir else 1, name)
                            for number, name, is_dir in entries)
            data = data.ljust((len(data) + BLOCK_SIZE - 1) // BLOCK_SIZE * BLOCK_SIZE, b"\0")
            links = 2 + sum(is_dir for _, _, is_dir in children[ino - 1])
        blocks = [allocate(data[offset:offset + BLOCK_SIZE]) for offset in range(0, len(data), BLOCK_SIZE)]
        if directory and len(blocks) > 32:
            raise ValueError("MFS directory exceeds maximum directory blocks")
        direct = (blocks[:DIRECT_COUNT] + [0] * DIRECT_COUNT)[:DIRECT_COUNT]
        single = blocks[DIRECT_COUNT:SINGLE_INDIRECT_END]
        indirect_block = allocate(struct.pack(f"<{len(single)}I", *single)) if single else 0
        double_blocks = blocks[SINGLE_INDIRECT_END:]
        if len(blocks) > MAX_DISK_BLOCKS:
            raise ValueError("MFS file exceeds maximum file block limit")
        dindirect_block = 0
        if double_blocks:
            l2_blocks = []
            for idx in range(0, len(double_blocks), INDIRECT_ENTRIES):
                chunk = double_blocks[idx:idx + INDIRECT_ENTRIES]
                l2_blocks.append(allocate(struct.pack(f"<{len(chunk)}I", *chunk)))
            dindirect_block = allocate(struct.pack(f"<{len(l2_blocks)}I", *l2_blocks))
        mark(INODE_MAP, ino)
        INODE.pack_into(disk, INODE_TABLE * BLOCK_SIZE + ino * INODE.size,
                        mode, 1, 0, 0, links, 0, len(data), 0, 0, 0,
                        *direct, indirect_block, dindirect_block, *([0] * 8))
    struct.pack_into("<10I2Q", disk, 0, 0x3153464D, ONDISK_VERSION, BLOCK_SIZE, disk_blocks,
                     INODE_COUNT, INODE_MAP, ZONE_MAP, INODE_TABLE, FIRST_DATA, 1, 0, 1)
    struct.pack_into("<Q", disk, BLOCK_SIZE - 8, checksum(disk[:BLOCK_SIZE - 8]))
    return disk


def _parse_extra_entries(args):
    entries = []
    for path in args.add_dir:
        entries.append((path, 0o40755, b"", True))
    for spec in args.add_elf:
        guest_path, sep, host_str = spec.partition("=")
        if not sep or not guest_path or not host_str:
            raise ValueError(f"invalid --add-elf specification: {spec}")
        host_path = Path(host_str)
        image = load_elf(host_path)
        errors = check_application_elf.validate_elf(image)
        if errors:
            raise ValueError(f"{guest_path}: " + "; ".join(errors))
        entries.append((guest_path, 0o100755, bytes(image.data), False))
    for spec in args.add_text:
        guest_path, sep, text = spec.partition("=")
        if not sep or not guest_path:
            raise ValueError(f"invalid --add-text specification: {spec}")
        data = text.replace("\\n", "\n").encode("ascii")
        entries.append((guest_path, 0o100644, data, False))
    for spec in args.add_file:
        guest_path, sep, host_str = spec.partition("=")
        if not sep or not guest_path or not host_str or not guest_path.startswith("/"):
            raise ValueError(f"invalid --add-file specification: {spec}")
        host_file = Path(host_str)
        if host_file.is_symlink() or not host_file.is_file():
            raise ValueError(f"--add-file host path must be a regular file: {host_str}")
        entries.append((guest_path, 0o100644, host_file.read_bytes(), False))
    for spec in args.add_tree:
        guest_root, sep, host_str = spec.partition("=")
        if not sep or not guest_root or not host_str or not guest_root.startswith("/"):
            raise ValueError(f"invalid --add-tree specification: {spec}")
        host_root = Path(host_str)
        if not host_root.is_dir():
            raise ValueError(f"--add-tree host path is not a directory: {host_str}")
        clean_root = guest_root.rstrip("/")
        if not clean_root:
            raise ValueError(f"invalid --add-tree guest root: {spec}")
        entries.append((clean_root, 0o40755, b"", True))
        for item in sorted(host_root.rglob("*"), key=lambda p: p.relative_to(host_root).as_posix()):
            if item.is_symlink():
                raise ValueError(f"--add-tree refuses symlink: {item}")
            rel = item.relative_to(host_root).as_posix()
            guest_item = f"{clean_root}/{rel}"
            if item.is_dir():
                entries.append((guest_item, 0o40755, b"", True))
            elif item.is_file():
                entries.append((guest_item, 0o100644, item.read_bytes(), False))
            else:
                raise ValueError(f"--add-tree refuses special file: {item}")
    return entries


def _parse_extra_hardlinks(args):
    hardlinks = []
    for spec in args.add_hardlink:
        link_path, sep, target_path = spec.partition("=")
        if not sep or not link_path or not target_path:
            raise ValueError(f"invalid --add-hardlink specification: {spec}")
        hardlinks.append((link_path, target_path))
    for spec in args.add_hardlinks:
        target_path, sep, links_csv = spec.partition("=")
        if not sep or not target_path or not links_csv:
            raise ValueError(f"invalid --add-hardlinks specification: {spec}")
        for link_path in links_csv.split(","):
            if not link_path or ";" in link_path or "=" in link_path:
                raise ValueError(f"invalid link in --add-hardlinks: {spec}")
            hardlinks.append((link_path, target_path))
    return hardlinks


def _parse_mode_overrides(args):
    overrides = []
    for spec in args.set_mode:
        guest_path, sep, oct_str = spec.partition("=")
        if not sep or not guest_path or not oct_str:
            raise ValueError(f"invalid --set-mode specification: {spec}")
        if any(ch not in "01234567" for ch in oct_str) or len(oct_str) > 4:
            raise ValueError(f"invalid octal mode in --set-mode: {spec}")
        perm = int(oct_str, 8)
        if perm > 0o7777:
            raise ValueError(f"mode out of range in --set-mode: {spec}")
        overrides.append((guest_path, perm))
    return overrides


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seed", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--disk-blocks", type=int, default=DISK_BLOCKS)
    parser.add_argument("--add-dir", action="append", default=[])
    parser.add_argument("--add-elf", action="append", default=[])
    parser.add_argument("--add-text", action="append", default=[])
    parser.add_argument("--add-file", action="append", default=[])
    parser.add_argument("--add-tree", action="append", default=[])
    parser.add_argument("--add-hardlink", action="append", default=[])
    parser.add_argument("--add-hardlinks", action="append", default=[])
    parser.add_argument("--set-mode", action="append", default=[])
    args = parser.parse_args()
    try:
        extra_entries = _parse_extra_entries(args)
        extra_hardlinks = _parse_extra_hardlinks(args)
        mode_overrides = _parse_mode_overrides(args)
        disk = build_image(
            args.seed.read_bytes(),
            extra_entries=extra_entries,
            extra_hardlinks=extra_hardlinks,
            mode_overrides=mode_overrides,
            disk_blocks=args.disk_blocks,
        )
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

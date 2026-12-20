#!/usr/bin/env -S python3.15 -E -S -B

"""Build a Linux-interoperable ext2 root disk image from an MFS root image or host directory."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import generate_mfs_root_image as mfs_image


EXT2_SUPER_OFFSET = 1024
EXT2_MAGIC = 0xEF53
EXT2_BGD_SIZE = 32
EXT2_GOOD_OLD_REV = 0
EXT2_GOOD_OLD_INODE_SIZE = 128


def _mfs_read_inode(disk: bytes, ino: int):
    off = mfs_image.INODE_TABLE * mfs_image.BLOCK_SIZE + ino * mfs_image.INODE.size
    return mfs_image.INODE.unpack_from(disk, off)


def _mfs_read_file_bytes(disk: bytes, inode_fields) -> bytes:
    bs = mfs_image.BLOCK_SIZE
    size = inode_fields[6]
    direct = inode_fields[10:18]
    ind = inode_fields[18]
    dind = inode_fields[19]
    nblocks = (size + bs - 1) // bs
    out = bytearray()

    def get_block(logical: int) -> int:
        if logical < mfs_image.DIRECT_COUNT:
            return direct[logical]
        rem = logical - mfs_image.DIRECT_COUNT
        ppb = bs // 4
        if rem < ppb:
            if ind == 0:
                return 0
            return struct.unpack_from("<I", disk, ind * bs + rem * 4)[0]
        rem -= ppb
        if dind == 0:
            return 0
        l1 = rem // ppb
        l2 = rem % ppb
        sub = struct.unpack_from("<I", disk, dind * bs + l1 * 4)[0]
        if sub == 0:
            return 0
        return struct.unpack_from("<I", disk, sub * bs + l2 * 4)[0]

    for lb in range(nblocks):
        pb = get_block(lb)
        if pb == 0:
            out.extend(b"\x00" * bs)
        else:
            out.extend(disk[pb * bs : (pb + 1) * bs])
    return bytes(out[:size])


def extract_mfs_image_to_dir(mfs_path: Path, staging_dir: Path, *, rewrite_fstab: bool = True) -> None:
    """Extract an MFS v2 image tree (dirs, files, hardlinks, symlinks, modes) into staging_dir."""
    disk = mfs_path.read_bytes()
    if len(disk) < mfs_image.MIN_DISK_BLOCKS * mfs_image.BLOCK_SIZE:
        raise ValueError("MFS image is too small")
    magic = struct.unpack_from("<I", disk, 0)[0]
    if magic != 0x3153464D:
        raise ValueError(f"not an MFS v2 image (magic={magic:#x})")

    staging_dir.mkdir(parents=True, exist_ok=True)
    created_files: dict[int, Path] = {}
    deferred_modes: list[tuple[Path, int]] = []

    def walk(dir_ino: int, host_dir: Path) -> None:
        dir_fields = _mfs_read_inode(disk, dir_ino)
        dir_mode = dir_fields[0] & 0o7777
        raw_dir = _mfs_read_file_bytes(disk, dir_fields)
        for off in range(0, len(raw_dir), mfs_image.DIRENT.size):
            child_ino, name_len, _ftype, raw_name = mfs_image.DIRENT.unpack_from(raw_dir, off)
            if child_ino == 0 or name_len == 0:
                continue
            name = raw_name[:name_len].decode("ascii")
            if name in (".", ".."):
                continue
            child_path = host_dir / name
            child_fields = _mfs_read_inode(disk, child_ino)
            mode = child_fields[0]
            kind = mode & 0o170000
            perm = mode & 0o7777
            if kind == 0o040000:
                child_path.mkdir(exist_ok=True)
                walk(child_ino, child_path)
                deferred_modes.append((child_path, perm))
            elif kind == 0o120000:
                target = _mfs_read_file_bytes(disk, child_fields).decode("utf-8")
                os.symlink(target, child_path)
            elif kind == 0o100000:
                if child_ino in created_files:
                    os.link(created_files[child_ino], child_path)
                else:
                    payload = _mfs_read_file_bytes(disk, child_fields)
                    if rewrite_fstab and child_path == staging_dir / "etc" / "fstab":
                        text = payload.decode("utf-8")
                        text = text.replace("mfs / mfs ", "ext2 / ext2 ")
                        payload = text.encode("utf-8")
                    child_path.write_bytes(payload)
                    created_files[child_ino] = child_path
                    deferred_modes.append((child_path, perm))
        deferred_modes.append((host_dir, dir_mode))

    walk(1, staging_dir)
    for path, perm in deferred_modes:
        os.chmod(path, perm)


def normalize_ext2_root_ownership(image_path: Path) -> None:
    """Set uid=0 and gid=0 on every inode in an ext2 image so non-root mkfs.ext2 -d yields root:root."""
    data = bytearray(image_path.read_bytes())
    sb = data[EXT2_SUPER_OFFSET : EXT2_SUPER_OFFSET + 1024]
    magic = struct.unpack_from("<H", sb, 56)[0]
    if magic != EXT2_MAGIC:
        raise ValueError(f"not a valid ext2 image (magic={magic:#x})")
    inodes_count, blocks_count = struct.unpack_from("<II", sb, 0)
    first_data_block, log_block_size = struct.unpack_from("<II", sb, 20)
    blocks_per_group = struct.unpack_from("<I", sb, 32)[0]
    inodes_per_group = struct.unpack_from("<I", sb, 40)[0]
    rev_level = struct.unpack_from("<I", sb, 76)[0]
    inode_size = EXT2_GOOD_OLD_INODE_SIZE
    if rev_level != EXT2_GOOD_OLD_REV:
        inode_size = struct.unpack_from("<H", sb, 88)[0]
    bs = 1024 << log_block_size
    bgdt_block = 2 if bs == 1024 else 1
    group_count = (blocks_count - first_data_block + blocks_per_group - 1) // blocks_per_group

    for g in range(group_count):
        bgd_off = bgdt_block * bs + g * EXT2_BGD_SIZE
        inode_table_blk = struct.unpack_from("<I", data, bgd_off + 8)[0]
        table_base = inode_table_blk * bs
        group_inos = min(inodes_per_group, inodes_count - g * inodes_per_group)
        for idx in range(group_inos):
            ioff = table_base + idx * inode_size
            struct.pack_into("<H", data, ioff + 2, 0)    # i_uid low 16
            struct.pack_into("<H", data, ioff + 24, 0)   # i_gid low 16
            struct.pack_into("<HH", data, ioff + 120, 0, 0)  # osd2 linux i_uid_high, i_gid_high
    image_path.write_bytes(data)


def build_ext2_image_from_dir(
    root_dir: Path,
    output_path: Path,
    *,
    disk_blocks: int = 8192,
    block_size: int = 4096,
    inode_count: int = 4096,
    label: str = "micros-ext2",
) -> None:
    mkfs = shutil.which("mkfs.ext2") or "/usr/sbin/mkfs.ext2"
    e2fsck = shutil.which("e2fsck") or "/usr/sbin/e2fsck"
    if not os.access(mkfs, os.X_OK):
        raise RuntimeError(f"mkfs.ext2 not found or not executable: {mkfs}")
    if not os.access(e2fsck, os.X_OK):
        raise RuntimeError(f"e2fsck not found or not executable: {e2fsck}")

    output_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_out = output_path.with_suffix(output_path.suffix + ".tmp")
    tmp_out.unlink(missing_ok=True)
    try:
        cmd = [
            mkfs,
            "-q",
            "-b", str(block_size),
            "-N", str(inode_count),
            "-L", label,
            "-F",
            "-E", "root_owner=0:0",
            "-d", str(root_dir),
            str(tmp_out),
            str(disk_blocks),
        ]
        res = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=False)
        if res.returncode != 0:
            raise RuntimeError(f"mkfs.ext2 failed (rc={res.returncode}):\n{res.stdout}")
        normalize_ext2_root_ownership(tmp_out)
        chk = subprocess.run(
            [e2fsck, "-fn", str(tmp_out)],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=False,
        )
        if chk.returncode != 0:
            raise RuntimeError(f"e2fsck -fn failed on generated ext2 image:\n{chk.stdout}")
        os.replace(tmp_out, output_path)
    finally:
        tmp_out.unlink(missing_ok=True)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--mfs-image", type=Path, help="Existing MFS v2 root image to convert")
    source.add_argument("--root-dir", type=Path, help="Host directory tree to package into ext2")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--disk-blocks", type=int, default=8192)
    parser.add_argument("--block-size", type=int, default=4096, choices=(1024, 2048, 4096))
    parser.add_argument("--inodes", type=int, default=4096)
    parser.add_argument("--label", default="micros-ext2")
    args = parser.parse_args(argv)

    if args.mfs_image is not None:
        with tempfile.TemporaryDirectory(prefix="micros-ext2-stage-") as tmp:
            staging = Path(tmp) / "root"
            extract_mfs_image_to_dir(args.mfs_image, staging, rewrite_fstab=True)
            build_ext2_image_from_dir(
                staging,
                args.output,
                disk_blocks=args.disk_blocks,
                block_size=args.block_size,
                inode_count=args.inodes,
                label=args.label,
            )
    else:
        build_ext2_image_from_dir(
            args.root_dir,
            args.output,
            disk_blocks=args.disk_blocks,
            block_size=args.block_size,
            inode_count=args.inodes,
            label=args.label,
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

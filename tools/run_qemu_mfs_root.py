#!/usr/bin/env -S python3.15 -E -S -B

"""Drive the MFS-root shell twice using a single writable disk copy."""

import argparse
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import qemu_smoke_cli
from tools import generate_mfs_root_image as mfs_image
from tools.run_qemu_blk_reboot import build_smoke_argv


PASS = "MICROS_MFS_ROOT_TEST_PASS init=production shell=foreground resources=baseline"
WRITTEN = "MICROS_MFS_ROOT_DATA_WRITTEN"
PERSISTED = "MICROS_MFS_ROOT_DATA_PERSISTED"
HARD_LINK_COUNT = 130


def seed_hard_link_directory(disk):
    # Add a directory of names for one inode to the test's disposable disk only.
    block_size = mfs_image.BLOCK_SIZE
    entry_size = mfs_image.DIRENT.size
    image = bytearray(disk.read_bytes())
    inode_table = mfs_image.INODE_TABLE * block_size
    inode_map = mfs_image.INODE_MAP * block_size
    zone_map = mfs_image.ZONE_MAP * block_size
    directory, file = mfs_image.INODE_COUNT - 2, mfs_image.INODE_COUNT - 1
    if image[inode_map + directory // 8] & (3 << (directory % 8)):
        raise ValueError("hard-link fixture inode slots are already allocated")

    free_blocks = [block for block in range(mfs_image.FIRST_DATA, mfs_image.DISK_BLOCKS - mfs_image.JOURNAL_BLOCKS)
                   if not image[zone_map + block // 8] & (1 << (block % 8))]
    entries = ((directory, b".", 2), (1, b"..", 2), *(
        (file, f"h{index:03}".encode("ascii"), 1) for index in reversed(range(HARD_LINK_COUNT))
    ))
    data = b"".join(mfs_image.DIRENT.pack(inode, len(name), kind, name) for inode, name, kind in entries)
    blocks_needed = (len(data) + block_size - 1) // block_size
    if len(free_blocks) < blocks_needed or blocks_needed > mfs_image.DIRECT_COUNT:
        raise ValueError("hard-link fixture does not fit the seed volume")
    blocks = free_blocks[:blocks_needed]
    for index, block in enumerate(blocks):
        chunk = data[index * block_size:(index + 1) * block_size]
        image[zone_map + block // 8] |= 1 << (block % 8)
        image[block * block_size:block * block_size + block_size] = chunk.ljust(block_size, b"\0")

    direct = blocks + [0] * (mfs_image.DIRECT_COUNT - blocks_needed)
    mfs_image.INODE.pack_into(image, inode_table + directory * mfs_image.INODE.size,
                             0o40755, 1, 0, 0, 2, 0, blocks_needed * block_size,
                             0, 0, 0, *direct, 0, *([0] * 9))
    mfs_image.INODE.pack_into(image, inode_table + file * mfs_image.INODE.size,
                             0o100444, 1, 0, 0, HARD_LINK_COUNT, 0, 0,
                             0, 0, 0, *([0] * 18))
    image[inode_map + directory // 8] |= 3 << (directory % 8)

    root_inode = inode_table + mfs_image.INODE.size
    root_block = mfs_image.INODE.unpack_from(image, root_inode)[10] * block_size
    for offset in range(root_block + 2 * entry_size, root_block + block_size, entry_size):
        if not any(image[offset:offset + entry_size]):
            mfs_image.DIRENT.pack_into(image, offset, directory, len(b"hardlinks"), 2, b"hardlinks")
            break
    else:
        raise ValueError("root directory has no free hard-link fixture slot")
    root_links_offset = root_inode + 16
    root_links = struct.unpack_from("<I", image, root_links_offset)[0]
    struct.pack_into("<I", image, root_links_offset, root_links + 1)
    disk.write_bytes(image)


def reject_unformatted_disk(args, disk):
    with disk.open("wb") as image:
        image.truncate(args.seed_image.stat().st_size)
    argv = build_smoke_argv(args, disk, "MICROS_PANIC reason=bootstrap-failure")
    argv.extend((
        "--expect", "panic", "--require-panic-report", "--forbid-pattern", r"micros\$ .*",
        "--pattern", "MICROS_BOOTSTRAP_FAILURE reason=service-fault "
        "service=0x0000000000000006 endpoint=0x[0-9a-f]{16} phase=failed state=starting "
        "detail=0x0000000000000000",
    ))
    status = qemu_smoke_cli.main(argv)
    if status == 0 and any(disk.read_bytes()):
        print("unformatted MFS disk changed during failed boot", file=sys.stderr)
        return 1
    return status


def shell_boot(args, disk, *, write):
    probe = "/sbin/persist write" if write else "/sbin/persist verify"
    expected = WRITTEN if write else PERSISTED
    argv = build_smoke_argv(args, disk, PASS)
    argv.extend(("--forbid-marker", PERSISTED if write else WRITTEN, "--report-transcript"))
    commands = (
        ("echo hello micros", ("hello micros",)),
        (probe, ("MICROS_VM_FILE_PAGE_PASS", expected)),
        ("cat /persist/data", ("mfs descriptor data",)),
        ("ls /listing", tuple(f"n{index:02}" for index in range(65))),
        ("ls /hardlinks", tuple(f"h{index:03}" for index in range(HARD_LINK_COUNT))),
        ("ps", ("PID PPID STATE COMMAND", "1 0 RUN init", "2 1 RUN sh", "9 2 RUN ps")),
        ("exit", (PASS, "MICROS_VM_FILE_LEAVES_PASS private=distinct permissions=read-only,nx")),
    )
    for line in ("MICROS_INIT_TEST_READY pid=1", "micros shell 0.1.0"):
        argv.extend(("--exact-transcript-line", line))
    for command, lines in commands:
        argv.extend(("--serial-input-step-trigger", "micros$ ",
                     "--serial-input-step-hex", (command + "\r").encode("ascii").hex(),
                     "--exact-transcript-line", "micros$ " + command))
        for line in lines:
            argv.extend(("--exact-transcript-line", line))
    return qemu_smoke_cli.main(argv)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"))
    parser.add_argument("--kernel", type=Path, required=True)
    parser.add_argument("--seed-image", type=Path, required=True)
    parser.add_argument("--marker", action="append", default=[])
    parser.add_argument("--timeout", type=float, default=180)
    args = parser.parse_args(argv)

    with tempfile.TemporaryDirectory(prefix="micros-mfs-root-") as temporary:
        blank_status = reject_unformatted_disk(args, Path(temporary) / "blank.img")
        if blank_status != 0:
            return blank_status
        disk = Path(temporary) / "mfs-root.img"
        shutil.copyfile(args.seed_image, disk)
        seed_hard_link_directory(disk)
        first = shell_boot(args, disk, write=True)
        if first != 0:
            return first
        return shell_boot(args, disk, write=False)


if __name__ == "__main__":
    raise SystemExit(main())

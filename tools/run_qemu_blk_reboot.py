#!/usr/bin/env -S python3.15 -E -S -B

import argparse
import os
import sys
import tempfile
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import qemu_smoke_cli


def parse_args(argv=None):
    parser = argparse.ArgumentParser(
        description=(
            "Run a two-boot RISC-V64 QEMU VirtIO-blk persistence test "
            "against one shared raw disk image"
        )
    )
    parser.add_argument(
        "--qemu",
        default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"),
    )
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--disk-bytes", type=int, default=262144)
    parser.add_argument("--timeout", type=int, default=180)
    parser.add_argument("--boot1-marker", required=True)
    parser.add_argument("--boot2-marker", required=True)
    parser.add_argument("--marker", action="append", default=[])
    return parser.parse_args(argv)


def build_smoke_argv(args, disk_path, phase_marker):
    argv = [
        "--qemu",
        args.qemu,
        "--kernel",
        str(args.kernel),
        "--virtio-blk-drive",
        str(disk_path),
        "--require-fdt-events",
        "--require-fdt-reservations",
        "--require-trap-ready",
        "--require-frame-allocator-ready",
        "--require-mmu-ready",
        "--require-frame-ownership-ready",
        "--require-objects-ready",
        "--timeout",
        str(args.timeout),
    ]
    for marker in args.marker:
        argv.extend(["--marker", marker])
    argv.extend(["--marker", phase_marker])
    return argv


def main(argv=None):
    args = parse_args(argv)
    if args.disk_bytes <= 0 or args.disk_bytes % 512 != 0:
        print("disk-bytes must be a positive multiple of 512", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="micros-blk-reboot-") as tmp:
        disk_path = Path(tmp) / "virtio-blk.img"
        with disk_path.open("wb") as handle:
            handle.truncate(args.disk_bytes)

        boot1_status = qemu_smoke_cli.main(
            build_smoke_argv(args, disk_path, args.boot1_marker)
        )
        if boot1_status != 0:
            return boot1_status

        boot2_status = qemu_smoke_cli.main(
            build_smoke_argv(args, disk_path, args.boot2_marker)
        )
        return boot2_status


if __name__ == "__main__":
    raise SystemExit(main())

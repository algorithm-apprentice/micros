#!/usr/bin/env -S python3.15 -E -S -B

"""Drive the MFS-root shell twice using a single writable disk copy."""

import argparse
import os
from pathlib import Path
import shutil
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import qemu_smoke_cli
from tools.run_qemu_blk_reboot import build_smoke_argv


PASS = "MICROS_MFS_ROOT_TEST_PASS init=production shell=foreground resources=baseline"
WRITTEN = "MICROS_MFS_ROOT_DATA_WRITTEN"
PERSISTED = "MICROS_MFS_ROOT_DATA_PERSISTED"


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
        (probe, (expected,)),
        ("cat /persist/data", ("mfs descriptor data",)),
        ("ls /listing", tuple(f"n{index:02}" for index in range(65))),
        ("ps", ("PID PPID STATE COMMAND", "1 0 RUN init", "2 1 RUN sh", "7 2 RUN ps")),
        ("exit", (PASS,)),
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
        first = shell_boot(args, disk, write=True)
        if first != 0:
            return first
        return shell_boot(args, disk, write=False)


if __name__ == "__main__":
    raise SystemExit(main())

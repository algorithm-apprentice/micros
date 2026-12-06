#!/usr/bin/env -S python3.15 -E -S -B

import argparse
from dataclasses import replace
import os
import selectors
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import qemu_smoke_cli
from tools.qemu_smoke_arguments import parse_arguments
from tools.qemu_smoke_command import build_qemu_command
from tools.qemu_smoke_outcome import classify_smoke, print_tap_result
from tools.qemu_smoke_records import QemuResult, SmokeOutcome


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
    parser.add_argument("--cut-at-boot1-marker", action="store_true")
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


def run_until_cut(command, timeout, marker):
    deadline = time.monotonic() + timeout
    output = bytearray()
    line_start = 0
    marker_bytes = marker.encode("utf-8")
    cut = False
    timed_out = False
    with subprocess.Popen(
        command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
    ) as process:
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(process.stdout, selectors.EVENT_READ)
                while True:
                    remaining = deadline - time.monotonic()
                    if remaining <= 0 or not selector.select(remaining):
                        timed_out = True
                        process.kill()
                        break
                    chunk = os.read(process.stdout.fileno(), 4096)
                    if not chunk:
                        break
                    output.extend(chunk)
                    last_newline = output.rfind(b"\n", line_start)
                    if last_newline < line_start:
                        continue
                    lines = output[line_start:last_newline].split(b"\n")
                    line_start = last_newline + 1
                    if any(line.removesuffix(b"\r") == marker_bytes for line in lines):
                        if process.poll() is None:
                            process.kill()
                            cut = True
                        break
            try:
                trailing, _ = process.communicate(timeout=max(0, deadline - time.monotonic()))
            except subprocess.TimeoutExpired:
                timed_out = True
                process.kill()
                trailing, _ = process.communicate()
            output.extend(trailing)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
    return QemuResult(
        output=output.decode("utf-8", errors="replace"), return_code=process.returncode,
        timed_out=timed_out,
    ), cut


def run_crash_boot(args, disk_path):
    arguments = parse_arguments(build_smoke_argv(args, disk_path, args.boot1_marker))
    command = build_qemu_command(qemu=args.qemu, kernel=str(args.kernel.resolve()),
                                 virtio_blk_drive=str(disk_path))
    try:
        result, cut = run_until_cut(command, args.timeout, args.boot1_marker)
    except FileNotFoundError:
        print(f"QEMU executable not found: {args.qemu}", file=sys.stderr)
        return 2
    witnessed = (
        cut and result.return_code == -signal.SIGKILL
        and result.output.splitlines().count(args.boot1_marker) == 1
        and args.boot2_marker not in result.output.splitlines()
    )
    checked = replace(result, return_code=0 if witnessed else result.return_code)
    outcome = classify_smoke(
        output=checked.output, return_code=checked.return_code, timed_out=checked.timed_out,
        markers=arguments.marker, require_fdt_events=True, require_fdt_reservations=True,
    )
    accepted = witnessed and qemu_smoke_cli._matches_observed_run(
        arguments, checked, outcome, SmokeOutcome.PASS, None, None,
    )
    if not accepted:
        return print_tap_result(outcome, result, command, accepted=False)
    print("TAP version 13\nok 1 - QEMU power cut observed after the durable guest marker")
    return 0


def main(argv=None):
    args = parse_args(argv)
    if args.disk_bytes <= 0 or args.disk_bytes % 512 != 0:
        print("disk-bytes must be a positive multiple of 512", file=sys.stderr)
        return 2
    if args.cut_at_boot1_marker and args.boot1_marker == args.boot2_marker:
        print("power-cut and recovery markers must be distinct", file=sys.stderr)
        return 2

    with tempfile.TemporaryDirectory(prefix="micros-blk-reboot-") as tmp:
        disk_path = Path(tmp) / "virtio-blk.img"
        with disk_path.open("wb") as handle:
            handle.truncate(args.disk_bytes)

        if args.cut_at_boot1_marker:
            boot1_status = run_crash_boot(args, disk_path)
        else:
            boot1_status = qemu_smoke_cli.main(build_smoke_argv(args, disk_path, args.boot1_marker))
        if boot1_status != 0:
            return boot1_status

        boot2_args = build_smoke_argv(args, disk_path, args.boot2_marker)
        if args.cut_at_boot1_marker:
            boot2_args.extend(("--forbid-marker", args.boot1_marker,
                               "--exact-transcript-line", args.boot2_marker))
        boot2_status = qemu_smoke_cli.main(boot2_args)
        return boot2_status


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env -S python3.15 -E -S -B

from __future__ import annotations

import argparse
import os
import selectors
import subprocess
import sys
import time
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import qemu_smoke_cli
from tools.qemu_smoke_command import build_qemu_command


def parse_args(argv=None):
    parser = argparse.ArgumentParser(
        description=(
            "Run the RISC-V64 QEMU production shutdown (poweroff) and "
            "live OpenSBI cold-reboot integration gate"
        )
    )
    parser.add_argument(
        "--qemu",
        default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"),
    )
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--timeout", type=int, default=120)
    return parser.parse_args(argv)


def run_phase1_poweroff(args) -> int:
    cmd_hex = "/sbin/shutdowntest poweroff\r".encode("ascii").hex()
    smoke_argv = [
        "--qemu",
        args.qemu,
        "--kernel",
        str(args.kernel),
        "--marker",
        "MICROS_BOOT 0.1.0",
        "--marker",
        "MICROS_FDT_READY",
        "--marker",
        "MICROS_SHUTDOWN_AUTH_PASS",
        "--marker",
        "MICROS_SHUTDOWN_GRACEFUL_SIGTERM_PASS",
        "--marker",
        "MICROS_SYSTEM_SHUTDOWN mode=poweroff",
        "--serial-input-step-trigger",
        "micros$ ",
        "--serial-input-step-hex",
        cmd_hex,
        "--report-transcript",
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
    return qemu_smoke_cli.main(smoke_argv)


def run_phase2_live_cold_reboot(args) -> int:
    command = [
        arg
        for arg in build_qemu_command(qemu=args.qemu, kernel=str(args.kernel))
        if arg != "-no-reboot"
    ]
    steps = [
        (b"micros$ ", b"/sbin/shutdowntest reboot\r"),
        (b"micros$ ", b"/sbin/shutdowntest poweroff-now\r"),
    ]
    step_idx = 0
    search_offset = 0
    output = bytearray()
    deadline = time.monotonic() + args.timeout
    timed_out = False

    with subprocess.Popen(
        command,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    ) as proc:
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(proc.stdout, selectors.EVENT_READ)
                while True:
                    remaining = deadline - time.monotonic()
                    if remaining <= 0:
                        timed_out = True
                        proc.kill()
                        break
                    events = selector.select(min(remaining, 0.25))
                    if not events:
                        if proc.poll() is not None:
                            break
                        continue
                    chunk = os.read(proc.stdout.fileno(), 4096)
                    if not chunk:
                        break
                    output.extend(chunk)
                    while step_idx < len(steps):
                        trigger, payload = steps[step_idx]
                        pos = output.find(trigger, search_offset)
                        if pos < 0:
                            break
                        search_offset = pos + len(trigger)
                        if proc.stdin is not None:
                            proc.stdin.write(payload)
                            proc.stdin.flush()
                        step_idx += 1
        finally:
            if proc.stdin is not None:
                proc.stdin.close()
            if proc.poll() is None:
                proc.kill()
            rc = proc.wait(timeout=10)

    text = output.decode("utf-8", errors="replace").replace("\r\n", "\n")
    boot_count = text.count("MICROS_BOOT 0.1.0")
    ok = (
        not timed_out
        and rc == 0
        and step_idx == len(steps)
        and "MICROS_PANIC" not in text
        and "MICROS_SHUTDOWN_PROBE_FAIL" not in text
        and "MICROS_SHUTDOWN_REBOOT_BEGIN" in text
        and "MICROS_SYSTEM_SHUTDOWN mode=reboot" in text
        and boot_count == 2
        and "MICROS_SHUTDOWN_SECOND_BOOT_PASS" in text
        and "MICROS_SYSTEM_SHUTDOWN mode=poweroff" in text
    )
    print("TAP version 13")
    if ok:
        print("ok 1 - QEMU live cold-reboot observed 2 boots and clean second-boot poweroff")
        return 0
    print("not ok 1 - QEMU live cold-reboot failed")
    print(f"# rc={rc} timed_out={timed_out} step_idx={step_idx} boot_count={boot_count}")
    for line in text.splitlines()[-60:]:
        print(f"# {line}")
    return 1


def main(argv=None) -> int:
    args = parse_args(argv)
    status = run_phase1_poweroff(args)
    if status != 0:
        return status
    return run_phase2_live_cold_reboot(args)


if __name__ == "__main__":
    raise SystemExit(main())

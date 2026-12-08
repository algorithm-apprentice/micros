#!/usr/bin/env -S python3.15 -E -S -B

from __future__ import annotations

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
            "Run the RISC-V64 QEMU dynamic IRQ routing, shared interrupt, "
            "and UART coexistence integration test"
        )
    )
    parser.add_argument(
        "--qemu",
        default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"),
    )
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--disk-bytes", type=int, default=262144)
    parser.add_argument("--timeout", type=int, default=180)
    return parser.parse_args(argv)


def main(argv=None):
    args = parse_args(argv)
    with tempfile.TemporaryDirectory(prefix="micros-irq-routing-") as tmpdir:
        disk_path = Path(tmpdir) / "irq_routing_virtio.img"
        disk_path.write_bytes(b"\x00" * args.disk_bytes)
        smoke_argv = [
            "--qemu",
            args.qemu,
            "--kernel",
            str(args.kernel),
            "--virtio-blk-drive",
            str(disk_path),
            "--marker",
            "MICROS_BOOT 0.1.0",
            "--marker",
            "MICROS_FDT_READY",
            "--marker",
            "MICROS_TRAP_READY",
            "--marker",
            "MICROS_IRQ_ROUTING_TEST_PASS shared=ok uart_coexist=ok "
            "policy_revoke=ok async_virtio=3 unrouted=ok",
            "--serial-input-step-trigger",
            "IRQ_COEX_READY",
            "--serial-input-step-hex",
            "6f6b0d",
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


if __name__ == "__main__":
    raise SystemExit(main())

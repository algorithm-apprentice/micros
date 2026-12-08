#!/usr/bin/env -S python3.15 -E -S -B

from __future__ import annotations

import argparse
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import check_user_elf
from tools import generate_bootstrap_fixture


REQUIRED_SYMBOLS = (
    "micros_ipc_async_test_config",
    "micros_ipc_async_test_close_ephemeral",
    "micros_ipc_async_test_report",
)


def render_fixture(elf_bytes: bytes) -> str:
    image = check_user_elf.parse_elf(elf_bytes)
    desc = generate_bootstrap_fixture._validated_descriptor(image, "ipc_async_probe")
    symbols = desc["symbols"]
    for sym in REQUIRED_SYMBOLS:
        if sym not in symbols:
            raise check_user_elf.ElfFormatError(f"missing symbol {sym}")

    out = [
        '#include "kernel/tests/ipc/ipc_async_test_image.h"',
        "",
    ]
    out.extend(generate_bootstrap_fixture._render_segment_bytes(desc))
    out.append("const struct micros_bootstrap_image micros_ipc_async_probe_image =")
    img_lines = generate_bootstrap_fixture._render_image(desc, 1)
    # Strip trailing comma from array element rendering
    if img_lines[-1].endswith(","):
        img_lines[-1] = img_lines[-1][:-1] + ";"
    out.extend(img_lines)
    out.extend(
        (
            "",
            "const uint64_t micros_ipc_async_config_address =",
            f"    UINT64_C(0x{symbols['micros_ipc_async_test_config'].value:016x});",
            "const uint64_t micros_ipc_async_close_address =",
            f"    UINT64_C(0x{symbols['micros_ipc_async_test_close_ephemeral'].value:016x});",
            "const uint64_t micros_ipc_async_report_address =",
            f"    UINT64_C(0x{symbols['micros_ipc_async_test_report'].value:016x});",
            "",
        )
    )
    return "\n".join(out)


def parse_args(argv=None):
    parser = argparse.ArgumentParser(
        description="Generate embedded user ELF fixture for test-qemu-ipc-async"
    )
    parser.add_argument("--elf", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    return parser.parse_args(argv)


def main(argv=None):
    args = parse_args(argv)
    rendered = render_fixture(args.elf.read_bytes())
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(rendered, encoding="ascii")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

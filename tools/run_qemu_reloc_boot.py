#!/usr/bin/env -S python3.15 -E -S -B

"""Boot an unmodified flat micros.Image at a non-0x80000000 DRAM base in QEMU (ADR-0264)."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import qemu_smoke_cli


def _u64_to_le_words_of_be(value: int) -> tuple[int, int]:
    """Encode a 64-bit integer as two little-endian u32 immediates that store BE bytes."""
    be_bytes = struct.pack(">Q", value)
    w0, w1 = struct.unpack("<II", be_bytes)
    return w0, w1


def _parse_memory_bytes(memory: str) -> int:
    text = memory.strip().upper()
    if text.endswith("G"):
        return int(text[:-1]) * (1024 ** 3)
    if text.endswith("M"):
        return int(text[:-1]) * (1024 ** 2)
    return int(text, 0)


def build_reloc_stub(
    *,
    clang: str,
    ld_lld: str,
    objcopy: str,
    stub_source: Path,
    out_bin: Path,
    old_mem_base: int,
    old_mem_size: int,
    new_mem_base: int,
    new_mem_size: int,
    target_image_pa: int,
) -> None:
    ob0, ob1 = _u64_to_le_words_of_be(old_mem_base)
    os0, os1 = _u64_to_le_words_of_be(old_mem_size)
    nb0, nb1 = _u64_to_le_words_of_be(new_mem_base)
    ns0, ns1 = _u64_to_le_words_of_be(new_mem_size)

    work_dir = out_bin.parent
    obj_path = work_dir / "booti_reloc_stub.o"
    elf_path = work_dir / "booti_reloc_stub.elf"
    ld_path = work_dir / "booti_reloc_stub.ld"
    ld_path.write_text(
        "OUTPUT_ARCH(riscv)\n"
        "ENTRY(_start)\n"
        "SECTIONS {\n"
        "  . = 0x80200000;\n"
        "  .text : { KEEP(*(.text.boot)) *(.text*) }\n"
        "}\n",
        encoding="ascii",
    )
    compile_cmd = [
        clang,
        "--target=riscv64-unknown-elf",
        "-march=rv64imac_zicsr_zifencei",
        "-mabi=lp64",
        "-mcmodel=medany",
        f"-DRELOC_OLD_BASE_W0=0x{ob0:08x}",
        f"-DRELOC_OLD_BASE_W1=0x{ob1:08x}",
        f"-DRELOC_OLD_SIZE_W0=0x{os0:08x}",
        f"-DRELOC_OLD_SIZE_W1=0x{os1:08x}",
        f"-DRELOC_NEW_BASE_W0=0x{nb0:08x}",
        f"-DRELOC_NEW_BASE_W1=0x{nb1:08x}",
        f"-DRELOC_NEW_SIZE_W0=0x{ns0:08x}",
        f"-DRELOC_NEW_SIZE_W1=0x{ns1:08x}",
        f"-DRELOC_TARGET_IMAGE_PA=0x{target_image_pa:x}",
        "-c",
        str(stub_source),
        "-o",
        str(obj_path),
    ]
    subprocess.run(compile_cmd, check=True)
    subprocess.run(
        [ld_lld, "-T", str(ld_path), str(obj_path), "-o", str(elf_path)],
        check=True,
    )
    subprocess.run(
        [objcopy, "-O", "binary", str(elf_path), str(out_bin)],
        check=True,
    )


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"))
    parser.add_argument("--clang", default=os.environ.get("MICROS_CLANG", "clang"))
    parser.add_argument("--ld-lld", default=os.environ.get("MICROS_LD_LLD", "ld.lld"))
    parser.add_argument("--objcopy", required=True)
    parser.add_argument("--image", required=True, type=Path)
    parser.add_argument("--memory", default="2G")
    parser.add_argument("--smp", type=int, default=4)
    parser.add_argument("--dram-base", required=True, type=lambda s: int(s, 0))
    parser.add_argument("--dram-size", required=True, type=lambda s: int(s, 0))
    parser.add_argument("--text-offset", default=0x200000, type=lambda s: int(s, 0))
    parser.add_argument("--timeout", type=int, default=120)
    parser.add_argument("--marker", action="append", default=[])
    parser.add_argument("--serial-input-step-trigger", action="append", default=[])
    parser.add_argument("--serial-input-step-hex", action="append", default=[])
    args = parser.parse_args(argv)

    old_mem_base = 0x80000000
    old_mem_size = _parse_memory_bytes(args.memory)
    target_image_pa = args.dram_base + args.text_offset
    if (
        args.dram_base < old_mem_base
        or args.dram_base + args.dram_size > old_mem_base + old_mem_size
    ):
        raise ValueError(
            f"relocated DRAM [0x{args.dram_base:x}, +0x{args.dram_size:x}) exceeds "
            f"QEMU backing RAM [0x{old_mem_base:x}, +0x{old_mem_size:x})"
        )

    stub_source = Path(__file__).resolve().parent / "booti_reloc_stub.S"
    with tempfile.TemporaryDirectory(prefix="micros-reloc-boot-") as tmp:
        stub_bin = Path(tmp) / "booti_reloc_stub.bin"
        build_reloc_stub(
            clang=args.clang,
            ld_lld=args.ld_lld,
            objcopy=args.objcopy,
            stub_source=stub_source,
            out_bin=stub_bin,
            old_mem_base=old_mem_base,
            old_mem_size=old_mem_size,
            new_mem_base=args.dram_base,
            new_mem_size=args.dram_size,
            target_image_pa=target_image_pa,
        )
        smoke_argv = [
            "--qemu", args.qemu,
            "--smp", str(args.smp),
            "--memory", args.memory,
            "--kernel", str(stub_bin),
            "--loader-file", f"0x{target_image_pa:x}:{args.image.resolve()}",
            "--marker", f"MICROS_FDT_MEMORY base=0x{args.dram_base:016x} size=0x{args.dram_size:016x}",
            "--marker", (
                f"MICROS_KERNEL_MAP vbase=0xffffffff80000000 "
                f"pbase=0x{target_image_pa:016x} physmap=0xffffffc000000000"
            ),
            "--require-fdt-events",
            "--require-fdt-reservations",
            "--require-trap-ready",
            "--require-frame-allocator-ready",
            "--require-mmu-ready",
            "--require-frame-ownership-ready",
            "--require-objects-ready",
            "--timeout", str(args.timeout),
        ]
        for marker in args.marker:
            smoke_argv.extend(("--marker", marker))
        for trig, hex_data in zip(
            args.serial_input_step_trigger, args.serial_input_step_hex, strict=True
        ):
            smoke_argv.extend(
                ("--serial-input-step-trigger", trig, "--serial-input-step-hex", hex_data)
            )
        return qemu_smoke_cli.main(smoke_argv)


if __name__ == "__main__":
    raise SystemExit(main())

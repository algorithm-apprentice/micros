#!/usr/bin/env -S python3.15 -E -S -B
"""Assemble an installable Clang/LLD RV64IMAC LP64 --sysroot for micros (Milestone 21.1)."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys


def _copy_header_tree(src: Path, dst: Path) -> None:
    for item in sorted(src.rglob("*.h")):
        rel = item.relative_to(src)
        target = dst / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(item, target)


def _write_executable(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="ascii")
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", required=True, type=Path)
    parser.add_argument("--sysroot", required=True, type=Path)
    parser.add_argument("--clang", required=True)
    parser.add_argument("--lld", required=True)
    parser.add_argument("--stub-asm", required=True, type=Path)
    parser.add_argument("--ldso", required=True, type=Path)
    args = parser.parse_args(argv)

    repo = args.repo_root.resolve()
    sysroot = args.sysroot.resolve()
    inc_dir = sysroot / "usr" / "include"
    lib_dir = sysroot / "usr" / "lib"
    bin_dir = sysroot / "bin"

    if sysroot.exists():
        shutil.rmtree(sysroot)
    inc_dir.mkdir(parents=True, exist_ok=True)
    lib_dir.mkdir(parents=True, exist_ok=True)
    bin_dir.mkdir(parents=True, exist_ok=True)

    # 1. Populate usr/include with POSIX.1-2024 + XSI and BSD compatibility headers.
    _copy_header_tree(repo / "include" / "posix", inc_dir)
    _copy_header_tree(repo / "include" / "bsd", inc_dir)
    (inc_dir / "micros").mkdir(parents=True, exist_ok=True)
    shutil.copy2(repo / "include" / "micros" / "load_info.h", inc_dir / "micros" / "load_info.h")

    # 2. Build usr/lib/libc.so stub shared library from generated stub assembly.
    stub_obj = lib_dir / ".libc_stub.o"
    base_cc = [
        args.clang,
        "--target=riscv64-unknown-elf",
        "-march=rv64imac_zicsr_zifencei",
        "-mabi=lp64",
        "-mcmodel=medany",
        "-mno-save-restore",
        "-fno-stack-protector",
        "-fno-unwind-tables",
        "-fno-asynchronous-unwind-tables",
        "-fPIC",
    ]
    subprocess.run([*base_cc, "-c", str(args.stub_asm), "-o", str(stub_obj)], check=True)
    subprocess.run(
        [
            args.lld,
            "-shared",
            "-soname", "libc.so",
            "-z", "relro",
            "-z", "now",
            "-z", "max-page-size=4096",
            "-z", "common-page-size=4096",
            "--no-relax",
            str(stub_obj),
            "-o", str(lib_dir / "libc.so"),
        ],
        check=True,
    )
    stub_obj.unlink()

    # 3. Linker scripts for standard POSIX/BSD library flags (-lm, -lpthread, -ldl, -lrt, -lutil).
    for lib_name in ("libm.so", "libpthread.so", "libdl.so", "librt.so", "libutil.so"):
        (lib_dir / lib_name).write_text("INPUT(libc.so)\n", encoding="ascii")

    # 4. Build usr/lib/crt0.o (PIE startup object calling setprogname + main).
    res_dir = subprocess.run(
        [args.clang, "-print-resource-dir"],
        stdout=subprocess.PIPE, text=True, check=True,
    ).stdout.strip()
    subprocess.run(
        [
            *base_cc[:-1],
            "-fPIE",
            "-Os",
            "-nostdinc",
            "-isystem", str(inc_dir),
            "-isystem", str(Path(res_dir) / "include"),
            "-c", str(repo / "lib" / "bsd" / "crt0_pie.c"),
            "-o", str(lib_dir / "crt0.o"),
        ],
        check=True,
    )

    # 5. Copy runtime dynamic linker /lib/ld.so into usr/lib/ld.so.
    shutil.copy2(args.ldso, lib_dir / "ld.so")

    # 6. Install micros-rv64-cc wrapper and binutils shims into sysroot/bin/.
    clang_path = Path(args.clang).resolve()
    clang_bin_dir = clang_path.parent
    clang_suffix = ""
    if "-" in clang_path.name and clang_path.name.rsplit("-", 1)[1].isdigit():
        clang_suffix = "-" + clang_path.name.rsplit("-", 1)[1]
    cc_driver = repo / "tools" / "micros-rv64-cc"
    _write_executable(
        bin_dir / "micros-rv64-cc",
        "#!/bin/sh\n"
        f'export MICROS_SYSROOT="${{MICROS_SYSROOT:-{sysroot}}}"\n'
        f'export MICROS_CLANG="${{MICROS_CLANG:-{args.clang}}}"\n'
        f'export MICROS_LD_LLD="${{MICROS_LD_LLD:-{args.lld}}}"\n'
        f'exec "{sys.executable}" -E -S -B "{cc_driver}" "$@"\n',
    )
    for tool_name, llvm_name in (
        ("micros-rv64-ar", "llvm-ar"),
        ("micros-rv64-ranlib", "llvm-ranlib"),
        ("micros-rv64-strip", "llvm-strip"),
        ("micros-rv64-nm", "llvm-nm"),
        ("micros-rv64-readelf", "llvm-readelf"),
        ("micros-rv64-objdump", "llvm-objdump"),
    ):
        candidates = [
            clang_bin_dir / llvm_name,
            *( [clang_bin_dir / f"{llvm_name}{clang_suffix}"] if clang_suffix else [] ),
        ]
        tool_bin: Path | None = None
        for cand in candidates:
            if cand.is_file():
                tool_bin = cand
                break
        if tool_bin is None:
            for name in ([f"{llvm_name}{clang_suffix}", llvm_name] if clang_suffix else [llvm_name]):
                found = shutil.which(name)
                if found:
                    tool_bin = Path(found)
                    break
        if tool_bin is None:
            raise FileNotFoundError(f"missing required LLVM binutils tool: {llvm_name}")
        _write_executable(
            bin_dir / tool_name,
            f'#!/bin/sh\nexec "{tool_bin}" "$@"\n',
        )

    print(f"built micros RV64 sysroot: {sysroot}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

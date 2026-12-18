#!/usr/bin/env -S python3.15 -E -S -B

"""Package reproducible RISC-V64 physical-board bring-up bundles (ADR-0263)."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))


BOOTI_HEADER_SIZE = 64
BOOTI_TEXT_OFFSET = 0x200000
BOOTI_VERSION_0_2 = 0x00000002
BOOTI_MAGIC_V1 = b"RISCV\x00\x00\x00"
BOOTI_MAGIC_V2 = b"RSC\x05"

ELF_MAGIC = b"\x7fELF"
ELFCLASS64 = 2
ELFDATA2LSB = 1
ET_EXEC = 2
EM_RISCV = 243
PT_LOAD = 1
PAGE_SIZE = 4096


class BoardImageError(ValueError):
    """Raised when a kernel ELF or RISC-V booti Image violates packaging contracts."""


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _decode_rv_jal_imm(insn: int) -> int:
    imm20 = (insn >> 31) & 0x1
    imm10_1 = (insn >> 21) & 0x3FF
    imm11 = (insn >> 20) & 0x1
    imm19_12 = (insn >> 12) & 0xFF
    raw = (imm20 << 20) | (imm19_12 << 12) | (imm11 << 11) | (imm10_1 << 1)
    if imm20:
        raw -= 1 << 21
    return raw


def flatten_elf_to_image(elf_bytes: bytes) -> tuple[bytes, int, int]:
    """Flatten an ELF64 RISC-V static executable to a raw binary Image."""
    if len(elf_bytes) < 64:
        raise BoardImageError("ELF image is shorter than 64-byte ELF64 header")
    (
        magic,
        elf_class,
        elf_data,
        _ident_ver,
        _osabi,
        _abiver,
        _pad,
        e_type,
        e_machine,
        _e_version,
        e_entry,
        e_phoff,
        _e_shoff,
        _e_flags,
        _e_ehsize,
        e_phentsize,
        e_phnum,
        _e_shentsize,
        _e_shnum,
        _e_shstrndx,
    ) = struct.unpack_from("<4sBBBBB7sHHIQQQIHHHHHH", elf_bytes, 0)
    if magic != ELF_MAGIC:
        raise BoardImageError("input is not an ELF file")
    if elf_class != ELFCLASS64 or elf_data != ELFDATA2LSB:
        raise BoardImageError("input must be little-endian ELF64")
    if e_type != ET_EXEC or e_machine != EM_RISCV:
        raise BoardImageError("input must be a static RISC-V executable (ET_EXEC, EM_RISCV)")
    if e_phnum == 0 or e_phentsize < 56:
        raise BoardImageError("ELF program header table is empty or malformed")
    if e_phoff + e_phnum * e_phentsize > len(elf_bytes):
        raise BoardImageError("ELF program header table exceeds file length")

    loads: list[tuple[int, int, int, int, int]] = []
    for index in range(e_phnum):
        offset = e_phoff + index * e_phentsize
        (
            p_type,
            _p_flags,
            p_offset,
            p_vaddr,
            p_paddr,
            p_filesz,
            p_memsz,
            _p_align,
        ) = struct.unpack_from("<IIQQQQQQ", elf_bytes, offset)
        if p_type != PT_LOAD:
            continue
        if p_filesz > p_memsz:
            raise BoardImageError("PT_LOAD p_filesz exceeds p_memsz")
        if p_offset + p_filesz > len(elf_bytes):
            raise BoardImageError("PT_LOAD segment extends past end of ELF file")
        loads.append((p_paddr, p_vaddr, p_offset, p_filesz, p_memsz))

    if not loads or not any(filesz > 0 for _, _, _, filesz, _ in loads):
        raise BoardImageError("ELF contains no non-empty PT_LOAD segments")

    loads.sort(key=lambda seg: seg[0])
    for idx in range(1, len(loads)):
        prev_addr, _, _, _, prev_memsz = loads[idx - 1]
        cur_addr = loads[idx][0]
        if prev_addr + prev_memsz > cur_addr:
            raise BoardImageError("ELF PT_LOAD segments overlap in physical memory")

    link_addr = loads[0][0]
    vaddr_base = loads[0][1]
    if e_entry not in (link_addr, vaddr_base):
        raise BoardImageError(
            f"ELF e_entry (0x{e_entry:x}) must equal lowest PT_LOAD p_vaddr "
            f"(0x{vaddr_base:x}) or p_paddr (0x{link_addr:x})"
        )

    file_end = max(paddr + filesz for paddr, _, _, filesz, _ in loads if filesz > 0)
    mem_end = max(paddr + memsz for paddr, _, _, _, memsz in loads)
    mem_span = ((mem_end - link_addr) + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1)

    image = bytearray(file_end - link_addr)
    for paddr, _, p_offset, p_filesz, _ in loads:
        if p_filesz > 0:
            dst = paddr - link_addr
            image[dst : dst + p_filesz] = elf_bytes[p_offset : p_offset + p_filesz]
    return bytes(image), link_addr, mem_span


def parse_and_validate_booti_header(
    image_bytes: bytes,
    *,
    expected_min_size: int = 0,
) -> dict[str, object]:
    """Parse and validate the 64-byte RISC-V Linux booti v0.2 Image header."""
    if len(image_bytes) < BOOTI_HEADER_SIZE:
        raise BoardImageError("flat Image is shorter than 64-byte RISC-V booti header")

    (
        code0,
        code1,
        text_offset,
        image_size,
        flags,
        version,
        res1,
        res2,
        magic,
        magic2,
        res3,
    ) = struct.unpack_from("<IIQQQIIQ8s4sI", image_bytes, 0)

    if (code0 & 0x7F) != 0x6F or ((code0 >> 7) & 0x1F) != 0:
        raise BoardImageError(
            f"booti header code0 (0x{code0:08x}) must be uncompressed jal x0, _start_entry"
        )
    jump_target = _decode_rv_jal_imm(code0)
    if jump_target < BOOTI_HEADER_SIZE or jump_target >= len(image_bytes):
        raise BoardImageError(
            f"booti header code0 jump target ({jump_target}) is outside executable body"
        )
    if code1 != 0:
        raise BoardImageError(f"booti header code1 must be 0, got 0x{code1:08x}")
    if text_offset != BOOTI_TEXT_OFFSET:
        raise BoardImageError(
            f"booti header text_offset must be 0x{BOOTI_TEXT_OFFSET:x}, got 0x{text_offset:x}"
        )
    if image_size < len(image_bytes) or image_size < expected_min_size:
        raise BoardImageError(
            f"booti header image_size (0x{image_size:x}) is smaller than image/memory footprint"
        )
    if (image_size % PAGE_SIZE) != 0:
        raise BoardImageError(
            f"booti header image_size (0x{image_size:x}) must be 4096-byte page aligned"
        )
    if flags != 0:
        raise BoardImageError(f"booti header flags must be 0 (little-endian), got 0x{flags:x}")
    if version != BOOTI_VERSION_0_2:
        raise BoardImageError(
            f"booti header version must be 0x{BOOTI_VERSION_0_2:08x}, got 0x{version:08x}"
        )
    if res1 != 0 or res2 != 0 or res3 != 0:
        raise BoardImageError("booti header reserved fields must be zero")
    if magic != BOOTI_MAGIC_V1:
        raise BoardImageError("booti header v0.1 magic must be RISCV\\0\\0\\0")
    if magic2 != BOOTI_MAGIC_V2:
        raise BoardImageError("booti header v0.2 magic2 must be RSC\\x05")

    return {
        "code0": f"0x{code0:08x}",
        "entry_offset": jump_target,
        "text_offset": f"0x{text_offset:x}",
        "image_size": image_size,
        "flags": flags,
        "version": f"0x{version:08x}",
        "magic": "RISCV",
        "magic2": "RSC\\x05",
    }


def _validate_fdt_name(fdt_name: str) -> str:
    if not fdt_name or "/" in fdt_name or "\\" in fdt_name or ".." in fdt_name:
        raise BoardImageError(f"invalid FDT filename: {fdt_name!r}")
    if any(ord(ch) < 0x20 or ord(ch) > 0x7E for ch in fdt_name):
        raise BoardImageError(f"FDT filename must be printable ASCII: {fdt_name!r}")
    return fdt_name


def _validate_profile(profile: str) -> str:
    if not profile or any(ord(ch) < 0x20 or ord(ch) > 0x7E for ch in profile):
        raise BoardImageError(f"profile must be non-empty single-line printable ASCII: {profile!r}")
    return profile


def render_extlinux_conf(profile: str, *, fdt_name: str | None = None) -> str:
    """Render standard U-Boot Distro Boot extlinux/extlinux.conf."""
    safe_profile = _validate_profile(profile)
    lines = [
        "# micros RISC-V64 U-Boot sysboot configuration (ADR-0263)",
        f"# Profile: {safe_profile}",
        "# Omit FDT to boot with firmware/U-Boot built-in board DTB ($fdtcontroladdr).",
        "DEFAULT micros",
        "TIMEOUT 30",
        "MENU TITLE micros RISC-V64 Boot Menu",
        "",
        "LABEL micros",
        f"    MENU LABEL micros RISC-V64 ({safe_profile})",
        "    LINUX /micros.Image",
    ]
    if fdt_name is not None:
        lines.append(f"    FDT /{_validate_fdt_name(fdt_name)}")
    lines.append("")
    return "\n".join(lines)


def render_uenv_txt(
    profile: str,
    *,
    link_addr: int,
    text_offset: int,
    fdt_name: str | None = None,
) -> str:
    """Render deterministic U-Boot uEnv.txt for manual or automated booti bring-up."""
    safe_profile = _validate_profile(profile)
    lines = [
        "# micros RISC-V64 U-Boot environment snippet (ADR-0263)",
        f"# Profile: {safe_profile}",
        f"# Kernel link address: 0x{link_addr:08x} (DRAM base 0x80000000 + text_offset 0x{text_offset:x})",
        "kernel_image=micros.Image",
        f"kernel_addr_r=0x{link_addr:08x}",
    ]
    if fdt_name is not None:
        safe_fdt = _validate_fdt_name(fdt_name)
        lines.append(f"fdtfile={safe_fdt}")
        lines.append("fdt_addr_r=0x88000000")
        lines.append(
            "bootcmd_micros=fatload mmc 0:1 ${kernel_addr_r} ${kernel_image}; "
            "fatload mmc 0:1 ${fdt_addr_r} ${fdtfile}; "
            "booti ${kernel_addr_r} - ${fdt_addr_r}"
        )
    else:
        lines.append(
            "bootcmd_micros=fatload mmc 0:1 ${kernel_addr_r} ${kernel_image}; "
            "booti ${kernel_addr_r} - ${fdtcontroladdr}"
        )
    lines.append("")
    return "\n".join(lines)


def _cross_check_objcopy(objcopy: str, elf_path: Path, expected_image: bytes) -> None:
    with tempfile.TemporaryDirectory() as tmp:
        out_bin = Path(tmp) / "objcopy.Image"
        result = subprocess.run(
            [objcopy, "-O", "binary", str(elf_path), str(out_bin)],
            check=False,
            capture_output=True,
            text=True,
        )
        if result.returncode != 0:
            raise BoardImageError(
                f"{objcopy} -O binary failed ({result.returncode}): {result.stderr.strip()}"
            )
        actual = out_bin.read_bytes()
        if actual != expected_image:
            raise BoardImageError(
                f"pure-Python flattened Image ({len(expected_image)} B) differs from "
                f"{objcopy} -O binary ({len(actual)} B)"
            )


def package_board_image(
    *,
    elf_path: Path,
    output_dir: Path,
    profile: str = "riscv64-os-full",
    disk_image: Path | None = None,
    fdt_name: str | None = None,
    objcopy: str | None = None,
) -> dict[str, object]:
    """Build a reproducible physical-board bring-up directory from micros.elf."""
    elf_path = Path(elf_path)
    output_dir = Path(output_dir)
    if not elf_path.is_file():
        raise BoardImageError(f"kernel ELF does not exist: {elf_path}")
    profile = _validate_profile(profile)
    if fdt_name is not None:
        fdt_name = _validate_fdt_name(fdt_name)

    elf_bytes = elf_path.read_bytes()
    image_bytes, link_addr, mem_span = flatten_elf_to_image(elf_bytes)
    if objcopy:
        _cross_check_objcopy(objcopy, elf_path, image_bytes)
    header = parse_and_validate_booti_header(image_bytes, expected_min_size=mem_span)

    extlinux_bytes = render_extlinux_conf(profile, fdt_name=fdt_name).encode("ascii")
    uenv_bytes = render_uenv_txt(
        profile,
        link_addr=link_addr,
        text_offset=BOOTI_TEXT_OFFSET,
        fdt_name=fdt_name,
    ).encode("ascii")

    artifacts: dict[str, bytes] = {
        "extlinux/extlinux.conf": extlinux_bytes,
        "micros.Image": image_bytes,
        "micros.elf": elf_bytes,
        "uEnv.txt": uenv_bytes,
    }
    if disk_image is not None:
        disk_path = Path(disk_image)
        if not disk_path.is_file():
            raise BoardImageError(f"disk image does not exist: {disk_path}")
        artifacts["rootfs.img"] = disk_path.read_bytes()

    output_dir.mkdir(parents=True, exist_ok=True)
    (output_dir / "extlinux").mkdir(parents=True, exist_ok=True)
    if disk_image is None:
        stale_rootfs = output_dir / "rootfs.img"
        if stale_rootfs.exists():
            stale_rootfs.unlink()

    file_records: list[dict[str, object]] = []
    for rel_path in sorted(artifacts):
        data = artifacts[rel_path]
        target = output_dir / rel_path
        target.write_bytes(data)
        file_records.append(
            {
                "path": rel_path,
                "sha256": _sha256_bytes(data),
                "size": len(data),
            }
        )

    manifest: dict[str, object] = {
        "files": file_records,
        "header": {
            **header,
            "flat_image_bytes": len(image_bytes),
            "link_address": f"0x{link_addr:08x}",
        },
        "profile": profile,
        "schema_version": 1,
    }
    manifest_bytes = (json.dumps(manifest, indent=2, sort_keys=True) + "\n").encode("ascii")
    (output_dir / "manifest.json").write_bytes(manifest_bytes)

    sum_entries = {
        rel_path: _sha256_bytes(data) for rel_path, data in artifacts.items()
    }
    sum_entries["manifest.json"] = _sha256_bytes(manifest_bytes)
    sha256sums = "".join(
        f"{sum_entries[rel_path]}  {rel_path}\n" for rel_path in sorted(sum_entries)
    ).encode("ascii")
    (output_dir / "SHA256SUMS").write_bytes(sha256sums)

    return manifest


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Package reproducible RISC-V64 booti Image and board bring-up artifacts."
    )
    parser.add_argument("--elf", required=True, type=Path, help="Path to kernel micros.elf")
    parser.add_argument(
        "--output-dir", required=True, type=Path, help="Destination bundle directory"
    )
    parser.add_argument(
        "--profile", default="riscv64-os-full", help="Build profile label recorded in manifest"
    )
    parser.add_argument(
        "--disk-image", default=None, type=Path, help="Optional rootfs disk image to bundle"
    )
    parser.add_argument(
        "--fdt-name", default=None, help="Optional DTB filename for extlinux.conf and uEnv.txt"
    )
    parser.add_argument(
        "--objcopy",
        default=None,
        help="Optional llvm-objcopy path to cross-check flattened micros.Image byte-for-byte",
    )
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    try:
        manifest = package_board_image(
            elf_path=args.elf,
            output_dir=args.output_dir,
            profile=args.profile,
            disk_image=args.disk_image,
            fdt_name=args.fdt_name,
            objcopy=args.objcopy,
        )
    except BoardImageError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    header = manifest["header"]
    print(
        f"packaged {args.output_dir}: micros.Image={header['flat_image_bytes']} B "
        f"image_size={header['image_size']} B link={header['link_address']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

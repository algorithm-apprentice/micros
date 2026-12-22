#!/usr/bin/env -S python3.15 -E -S -B
"""Verify freestanding RISC-V64 kernel and core-service objects emit zero implicit memory libcalls."""

import argparse
from pathlib import Path
import re
import subprocess
import sys


FORBIDDEN_SYMBOLS = frozenset({"memcpy", "memset", "memmove", "memcmp"})
FUNC_HEADER_RE = re.compile(r"^[0-9a-fA-F]+\s+<([^>]+)>:")
CALL_RELOC_RE = re.compile(r"\bR_RISCV_CALL(?:_PLT)?\s+([A-Za-z0-9_.$]+)\s*$")
TARGET_SUBTREES = (
    ("micros.dir", ("arch", "kernel", "lib")),
    ("micros_*_service.dir", ("servers", "lib/virtio", "lib/pcie", "lib/nvme", "lib/ahci", "lib/spi", "lib/net_hw")),
    ("micros_vm_server.dir", ("servers", "lib/virtio")),
    ("micros_virtio_rngd.dir", ("lib/virtio",)),
    ("micros_xhcid.dir", ("lib/xhci",)),
    ("micros_fbd.dir", ("lib/fb",)),
    ("micros_inputd.dir", ("lib/virtio",)),
    ("micros_iso9660d.dir", ("lib/fs",)),
    ("micros_memfsd.dir", ("lib/fs",)),
    ("micros_ext2fsd.dir", ("lib/fs",)),
    ("micros_vfatd.dir", ("lib/fs",)),
    ("micros_p9fsd.dir", ("lib/fs", "lib/p9", "lib/virtio")),
)


def parse_forbidden_libcalls(objdump_text):
    """Return list of (function_name, symbol_name) tuples for forbidden call relocations."""
    hits = []
    current_func = "<unknown>"
    for line in objdump_text.splitlines():
        func_match = FUNC_HEADER_RE.match(line)
        if func_match is not None:
            name = func_match.group(1)
            if not name.startswith(".L"):
                current_func = name
            continue
        reloc_match = CALL_RELOC_RE.search(line)
        if reloc_match is not None:
            symbol = reloc_match.group(1)
            if symbol in FORBIDDEN_SYMBOLS:
                hits.append((current_func, symbol))
    return hits


def source_path_for_object(target_dir, obj_path, repo_root):
    """Resolve the repository source file corresponding to a CMake .obj/.o file."""
    rel = obj_path.relative_to(target_dir)
    name = rel.name
    if name.endswith(".obj"):
        src_rel = rel.with_name(name[:-4])
    elif name.endswith(".o"):
        src_rel = rel.with_name(name[:-2])
    else:
        return None
    return repo_root / src_rel


def collect_target_objects(build_dir, repo_root):
    """Collect live freestanding kernel and core-service object files under build_dir/CMakeFiles."""
    cmake_files = build_dir / "CMakeFiles"
    if not cmake_files.is_dir():
        return []
    found = []
    seen = set()
    for dir_glob, subtrees in TARGET_SUBTREES:
        for target_dir in sorted(cmake_files.glob(dir_glob)):
            if not target_dir.is_dir():
                continue
            for subtree in subtrees:
                root = target_dir / subtree
                if not root.is_dir():
                    continue
                for pattern in ("*.obj", "*.o"):
                    for obj_path in sorted(root.rglob(pattern)):
                        if obj_path in seen:
                            continue
                        src = source_path_for_object(target_dir, obj_path, repo_root)
                        if src is None or not src.is_file():
                            continue
                        seen.add(obj_path)
                        found.append(obj_path)
    return found


def inspect_object(objdump_path, obj_path):
    """Run llvm-objdump -dr on obj_path and return forbidden libcall hits."""
    completed = subprocess.run(
        [str(objdump_path), "-dr", str(obj_path)],
        check=False,
        capture_output=True,
        text=True,
    )
    if completed.returncode != 0:
        raise RuntimeError(
            f"{objdump_path} -dr {obj_path} failed ({completed.returncode}): "
            f"{completed.stderr.strip()}"
        )
    return parse_forbidden_libcalls(completed.stdout)


def check_build_dir(objdump_path, build_dir, repo_root):
    """Audit all live freestanding objects under build_dir; return (checked_count, violations)."""
    objects = collect_target_objects(build_dir, repo_root)
    violations = []
    for obj_path in objects:
        hits = inspect_object(objdump_path, obj_path)
        if hits:
            violations.append((obj_path, hits))
    return len(objects), violations


def parse_args(argv):
    parser = argparse.ArgumentParser(
        description=(
            "Check freestanding RISC-V64 kernel and core-service object files for "
            "forbidden implicit memcpy/memset/memmove/memcmp libcall relocations."
        )
    )
    parser.add_argument(
        "--objdump",
        required=True,
        help="Path to llvm-objdump executable",
    )
    parser.add_argument(
        "--build-dir",
        required=True,
        help="CMake RISC-V64 build directory containing CMakeFiles/",
    )
    parser.add_argument(
        "--repo-root",
        default=str(Path(__file__).resolve().parents[1]),
        help="Repository root used to filter stale deleted-source object files",
    )
    parser.add_argument(
        "--min-objects",
        type=int,
        default=1,
        help="Minimum number of object files expected (fail closed if fewer are found)",
    )
    return parser.parse_args(argv)


def main(argv=None):
    args = parse_args(sys.argv[1:] if argv is None else argv)
    build_dir = Path(args.build_dir).resolve()
    repo_root = Path(args.repo_root).resolve()
    try:
        checked, violations = check_build_dir(args.objdump, build_dir, repo_root)
    except (OSError, RuntimeError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    if checked < args.min_objects:
        print(
            f"error: expected at least {args.min_objects} freestanding objects under "
            f"{build_dir}, found {checked}",
            file=sys.stderr,
        )
        return 1
    if violations:
        for obj_path, hits in violations:
            rel = obj_path.relative_to(build_dir)
            for func_name, symbol in hits:
                print(
                    f"forbidden implicit libcall: {rel}: {func_name} -> {symbol}",
                    file=sys.stderr,
                )
        print(
            f"failed: {len(violations)} object(s) out of {checked} emitted forbidden "
            f"implicit memory libcalls",
            file=sys.stderr,
        )
        return 1
    print(
        f"checked {checked} freestanding RV64 objects under {build_dir.name}: "
        f"0 forbidden implicit memory libcalls"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

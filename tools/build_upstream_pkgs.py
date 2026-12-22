#!/usr/bin/env -S python3.15 -E -S -B
"""Cross-compile unmodified upstream zlib 1.3.1, Lua 5.4.7, and SQLite 3.49.1 via micros --sysroot."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import fetch_upstream


ZLIB_SOURCES = (
    "adler32.c",
    "compress.c",
    "crc32.c",
    "deflate.c",
    "gzclose.c",
    "gzlib.c",
    "gzread.c",
    "gzwrite.c",
    "infback.c",
    "inffast.c",
    "inflate.c",
    "inftrees.c",
    "trees.c",
    "uncompr.c",
    "zutil.c",
)

LUA_CORE_SOURCES = (
    "lapi.c",
    "lcode.c",
    "lctype.c",
    "ldebug.c",
    "ldo.c",
    "ldump.c",
    "lfunc.c",
    "lgc.c",
    "llex.c",
    "lmem.c",
    "lobject.c",
    "lopcodes.c",
    "lparser.c",
    "lstate.c",
    "lstring.c",
    "ltable.c",
    "ltm.c",
    "lundump.c",
    "lvm.c",
    "lzio.c",
    "lauxlib.c",
    "lbaselib.c",
    "lcorolib.c",
    "ldblib.c",
    "liolib.c",
    "lmathlib.c",
    "loadlib.c",
    "loslib.c",
    "lstrlib.c",
    "ltablib.c",
    "lutf8lib.c",
    "linit.c",
)

# Minimal Lua 5.4 C extension compiled as a dynamic DSO to verify package.loadlib + -rdynamic.
LUA_EXT_C = r"""
#include "lua.h"
#include "lauxlib.h"

static int l_mix(lua_State *L)
{
    lua_Integer a = luaL_checkinteger(L, 1);
    lua_Integer b = luaL_checkinteger(L, 2);
    lua_pushinteger(L, a * 10 + b);
    return 1;
}

static const luaL_Reg ltest_funcs[] = {
    {"mix", l_mix},
    {NULL, NULL},
};

int luaopen_ltest(lua_State *L)
{
    luaL_newlib(L, ltest_funcs);
    return 1;
}
"""


def _run(cmd: list[str]) -> None:
    subprocess.run(cmd, check=True)


def _compile_parallel(jobs: list[list[str]], max_workers: int) -> None:
    with ThreadPoolExecutor(max_workers=max_workers) as pool:
        futures = [pool.submit(_run, cmd) for cmd in jobs]
        for fut in futures:
            fut.result()


def _verify_rv64_softfloat_elf(path: Path, expect_pie: bool) -> None:
    data = path.read_bytes()
    if len(data) < 64 or data[:4] != b"\x7fELF":
        raise RuntimeError(f"{path} is not a valid ELF file")
    ei_class, ei_data = data[4], data[5]
    if ei_class != 2 or ei_data != 1:
        raise RuntimeError(f"{path} is not ELF64 little-endian (class={ei_class}, data={ei_data})")
    e_type, e_machine, _e_ver, _e_entry, e_phoff, _e_shoff, e_flags = struct.unpack_from(
        "<HHIQQQI", data, 16
    )
    e_phentsize, e_phnum = struct.unpack_from("<HH", data, 54)
    if e_type != 3 or e_machine != 243:
        raise RuntimeError(f"{path} is not a RISC-V64 ET_DYN ELF (type={e_type}, machine={e_machine})")
    if (e_flags & ~0x1) != 0:
        raise RuntimeError(
            f"{path} violates ADR-0259 soft-float ABI flags (e_flags=0x{e_flags:x})"
        )
    if e_phentsize < 56 or e_phoff + e_phentsize * e_phnum > len(data):
        raise RuntimeError(f"{path} has truncated program header table")

    has_relro = False
    interp_bytes: bytes | None = None
    for idx in range(e_phnum):
        off = e_phoff + idx * e_phentsize
        p_type, _p_flags, p_offset, _p_vaddr, _p_paddr, p_filesz = struct.unpack_from(
            "<IIQQQQ", data, off
        )
        if p_type == 0x6474E552:  # PT_GNU_RELRO
            has_relro = True
        elif p_type == 3:  # PT_INTERP
            if p_offset + p_filesz > len(data):
                raise RuntimeError(f"{path} has truncated PT_INTERP")
            interp_bytes = data[p_offset : p_offset + p_filesz]

    if not has_relro:
        raise RuntimeError(f"{path} missing PT_GNU_RELRO")
    if expect_pie:
        if interp_bytes != b"/lib/ld.so\x00":
            raise RuntimeError(f"{path} unexpected PT_INTERP: {interp_bytes!r}")
    else:
        if interp_bytes is not None:
            raise RuntimeError(f"shared library {path} unexpectedly has PT_INTERP: {interp_bytes!r}")


def build_all(
    repo_root: Path,
    sysroot: Path,
    work_dir: Path,
    cache_dir: Path,
    jobs: int,
) -> Path:
    cc = sysroot / "bin" / "micros-rv64-cc"
    ar = sysroot / "bin" / "micros-rv64-ar"
    ranlib = sysroot / "bin" / "micros-rv64-ranlib"
    for tool in (cc, ar, ranlib):
        if not tool.is_file():
            raise FileNotFoundError(f"missing sysroot tool: {tool}")

    manifest = repo_root / "ports" / "upstream.json"
    src_root = work_dir / "src"
    obj_root = work_dir / "obj"
    rootfs = work_dir / "rootfs"
    if obj_root.exists():
        shutil.rmtree(obj_root)
    if rootfs.exists():
        shutil.rmtree(rootfs)
    (rootfs / "bin").mkdir(parents=True, exist_ok=True)
    (rootfs / "lib").mkdir(parents=True, exist_ok=True)

    # 1. Fetch & verify unmodified upstream sources.
    zlib_src = fetch_upstream.ensure_package(repo_root, manifest, "zlib", cache_dir, src_root)
    lua_src = fetch_upstream.ensure_package(repo_root, manifest, "lua", cache_dir, src_root) / "src"
    sql_src = fetch_upstream.ensure_package(repo_root, manifest, "sqlite", cache_dir, src_root)

    # 2. Build unmodified zlib 1.3.1 (libz.so.1 + dynamically linked zlib_example).
    z_obj_dir = obj_root / "zlib"
    z_obj_dir.mkdir(parents=True, exist_ok=True)
    z_objs: list[Path] = []
    z_jobs: list[list[str]] = []
    for fname in ZLIB_SOURCES:
        obj = z_obj_dir / (fname[:-2] + ".o")
        z_objs.append(obj)
        z_jobs.append([
            str(cc), "-O2", "-fPIC", "-DZ_HAVE_UNISTD_H",
            f"-I{zlib_src}", "-c", str(zlib_src / fname), "-o", str(obj),
        ])
    z_ex_obj = z_obj_dir / "example.o"
    z_jobs.append([
        str(cc), "-O2", "-DZ_HAVE_UNISTD_H",
        f"-I{zlib_src}", "-c", str(zlib_src / "test" / "example.c"), "-o", str(z_ex_obj),
    ])
    _compile_parallel(z_jobs, jobs)

    libz_so = rootfs / "lib" / "libz.so.1"
    libz_link = z_obj_dir / "libz.so"
    _run([
        str(cc), "-shared", "-Wl,-soname,libz.so.1",
        *[str(o) for o in z_objs], "-o", str(libz_so),
    ])
    if libz_link.exists() or libz_link.is_symlink():
        libz_link.unlink()
    shutil.copy2(libz_so, libz_link)
    zlib_example = rootfs / "bin" / "zlib_example"
    _run([str(cc), str(z_ex_obj), f"-L{z_obj_dir}", "-lz", "-o", str(zlib_example)])

    # 3. Build unmodified Lua 5.4.7 (liblua.a + -rdynamic lua PIE + dynamic C extension ltest.so).
    l_obj_dir = obj_root / "lua"
    l_obj_dir.mkdir(parents=True, exist_ok=True)
    l_objs: list[Path] = []
    l_jobs: list[list[str]] = []
    for fname in LUA_CORE_SOURCES:
        obj = l_obj_dir / (fname[:-2] + ".o")
        l_objs.append(obj)
        l_jobs.append([
            str(cc), "-O2", "-DLUA_USE_POSIX", "-DLUA_USE_DLOPEN",
            "-c", str(lua_src / fname), "-o", str(obj),
        ])
    lua_main_obj = l_obj_dir / "lua.o"
    l_jobs.append([
        str(cc), "-O2", "-DLUA_USE_POSIX", "-DLUA_USE_DLOPEN",
        "-c", str(lua_src / "lua.c"), "-o", str(lua_main_obj),
    ])
    ltest_src = l_obj_dir / "ltest.c"
    ltest_src.write_text(LUA_EXT_C, encoding="ascii")
    ltest_obj = l_obj_dir / "ltest.o"
    l_jobs.append([
        str(cc), "-O2", "-fPIC", f"-I{lua_src}", "-c", str(ltest_src), "-o", str(ltest_obj),
    ])
    _compile_parallel(l_jobs, jobs)

    liblua_a = l_obj_dir / "liblua.a"
    if liblua_a.exists():
        liblua_a.unlink()
    _run([str(ar), "rcs", str(liblua_a), *[str(o) for o in l_objs]])
    _run([str(ranlib), str(liblua_a)])
    lua_bin = rootfs / "bin" / "lua"
    _run([str(cc), "-rdynamic", str(lua_main_obj), str(liblua_a), "-lm", "-ldl", "-o", str(lua_bin)])
    ltest_so = rootfs / "lib" / "ltest.so"
    _run([str(cc), "-shared", "-Wl,-soname,ltest.so", str(ltest_obj), "-o", str(ltest_so)])

    # 4. Build unmodified SQLite 3.49.1 (libsqlite3.so + sqlite3 CLI PIE).
    s_obj_dir = obj_root / "sqlite"
    s_obj_dir.mkdir(parents=True, exist_ok=True)
    sql_obj = s_obj_dir / "sqlite3.o"
    sh_obj = s_obj_dir / "shell.o"
    _compile_parallel([
        [
            str(cc), "-O2", "-fPIC", "-DSQLITE_THREADSAFE=1",
            "-DSQLITE_ENABLE_FTS5", "-DSQLITE_ENABLE_JSON1",
            "-c", str(sql_src / "sqlite3.c"), "-o", str(sql_obj),
        ],
        [
            str(cc), "-O2", "-DSQLITE_THREADSAFE=1",
            f"-I{sql_src}", "-c", str(sql_src / "shell.c"), "-o", str(sh_obj),
        ],
    ], jobs)

    libsql_so = rootfs / "lib" / "libsqlite3.so"
    _run([
        str(cc), "-shared", "-Wl,-soname,libsqlite3.so",
        str(sql_obj), "-lpthread", "-ldl", "-lm", "-o", str(libsql_so),
    ])
    sqlite3_bin = rootfs / "bin" / "sqlite3"
    _run([
        str(cc), str(sh_obj), f"-L{rootfs / 'lib'}", "-Wl,-rpath,/usr/pkg/lib", "-lsqlite3",
        "-lpthread", "-ldl", "-lm", "-o", str(sqlite3_bin),
    ])

    # 5. Enforce ADR-0259 soft-float RV64IMAC + RELRO + PT_INTERP on every produced artifact.
    for dso in (libz_so, ltest_so, libsql_so):
        _verify_rv64_softfloat_elf(dso, expect_pie=False)
        os.chmod(dso, 0o755)
    for exe in (zlib_example, lua_bin, sqlite3_bin):
        _verify_rv64_softfloat_elf(exe, expect_pie=True)
        os.chmod(exe, 0o755)

    return rootfs


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--sysroot", type=Path, required=True)
    parser.add_argument("--work-dir", type=Path, required=True)
    parser.add_argument("--cache-dir", type=Path, default=None)
    parser.add_argument("--jobs", type=int, default=max(1, min(4, os.cpu_count() or 2)))
    args = parser.parse_args(argv)

    repo_root = args.repo_root.resolve()
    work_dir = args.work_dir.resolve()
    cache_override = os.environ.get("MICROS_UPSTREAM_CACHE")
    if cache_override:
        cache_dir = Path(cache_override).resolve()
    elif args.cache_dir is not None:
        cache_dir = args.cache_dir.resolve()
    else:
        cache_dir = work_dir / "cache"

    rootfs = build_all(repo_root, args.sysroot.resolve(), work_dir, cache_dir, args.jobs)
    print(f"built unmodified upstream packages into: {rootfs}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

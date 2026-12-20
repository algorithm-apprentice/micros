#!/usr/bin/env -S python3.15 -E -S -B
"""Cross-compile unmodified NetBSD 10 sh, 45 core utilities, and NetBSD bmake via micros --sysroot."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import build_upstream_pkgs
from tools import fetch_upstream


BMAKE_SOURCES = (
    "arch.c",
    "buf.c",
    "compat.c",
    "cond.c",
    "dir.c",
    "for.c",
    "hash.c",
    "job.c",
    "lst.c",
    "main.c",
    "make.c",
    "make_malloc.c",
    "meta.c",
    "metachar.c",
    "parse.c",
    "str.c",
    "suff.c",
    "targ.c",
    "trace.c",
    "var.c",
    "util.c",
)

# Unmodified NetBSD 10 /bin/sh source files (SMALL profile, no libedit dependency).
NETBSD_SH_SOURCES = (
    "bin/sh/alias.c",
    "bin/sh/arith_token.c",
    "bin/sh/arithmetic.c",
    "bin/sh/cd.c",
    "bin/sh/bltin/echo.c",
    "bin/sh/error.c",
    "bin/sh/eval.c",
    "bin/sh/exec.c",
    "bin/sh/expand.c",
    "bin/sh/histedit.c",
    "bin/sh/input.c",
    "bin/sh/jobs.c",
    "bin/sh/mail.c",
    "bin/sh/main.c",
    "bin/sh/memalloc.c",
    "bin/sh/miscbltin.c",
    "bin/sh/mystring.c",
    "bin/sh/options.c",
    "bin/sh/output.c",
    "bin/sh/parser.c",
    "bin/sh/redir.c",
    "bin/sh/show.c",
    "bin/sh/syntax.c",
    "bin/sh/trap.c",
    "bin/sh/var.c",
    "bin/kill/kill.c",
    "bin/test/test.c",
    "usr.bin/printf/printf.c",
)

# Unmodified NetBSD 10 core utilities: (name, relative source files, extra cflags).
NETBSD_COREUTILS: tuple[tuple[str, tuple[str, ...], tuple[str, ...]], ...] = (
    ("cat", ("bin/cat/cat.c",), ()),
    ("chmod", ("bin/chmod/chmod.c",), ()),
    ("echo", ("bin/echo/echo.c",), ()),
    (
        "ed",
        (
            "bin/ed/buf.c",
            "bin/ed/cbc.c",
            "bin/ed/glbl.c",
            "bin/ed/io.c",
            "bin/ed/main.c",
            "bin/ed/re.c",
            "bin/ed/sub.c",
            "bin/ed/undo.c",
        ),
        ("-include", "limits.h"),
    ),
    ("hostname", ("bin/hostname/hostname.c",), ()),
    ("kill", ("bin/kill/kill.c",), ()),
    ("ln", ("bin/ln/ln.c",), ()),
    ("mkdir", ("bin/mkdir/mkdir.c",), ()),
    ("pwd", ("bin/pwd/pwd.c",), ()),
    ("rm", ("bin/rm/rm.c",), ()),
    ("rmdir", ("bin/rmdir/rmdir.c",), ()),
    ("sleep", ("bin/sleep/sleep.c",), ()),
    ("sync", ("bin/sync/sync.c",), ()),
    ("test", ("bin/test/test.c",), ()),
    ("basename", ("usr.bin/basename/basename.c",), ()),
    ("cmp", ("usr.bin/cmp/cmp.c", "usr.bin/cmp/misc.c", "usr.bin/cmp/regular.c", "usr.bin/cmp/special.c"), ()),
    ("comm", ("usr.bin/comm/comm.c",), ()),
    ("cut", ("usr.bin/cut/cut.c",), ()),
    ("dirname", ("usr.bin/dirname/dirname.c",), ()),
    ("env", ("usr.bin/env/env.c",), ()),
    ("expand", ("usr.bin/expand/expand.c",), ()),
    ("fold", ("usr.bin/fold/fold.c",), ()),
    ("head", ("usr.bin/head/head.c",), ()),
    ("id", ("usr.bin/id/id.c",), ()),
    ("join", ("usr.bin/join/join.c",), ()),
    ("logname", ("usr.bin/logname/logname.c",), ()),
    ("mkfifo", ("usr.bin/mkfifo/mkfifo.c",), ()),
    ("mktemp", ("usr.bin/mktemp/mktemp.c",), ()),
    ("nl", ("usr.bin/nl/nl.c",), ()),
    ("paste", ("usr.bin/paste/paste.c",), ()),
    ("printenv", ("usr.bin/printenv/printenv.c",), ()),
    ("printf", ("usr.bin/printf/printf.c",), ()),
    ("sed", ("usr.bin/sed/compile.c", "usr.bin/sed/main.c", "usr.bin/sed/misc.c", "usr.bin/sed/process.c"), ()),
    ("seq", ("usr.bin/seq/seq.c",), ()),
    (
        "sort",
        (
            "usr.bin/sort/append.c",
            "usr.bin/sort/fields.c",
            "usr.bin/sort/files.c",
            "usr.bin/sort/fsort.c",
            "usr.bin/sort/init.c",
            "usr.bin/sort/msort.c",
            "usr.bin/sort/radix_sort.c",
            "usr.bin/sort/sort.c",
            "usr.bin/sort/tmp.c",
        ),
        (),
    ),
    ("split", ("usr.bin/split/split.c",), ()),
    ("tee", ("usr.bin/tee/tee.c",), ()),
    ("tr", ("usr.bin/tr/tr.c", "usr.bin/tr/str.c"), ()),
    ("tty", ("usr.bin/tty/tty.c",), ()),
    ("uname", ("usr.bin/uname/uname.c",), ()),
    ("unexpand", ("usr.bin/unexpand/unexpand.c",), ()),
    ("uniq", ("usr.bin/uniq/uniq.c",), ()),
    ("wc", ("usr.bin/wc/wc.c",), ()),
    ("xargs", ("usr.bin/xargs/xargs.c", "usr.bin/xargs/strnsubst.c"), ()),
    ("yes", ("usr.bin/yes/yes.c",), ()),
)

# Build-time opaque typedef stub for NetBSD bin/sh -DSMALL (input.c/histedit.c include myhistedit.h
# unconditionally even when SMALL disables libedit calls).
HISTEDIT_STUB_H = """#ifndef _MICROS_SH_HISTEDIT_STUB_H
#define _MICROS_SH_HISTEDIT_STUB_H
typedef struct history History;
typedef struct editline EditLine;
#endif
"""


def _run(cmd: list[str], cwd: Path | None = None, env: dict[str, str] | None = None) -> None:
    subprocess.run(cmd, cwd=str(cwd) if cwd else None, env=env, check=True)


def _compile_parallel(jobs: list[list[str]], max_workers: int) -> None:
    with ThreadPoolExecutor(max_workers=max_workers) as pool:
        futures = [pool.submit(_run, cmd) for cmd in jobs]
        for fut in futures:
            fut.result()


def _build_bmake(cc: Path, bmake_src: Path, obj_dir: Path, rootfs: Path, jobs: int) -> Path:
    obj_dir.mkdir(parents=True, exist_ok=True)
    cfg_env = dict(os.environ)
    cfg_env["CC"] = str(cc)
    cfg_env["ac_cv_func_mmap_fixed_mapped"] = "yes"
    proc = subprocess.run(
        [
            "sh",
            str(bmake_src / "configure"),
            "--host=riscv64-unknown-elf",
            "--with-machine=riscv64",
            "--with-machine_arch=riscv64",
            "--with-default-sys-path=/usr/share/mk",
            "--with-defshell=/bin/sh",
            "--without-filemon",
        ],
        cwd=str(obj_dir),
        env=cfg_env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"bmake configure failed (rc={proc.returncode}):\n"
            f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )

    objs: list[Path] = []
    cmds: list[list[str]] = []
    for fname in BMAKE_SOURCES:
        obj = obj_dir / (fname[:-2] + ".o")
        objs.append(obj)
        cmds.append([
            str(cc), "-O2", "-DHAVE_CONFIG_H",
            '-DMAKE_MACHINE="riscv64"',
            '-DMAKE_MACHINE_ARCH="riscv64"',
            '-DMACHINE="riscv64"',
            '-DMACHINE_ARCH="riscv64"',
            '-D_PATH_DEFSYSPATH="/usr/share/mk"',
            f"-I{obj_dir}", f"-I{bmake_src}",
            "-c", str(bmake_src / fname), "-o", str(obj),
        ])
    _compile_parallel(cmds, jobs)

    bmake_bin = rootfs / "bin" / "bmake"
    _run([str(cc), *[str(o) for o in objs], "-o", str(bmake_bin)])

    # Install unmodified bmake system mk/ rules into /usr/share/mk.
    mk_src = bmake_src / "mk"
    mk_dst = rootfs / "usr" / "share" / "mk"
    if mk_dst.exists():
        shutil.rmtree(mk_dst)
    shutil.copytree(mk_src, mk_dst)
    return bmake_bin


def _build_netbsd_sh(cc: Path, nb_src: Path, obj_dir: Path, rootfs: Path, jobs: int) -> Path:
    obj_dir.mkdir(parents=True, exist_ok=True)
    sh_src = nb_src / "bin" / "sh"

    # Build-time-only opaque stubs for -DSMALL (no libedit).
    stub_inc = obj_dir / "stub_inc"
    stub_inc.mkdir(exist_ok=True)
    (stub_inc / "histedit.h").write_text(HISTEDIT_STUB_H, encoding="ascii")
    (stub_inc / "filecomplete.h").write_text("/* empty stub for -DSMALL */\n", encoding="ascii")

    # Run NetBSD 10 bin/sh's own unmodified code generators.
    _run(["sh", str(sh_src / "mkbuiltins"), str(sh_src / "shell.h"), str(sh_src / "builtins.def"), str(obj_dir)], cwd=obj_dir)
    _run(["sh", str(sh_src / "mknodes.sh"), str(sh_src / "nodetypes"), str(sh_src / "nodes.c.pat"), str(obj_dir)], cwd=obj_dir)
    _run(["sh", str(sh_src / "mktokens")], cwd=obj_dir)
    _run(["sh", str(sh_src / "mkoptions.sh"), str(sh_src / "option.list"), "optinit.h", str(obj_dir)], cwd=obj_dir)
    nodenames = subprocess.run(
        ["sh", str(sh_src / "mknodenames.sh"), str(obj_dir / "nodes.h")],
        cwd=str(obj_dir),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=True,
    ).stdout
    (obj_dir / "nodenames.h").write_text(nodenames, encoding="utf-8")

    sh_paths = [nb_src / rel for rel in NETBSD_SH_SOURCES]
    # Copy generator inputs into local tmp obj_dir so shell-based mkinit.sh avoids slow cross-FS reads.
    local_init_dir = obj_dir / "init_src"
    local_init_dir.mkdir(exist_ok=True)
    local_sh_paths: list[Path] = []
    for idx, src in enumerate(sh_paths):
        dst = local_init_dir / f"{idx:02d}_{src.name}"
        shutil.copy2(src, dst)
        local_sh_paths.append(dst)
    _run(["sh", str(sh_src / "mkinit.sh"), *[str(p) for p in local_sh_paths]], cwd=obj_dir)

    all_srcs = [obj_dir / "builtins.c", obj_dir / "init.c", obj_dir / "nodes.c", *sh_paths]
    objs: list[Path] = []
    cmds: list[list[str]] = []
    for idx, src in enumerate(all_srcs):
        obj = obj_dir / f"sh_{idx:02d}_{src.stem}.o"
        objs.append(obj)
        cmds.append([
            str(cc), "-O2", "-DSHELL", "-DSMALL", "-DNO_HISTORY",
            f"-I{obj_dir}", f"-I{stub_inc}", f"-I{sh_src}",
            "-c", str(src), "-o", str(obj),
        ])
    _compile_parallel(cmds, jobs)

    sh_bin = rootfs / "bin" / "sh"
    _run([str(cc), *[str(o) for o in objs], "-o", str(sh_bin)])
    return sh_bin


def _build_netbsd_coreutils(
    cc: Path, nb_src: Path, obj_dir: Path, rootfs: Path, jobs: int
) -> list[Path]:
    obj_dir.mkdir(parents=True, exist_ok=True)
    compile_cmds: list[list[str]] = []
    link_specs: list[tuple[Path, list[Path]]] = []

    for name, rel_files, extra_cflags in NETBSD_COREUTILS:
        util_objs: list[Path] = []
        for idx, rel in enumerate(rel_files):
            src = nb_src / rel
            obj = obj_dir / f"{name}_{idx}_{src.stem}.o"
            util_objs.append(obj)
            compile_cmds.append([str(cc), "-O2", *extra_cflags, "-c", str(src), "-o", str(obj)])
        link_specs.append((rootfs / "bin" / name, util_objs))

    _compile_parallel(compile_cmds, jobs)

    link_cmds = [
        [str(cc), *[str(o) for o in objs], "-o", str(out_bin)]
        for out_bin, objs in link_specs
    ]
    _compile_parallel(link_cmds, jobs)
    return [out_bin for out_bin, _ in link_specs]


def build_all(
    repo_root: Path,
    sysroot: Path,
    work_dir: Path,
    cache_dir: Path,
    jobs: int,
) -> Path:
    cc = sysroot / "bin" / "micros-rv64-cc"
    if not cc.is_file():
        raise FileNotFoundError(f"missing sysroot compiler driver: {cc}")

    manifest = repo_root / "ports" / "upstream.json"
    src_root = work_dir / "src"
    rootfs = work_dir / "rootfs"
    if rootfs.exists():
        shutil.rmtree(rootfs)
    (rootfs / "bin").mkdir(parents=True, exist_ok=True)
    (rootfs / "usr" / "share").mkdir(parents=True, exist_ok=True)

    bmake_src = fetch_upstream.ensure_package(repo_root, manifest, "bmake", cache_dir, src_root)
    nb_src = fetch_upstream.ensure_package(repo_root, manifest, "netbsd", cache_dir, src_root)

    # Compile and run NetBSD shell/bmake generators inside local temporary storage for fast I/O.
    with tempfile.TemporaryDirectory(prefix="micros-nb-build-") as tmp_obj:
        obj_root = Path(tmp_obj)
        bmake_bin = _build_bmake(cc, bmake_src, obj_root / "bmake", rootfs, jobs)
        sh_bin = _build_netbsd_sh(cc, nb_src, obj_root / "sh", rootfs, jobs)
        util_bins = _build_netbsd_coreutils(cc, nb_src, obj_root / "coreutils", rootfs, jobs)

    for exe in (bmake_bin, sh_bin, *util_bins):
        build_upstream_pkgs._verify_rv64_softfloat_elf(exe, expect_pie=True)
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
    print(f"built unmodified NetBSD userland into: {rootfs}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env -S python3.15 -E -S -B
"""Cross-compile unmodified NetBSD 10 libedit, interactive /bin/sh, 78 core utilities, and bmake via micros --sysroot."""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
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

LIBEDIT_SOURCES = (
    "chared.c",
    "chartype.c",
    "common.c",
    "el.c",
    "eln.c",
    "emacs.c",
    "filecomplete.c",
    "hist.c",
    "history.c",
    "historyn.c",
    "keymacro.c",
    "literal.c",
    "map.c",
    "parse.c",
    "prompt.c",
    "read.c",
    "readline.c",
    "refresh.c",
    "search.c",
    "sig.c",
    "terminal.c",
    "tokenizer.c",
    "tokenizern.c",
    "tty.c",
    "vi.c",
)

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

# Full interactive unmodified NetBSD 10 /bin/sh source files (linked with libedit.so.0).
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

# Unmodified NetBSD 10 core utilities: (name, relative source files, extra cflags, extra ldflags).
# Placeholders {ZLIB_INC}, {NAWK_INC}, {LIB_DIR}, {DATE_NONET_C} are expanded during build.
NETBSD_COREUTILS: tuple[
    tuple[str, tuple[str, ...], tuple[str, ...], tuple[str, ...]], ...
] = (
    ("cat", ("bin/cat/cat.c",), (), ()),
    ("chmod", ("bin/chmod/chmod.c",), (), ()),
    ("cp", ("bin/cp/cp.c", "bin/cp/utils.c"), ("-DSMALL",), ()),
    ("date", ("bin/date/date.c", "{DATE_NONET_C}"), ("-I{NB_SRC}/bin/date",), ()),
    (
        "dd",
        (
            "bin/dd/args.c",
            "bin/dd/conv.c",
            "bin/dd/conv_tab.c",
            "bin/dd/dd.c",
            "bin/dd/dd_hostops.c",
            "bin/dd/dd_swab.c",
            "bin/dd/misc.c",
            "bin/dd/position.c",
        ),
        ("-DSMALL", "-DNO_MSGFMT", "-DNO_IOFLAG", "-include", "sys/time.h", "-I{NB_SRC}/bin/dd"),
        (),
    ),
    ("df", ("bin/df/df.c",), (), ()),
    ("echo", ("bin/echo/echo.c",), (), ()),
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
        (),
    ),
    ("expr", ("{EXPR_C}",), (), ()),
    ("hostname", ("bin/hostname/hostname.c",), (), ()),
    ("kill", ("bin/kill/kill.c",), (), ()),
    ("ln", ("bin/ln/ln.c",), (), ()),
    ("ls", ("bin/ls/cmp.c", "bin/ls/ls.c", "bin/ls/main.c", "bin/ls/print.c", "bin/ls/util.c"), ("-DSMALL",), ()),
    ("mkdir", ("bin/mkdir/mkdir.c",), (), ()),
    ("mv", ("bin/mv/mv.c",), (), ()),
    (
        "pax",
        (
            "bin/pax/ar_io.c",
            "bin/pax/ar_subs.c",
            "bin/pax/buf_subs.c",
            "bin/pax/file_subs.c",
            "bin/pax/ftree.c",
            "bin/pax/gen_subs.c",
            "bin/pax/getoldopt.c",
            "bin/pax/options.c",
            "bin/pax/pat_rep.c",
            "bin/pax/pax.c",
            "bin/pax/sel_subs.c",
            "bin/pax/tables.c",
            "bin/pax/tar.c",
            "bin/pax/tty_subs.c",
        ),
        ("-DSMALL", "-DNO_CPIO", "-I{NB_SRC}/bin/pax"),
        (),
    ),
    ("pwd", ("bin/pwd/pwd.c",), (), ()),
    ("rm", ("bin/rm/rm.c",), (), ()),
    ("rmdir", ("bin/rmdir/rmdir.c",), (), ()),
    ("sleep", ("bin/sleep/sleep.c",), (), ()),
    (
        "stty",
        (
            "bin/stty/cchar.c",
            "bin/stty/gfmt.c",
            "bin/stty/key.c",
            "bin/stty/modes.c",
            "bin/stty/print.c",
            "bin/stty/stty.c",
        ),
        ("-include", "sys/ttydefaults.h"),
        (),
    ),
    ("sync", ("bin/sync/sync.c",), (), ()),
    ("test", ("bin/test/test.c",), (), ()),
    ("chown", ("sbin/chown/chown.c",), (), ()),
    ("basename", ("usr.bin/basename/basename.c",), (), ()),
    ("cal", ("usr.bin/cal/cal.c",), (), ()),
    ("cmp", ("usr.bin/cmp/cmp.c", "usr.bin/cmp/misc.c", "usr.bin/cmp/regular.c", "usr.bin/cmp/special.c"), (), ()),
    ("comm", ("usr.bin/comm/comm.c",), (), ()),
    ("cut", ("usr.bin/cut/cut.c",), (), ()),
    ("dirname", ("usr.bin/dirname/dirname.c",), (), ()),
    ("du", ("usr.bin/du/du.c",), (), ()),
    ("env", ("usr.bin/env/env.c",), (), ()),
    ("expand", ("usr.bin/expand/expand.c",), (), ()),
    (
        "find",
        (
            "usr.bin/find/find.c",
            "usr.bin/find/function.c",
            "usr.bin/find/ls.c",
            "usr.bin/find/main.c",
            "usr.bin/find/misc.c",
            "usr.bin/find/operator.c",
            "usr.bin/find/option.c",
        ),
        (),
        (),
    ),
    ("fold", ("usr.bin/fold/fold.c",), (), ()),
    ("getconf", ("usr.bin/getconf/getconf.c",), ("-D_NETBSD_SOURCE",), ()),
    (
        "grep",
        (
            "usr.bin/grep/fastgrep.c",
            "usr.bin/grep/file.c",
            "usr.bin/grep/grep.c",
            "usr.bin/grep/queue.c",
            "usr.bin/grep/util.c",
        ),
        ("-DWITHOUT_BZ2", "-DWITHOUT_GZIP", "-DWITHOUT_NLS"),
        (),
    ),
    (
        "gzip",
        ("usr.bin/gzip/gzip.c",),
        (
            "-DNO_BZIP2_SUPPORT",
            "-DNO_COMPRESS_SUPPORT",
            "-DNO_XZ_SUPPORT",
            "-DNO_LZ_SUPPORT",
            "-DNO_PACK_SUPPORT",
            "-I{ZLIB_INC}",
        ),
        ("-L{LIB_DIR}", "-lz", "-Wl,-rpath,/lib"),
    ),
    ("head", ("usr.bin/head/head.c",), (), ()),
    (
        "hexdump",
        (
            "usr.bin/hexdump/conv.c",
            "usr.bin/hexdump/display.c",
            "usr.bin/hexdump/hexdump.c",
            "usr.bin/hexdump/hexsyntax.c",
            "usr.bin/hexdump/odsyntax.c",
            "usr.bin/hexdump/parse.c",
        ),
        (),
        (),
    ),
    ("id", ("usr.bin/id/id.c",), (), ()),
    ("join", ("usr.bin/join/join.c",), (), ()),
    ("logger", ("usr.bin/logger/logger.c",), (), ()),
    ("logname", ("usr.bin/logname/logname.c",), (), ()),
    ("mkfifo", ("usr.bin/mkfifo/mkfifo.c",), (), ()),
    ("mktemp", ("usr.bin/mktemp/mktemp.c",), (), ()),
    ("nice", ("usr.bin/nice/nice.c",), (), ()),
    ("nl", ("usr.bin/nl/nl.c",), (), ()),
    ("nohup", ("usr.bin/nohup/nohup.c",), (), ()),
    ("paste", ("usr.bin/paste/paste.c",), (), ()),
    (
        "patch",
        (
            "usr.bin/patch/backupfile.c",
            "usr.bin/patch/inp.c",
            "usr.bin/patch/mkpath.c",
            "usr.bin/patch/patch.c",
            "usr.bin/patch/pch.c",
            "usr.bin/patch/util.c",
        ),
        (),
        (),
    ),
    ("pathchk", ("usr.bin/pathchk/pathchk.c",), (), ()),
    ("pr", ("usr.bin/pr/egetopt.c", "usr.bin/pr/pr.c"), (), ()),
    ("printenv", ("usr.bin/printenv/printenv.c",), (), ()),
    ("printf", ("usr.bin/printf/printf.c",), (), ()),
    ("realpath", ("usr.bin/realpath/realpath.c",), (), ()),
    ("renice", ("usr.bin/renice/renice.c",), (), ()),
    ("rev", ("usr.bin/rev/rev.c",), (), ()),
    ("sed", ("usr.bin/sed/compile.c", "usr.bin/sed/main.c", "usr.bin/sed/misc.c", "usr.bin/sed/process.c"), (), ()),
    ("seq", ("usr.bin/seq/seq.c",), (), ()),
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
        (),
    ),
    ("split", ("usr.bin/split/split.c",), (), ()),
    ("stat", ("usr.bin/stat/stat.c",), (), ()),
    (
        "tail",
        (
            "usr.bin/tail/forward.c",
            "usr.bin/tail/misc.c",
            "usr.bin/tail/read.c",
            "usr.bin/tail/reverse.c",
            "usr.bin/tail/tail.c",
        ),
        (),
        (),
    ),
    ("tee", ("usr.bin/tee/tee.c",), (), ()),
    (
        "time",
        ("usr.bin/time/time.c", "bin/csh/time.c"),
        ("-DNOT_CSH", "-include", "sys/resource.h", "-I{NB_SRC}/usr.bin/time", "-I{NB_SRC}/bin"),
        (),
    ),
    ("timeout", ("usr.bin/timeout/timeout.c",), (), ()),
    ("touch", ("usr.bin/touch/touch.c",), (), ()),
    ("tr", ("usr.bin/tr/tr.c", "usr.bin/tr/str.c"), (), ()),
    ("tty", ("usr.bin/tty/tty.c",), (), ()),
    ("uname", ("usr.bin/uname/uname.c",), (), ()),
    ("unexpand", ("usr.bin/unexpand/unexpand.c",), (), ()),
    ("uniq", ("usr.bin/uniq/uniq.c",), (), ()),
    ("wc", ("usr.bin/wc/wc.c",), (), ()),
    ("xargs", ("usr.bin/xargs/xargs.c", "usr.bin/xargs/strnsubst.c"), (), ()),
    ("yes", ("usr.bin/yes/yes.c",), (), ()),
    (
        "awk",
        (
            "external/historical/nawk/dist/b.c",
            "external/historical/nawk/dist/lex.c",
            "external/historical/nawk/dist/lib.c",
            "external/historical/nawk/dist/main.c",
            "external/historical/nawk/dist/parse.c",
            "external/historical/nawk/dist/proctab.c",
            "external/historical/nawk/dist/run.c",
            "external/historical/nawk/dist/tran.c",
            "external/historical/nawk/dist/ytab.c",
        ),
        ("-I{NAWK_INC}", "-I{NB_SRC}/external/historical/nawk/dist"),
        ("-lm",),
    ),
    (
        "less",
        (
            "external/bsd/less/dist/main.c",
            "external/bsd/less/dist/screen.c",
            "external/bsd/less/dist/brac.c",
            "external/bsd/less/dist/ch.c",
            "external/bsd/less/dist/charset.c",
            "external/bsd/less/dist/cmdbuf.c",
            "external/bsd/less/dist/command.c",
            "external/bsd/less/dist/cvt.c",
            "external/bsd/less/dist/decode.c",
            "external/bsd/less/dist/edit.c",
            "external/bsd/less/dist/filename.c",
            "external/bsd/less/dist/forwback.c",
            "external/bsd/less/dist/help.c",
            "external/bsd/less/dist/ifile.c",
            "external/bsd/less/dist/input.c",
            "external/bsd/less/dist/jump.c",
            "external/bsd/less/dist/line.c",
            "external/bsd/less/dist/linenum.c",
            "external/bsd/less/dist/lsystem.c",
            "external/bsd/less/dist/mark.c",
            "external/bsd/less/dist/optfunc.c",
            "external/bsd/less/dist/option.c",
            "external/bsd/less/dist/opttbl.c",
            "external/bsd/less/dist/os.c",
            "external/bsd/less/dist/output.c",
            "external/bsd/less/dist/pattern.c",
            "external/bsd/less/dist/position.c",
            "external/bsd/less/dist/prompt.c",
            "external/bsd/less/dist/search.c",
            "external/bsd/less/dist/signal.c",
            "external/bsd/less/dist/tags.c",
            "external/bsd/less/dist/ttyin.c",
            "external/bsd/less/dist/version.c",
        ),
        (
            "-Wno-deprecated-non-prototype",
            "-include",
            "sys/cdefs.h",
            "-I{NB_SRC}/external/bsd/less/dist",
            '-DBINDIR="/bin"',
            '-DSYSDIR="/etc"',
        ),
        (),
    ),
)

# Multi-name POSIX/BSD command symlinks installed under /bin.
NETBSD_BIN_SYMLINKS: tuple[tuple[str, str], ...] = (
    ("[", "test"),
    ("chgrp", "chown"),
    ("egrep", "grep"),
    ("fgrep", "grep"),
    ("gunzip", "gzip"),
    ("gzcat", "gzip"),
    ("zcat", "gzip"),
    ("tar", "pax"),
    ("readlink", "stat"),
    ("od", "hexdump"),
    ("more", "less"),
    ("page", "less"),
    ("make", "bmake"),
)

# Build-time-only local timed(8) RPC fallback so unmodified bin/date/date.c sets local clock directly.
DATE_NONET_C = """#include <time.h>
int netsettime(time_t t);
int netsettime(time_t t)
{
    (void)t;
    return 1;
}
"""


def _run(cmd: list[str], cwd: Path | None = None, env: dict[str, str] | None = None) -> None:
    subprocess.run(cmd, cwd=str(cwd) if cwd else None, env=env, check=True)


def _compile_parallel(jobs: list[list[str]], max_workers: int) -> None:
    with ThreadPoolExecutor(max_workers=max_workers) as pool:
        futures = [pool.submit(_run, cmd) for cmd in jobs]
        for fut in futures:
            fut.result()


def _build_libz(cc: Path, zlib_src: Path, obj_dir: Path, rootfs: Path, jobs: int) -> Path:
    obj_dir.mkdir(parents=True, exist_ok=True)
    objs: list[Path] = []
    cmds: list[list[str]] = []
    for fname in ZLIB_SOURCES:
        obj = obj_dir / (fname[:-2] + ".o")
        objs.append(obj)
        cmds.append([
            str(cc), "-O2", "-fPIC", "-DHAVE_UNISTD_H", "-DHAVE_STDARG_H",
            "-c", str(zlib_src / fname), "-o", str(obj),
        ])
    _compile_parallel(cmds, jobs)
    libz = rootfs / "lib" / "libz.so.1"
    _run([str(cc), "-shared", "-Wl,-soname,libz.so.1", *[str(o) for o in objs], "-o", str(libz)])
    link = rootfs / "lib" / "libz.so"
    if link.exists() or link.is_symlink():
        link.unlink()
    os.symlink("libz.so.1", link)
    return libz


def _build_libedit(cc: Path, nb_src: Path, obj_dir: Path, rootfs: Path, jobs: int) -> Path:
    obj_dir.mkdir(parents=True, exist_ok=True)
    ed_src = nb_src / "lib" / "libedit"
    makelist = ed_src / "makelist"

    for base in ("vi", "emacs", "common"):
        hdr = subprocess.run(
            ["sh", str(makelist), "-h", str(ed_src / f"{base}.c")],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=True,
        ).stdout
        (obj_dir / f"{base}.h").write_text(hdr, encoding="utf-8")

    ahdrs = [str(obj_dir / f"{b}.h") for b in ("vi", "emacs", "common")]
    asrcs = [str(ed_src / f"{b}.c") for b in ("vi", "emacs", "common")]
    for flag, out_name, inputs in (
        ("-fh", "fcns.h", ahdrs),
        ("-fc", "func.h", ahdrs),
        ("-bh", "help.h", asrcs),
    ):
        gen = subprocess.run(
            ["sh", str(makelist), flag, *inputs],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=True,
        ).stdout
        (obj_dir / out_name).write_text(gen, encoding="utf-8")

    objs: list[Path] = []
    cmds: list[list[str]] = []
    for fname in LIBEDIT_SOURCES:
        obj = obj_dir / (fname[:-2] + ".o")
        objs.append(obj)
        cmds.append([
            str(cc), "-O2", "-fPIC", f"-I{obj_dir}", f"-I{ed_src}",
            "-c", str(ed_src / fname), "-o", str(obj),
        ])
    _compile_parallel(cmds, jobs)

    libedit = rootfs / "lib" / "libedit.so.0"
    _run([
        str(cc), "-shared", "-Wl,-soname,libedit.so.0",
        *[str(o) for o in objs], "-o", str(libedit),
    ])
    link = rootfs / "lib" / "libedit.so"
    if link.exists() or link.is_symlink():
        link.unlink()
    os.symlink("libedit.so.0", link)
    return libedit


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

    mk_src = bmake_src / "mk"
    mk_dst = rootfs / "usr" / "share" / "mk"
    if mk_dst.exists():
        shutil.rmtree(mk_dst)
    shutil.copytree(mk_src, mk_dst)
    return bmake_bin


def _build_netbsd_sh(cc: Path, nb_src: Path, obj_dir: Path, rootfs: Path, jobs: int) -> Path:
    obj_dir.mkdir(parents=True, exist_ok=True)
    sh_src = nb_src / "bin" / "sh"
    ed_src = nb_src / "lib" / "libedit"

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
            str(cc), "-O2", "-DSHELL",
            f"-I{obj_dir}", f"-I{sh_src}", f"-I{ed_src}",
            "-c", str(src), "-o", str(obj),
        ])
    _compile_parallel(cmds, jobs)

    sh_bin = rootfs / "bin" / "sh"
    _run([
        str(cc), *[str(o) for o in objs],
        f"-L{rootfs / 'lib'}", "-ledit", "-Wl,-rpath,/lib",
        "-o", str(sh_bin),
    ])
    return sh_bin


BYACC_HOST_SOURCES = (
    "closure.c",
    "error.c",
    "graph.c",
    "lalr.c",
    "lr0.c",
    "main.c",
    "mkpar.c",
    "mstring.c",
    "output.c",
    "reader.c",
    "symtab.c",
    "verbose.c",
    "warshall.c",
    "yaccpar.c",
)


def _build_host_byacc(nb_src: Path, obj_dir: Path) -> Path:
    host_cc = (
        os.environ.get("MICROS_CLANG")
        or os.environ.get("CC")
        or shutil.which("clang")
        or shutil.which("cc")
    )
    if not host_cc:
        raise RuntimeError("no host C compiler found to build NetBSD byacc")
    byacc_dist = nb_src / "external" / "bsd" / "byacc" / "dist"
    byacc_inc = nb_src / "external" / "bsd" / "byacc" / "include"
    byacc_bin = obj_dir / "host_byacc"
    _run([
        host_cc,
        "-O2",
        "-DHAVE_CONFIG_H",
        "-D__dead=__attribute__((__noreturn__))",
        "-D__unused=__attribute__((__unused__))",
        "-D__printflike(a,b)=__attribute__((__format__(__printf__,a,b)))",
        "-D__RCSID(x)=",
        "-D__COPYRIGHT(x)=",
        f"-I{byacc_inc}",
        f"-I{byacc_dist}",
        *[str(byacc_dist / s) for s in BYACC_HOST_SOURCES],
        "-o",
        str(byacc_bin),
    ])
    return byacc_bin


def _build_netbsd_coreutils(
    cc: Path,
    nb_src: Path,
    zlib_src: Path,
    obj_dir: Path,
    rootfs: Path,
    jobs: int,
) -> list[Path]:
    obj_dir.mkdir(parents=True, exist_ok=True)
    nawk_inc = obj_dir / "nawk_inc"
    nawk_inc.mkdir(exist_ok=True)
    shutil.copy2(nb_src / "external" / "historical" / "nawk" / "dist" / "ytab.h", nawk_inc / "awkgram.h")

    byacc_bin = _build_host_byacc(nb_src, obj_dir)
    expr_c = obj_dir / "expr.c"
    _run([str(byacc_bin), "-o", str(expr_c), str(nb_src / "bin" / "expr" / "expr.y")])

    date_nonet = obj_dir / "date_nonet.c"
    date_nonet.write_text(DATE_NONET_C, encoding="ascii")

    subs = {
        "NB_SRC": str(nb_src),
        "ZLIB_INC": str(zlib_src),
        "NAWK_INC": str(nawk_inc),
        "LIB_DIR": str(rootfs / "lib"),
        "DATE_NONET_C": str(date_nonet),
        "EXPR_C": str(expr_c),
    }

    compile_cmds: list[list[str]] = []
    link_specs: list[tuple[Path, list[Path], list[str]]] = []

    for name, rel_files, extra_cflags, extra_ldflags in NETBSD_COREUTILS:
        cflags = [f.format(**subs) for f in extra_cflags]
        ldflags = [f.format(**subs) for f in extra_ldflags]
        util_objs: list[Path] = []
        for idx, rel in enumerate(rel_files):
            src = Path(rel.format(**subs)) if rel.startswith("{") else (nb_src / rel)
            obj = obj_dir / f"{name}_{idx:02d}_{src.stem}.o"
            util_objs.append(obj)
            compile_cmds.append([str(cc), "-O2", *cflags, "-c", str(src), "-o", str(obj)])
        link_specs.append((rootfs / "bin" / name, util_objs, ldflags))

    _compile_parallel(compile_cmds, jobs)

    link_cmds = [
        [str(cc), *[str(o) for o in objs], *ldflags, "-o", str(out_bin)]
        for out_bin, objs, ldflags in link_specs
    ]
    _compile_parallel(link_cmds, jobs)
    return [out_bin for out_bin, _, _ in link_specs]


def _compute_build_fingerprint(repo_root: Path, sysroot: Path) -> str:
    h = hashlib.sha256()
    fixed_inputs = (
        repo_root / "ports" / "upstream.json",
        repo_root / "tools" / "build_netbsd_userland.py",
        sysroot / "bin" / "micros-rv64-cc",
        sysroot / "usr" / "lib" / "libc.so",
        sysroot / "usr" / "lib" / "crt0.o",
    )
    for p in fixed_inputs:
        if not p.is_file():
            raise FileNotFoundError(f"missing NetBSD userland build input: {p}")
        h.update(str(p.name).encode("utf-8"))
        h.update(b"\0")
        h.update(p.read_bytes())
        h.update(b"\0")
    inc_root = sysroot / "usr" / "include"
    if inc_root.is_dir():
        for hdr in sorted(inc_root.rglob("*.h")):
            if hdr.is_file():
                h.update(hdr.relative_to(inc_root).as_posix().encode("utf-8"))
                h.update(b"\0")
                h.update(hdr.read_bytes())
                h.update(b"\0")
    return h.hexdigest()


def _rootfs_looks_complete(rootfs: Path) -> bool:
    required = (
        rootfs / "lib" / "libz.so.1",
        rootfs / "lib" / "libedit.so.0",
        rootfs / "bin" / "sh",
        rootfs / "bin" / "bmake",
        rootfs / "bin" / "true",
        rootfs / "bin" / "false",
        *(rootfs / "bin" / name for name, _, _, _ in NETBSD_COREUTILS),
        *(rootfs / "bin" / alias for alias, _ in NETBSD_BIN_SYMLINKS),
    )
    return all(p.exists() or p.is_symlink() for p in required)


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
    stamp_path = work_dir / ".netbsd-userland.stamp"
    fingerprint = _compute_build_fingerprint(repo_root, sysroot)
    if (
        stamp_path.is_file()
        and stamp_path.read_text(encoding="ascii").strip() == fingerprint
        and _rootfs_looks_complete(rootfs)
    ):
        return rootfs

    if stamp_path.exists():
        stamp_path.unlink()
    if rootfs.exists():
        shutil.rmtree(rootfs)
    (rootfs / "bin").mkdir(parents=True, exist_ok=True)
    (rootfs / "lib").mkdir(parents=True, exist_ok=True)
    (rootfs / "usr" / "bin").mkdir(parents=True, exist_ok=True)
    (rootfs / "usr" / "share").mkdir(parents=True, exist_ok=True)

    zlib_src = fetch_upstream.ensure_package(repo_root, manifest, "zlib", cache_dir, src_root)
    bmake_src = fetch_upstream.ensure_package(repo_root, manifest, "bmake", cache_dir, src_root)
    nb_src = fetch_upstream.ensure_package(repo_root, manifest, "netbsd", cache_dir, src_root)

    with tempfile.TemporaryDirectory(prefix="micros-nb-build-") as tmp_obj:
        obj_root = Path(tmp_obj)
        libz = _build_libz(cc, zlib_src, obj_root / "zlib", rootfs, jobs)
        libedit = _build_libedit(cc, nb_src, obj_root / "libedit", rootfs, jobs)
        bmake_bin = _build_bmake(cc, bmake_src, obj_root / "bmake", rootfs, jobs)
        sh_bin = _build_netbsd_sh(cc, nb_src, obj_root / "sh", rootfs, jobs)
        util_bins = _build_netbsd_coreutils(cc, nb_src, zlib_src, obj_root / "coreutils", rootfs, jobs)

    for shlib in (libz, libedit):
        build_upstream_pkgs._verify_rv64_softfloat_elf(shlib, expect_pie=False)
        os.chmod(shlib, 0o755)
    for exe in (bmake_bin, sh_bin, *util_bins):
        build_upstream_pkgs._verify_rv64_softfloat_elf(exe, expect_pie=True)
        os.chmod(exe, 0o755)

    # Install unmodified NetBSD POSIX true/false shell utilities.
    for script_name, rel in (("true", "usr.bin/true/true.sh"), ("false", "usr.bin/false/false.sh")):
        dst = rootfs / "bin" / script_name
        shutil.copy2(nb_src / rel, dst)
        os.chmod(dst, 0o755)

    # Install standard multi-name symlinks.
    for alias, target in NETBSD_BIN_SYMLINKS:
        lp = rootfs / "bin" / alias
        if lp.exists() or lp.is_symlink():
            lp.unlink()
        os.symlink(target, lp)
    for alias in ("bmake", "make"):
        lp = rootfs / "usr" / "bin" / alias
        if lp.exists() or lp.is_symlink():
            lp.unlink()
        os.symlink("/bin/bmake", lp)

    stamp_path.write_text(fingerprint + "\n", encoding="ascii")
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

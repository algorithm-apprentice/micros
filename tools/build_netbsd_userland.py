#!/usr/bin/env -S python3.15 -E -S -B
"""Cross-compile unmodified NetBSD 10 libraries (libedit, libterminfo, libcurses, libbz2), /bin/sh, 78 /bin coreutils, nvi, mandoc, 20 /usr/bin tools, and bmake via micros --sysroot."""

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
            "-I{NB_SRC}/lib/libterminfo",
            '-DBINDIR="/bin"',
            '-DSYSDIR="/etc"',
        ),
        ("-L{LIB_DIR}", "-lterminfo", "-Wl,-rpath,/lib"),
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

# Multi-name POSIX/BSD command symlinks installed under /usr/bin.
NETBSD_USRBIN_SYMLINKS: tuple[tuple[str, str], ...] = (
    ("ex", "vi"),
    ("view", "vi"),
    ("bunzip2", "bzip2"),
    ("bzcat", "bzip2"),
    ("lex", "flex"),
    ("man", "mandoc"),
    ("apropos", "mandoc"),
    ("whatis", "mandoc"),
    ("makewhatis", "mandoc"),
)

# Authentic unmodified NetBSD 10 manual pages installed under /usr/share/man/man1/.
NETBSD_MAN1_PAGES: tuple[tuple[str, str], ...] = (
    ("sh.1", "bin/sh/sh.1"),
    ("vi.1", "external/bsd/nvi/dist/docs/vi.man/vi.1"),
    ("tput.1", "usr.bin/tput/tput.1"),
    ("infocmp.1", "usr.bin/infocmp/infocmp.1"),
    ("tic.1", "usr.bin/tic/tic.1"),
    ("tabs.1", "usr.bin/tabs/tabs.1"),
    ("bc.1", "external/bsd/bc/dist/bc.1"),
    ("m4.1", "usr.bin/m4/m4.1"),
    ("bzip2.1", "external/bsd/bzip2/dist/bzip2.1"),
    ("flex.1", "external/bsd/flex/bin/flex.1"),
    ("yacc.1", "external/bsd/byacc/dist/yacc.1"),
    ("flock.1", "usr.bin/flock/flock.1"),
    ("tsort.1", "usr.bin/tsort/tsort.1"),
    ("mandoc.1", "external/bsd/mdocml/dist/mandoc.1"),
)

LIBCURSES_SOURCES: tuple[str, ...] = (
    "acs.c", "addbytes.c", "addch.c", "addchnstr.c", "addnstr.c", "attributes.c",
    "background.c", "bell.c", "border.c", "box.c", "chgat.c", "clear.c", "clearok.c",
    "clrtobot.c", "clrtoeol.c", "color.c", "copywin.c", "cr_put.c",
    "ctrace.c", "cur_hash.c", "curs_set.c",
    "curses.c", "delch.c", "deleteln.c", "delwin.c", "echochar.c", "erase.c", "fileio.c",
    "flushok.c", "fullname.c", "getch.c", "getstr.c", "getyx.c", "id_subwins.c", "idlok.c",
    "idcok.c", "immedok.c", "inch.c", "inchstr.c", "initscr.c", "insch.c", "insdelln.c",
    "insertln.c", "insstr.c", "instr.c", "keypad.c", "keyname.c", "leaveok.c", "line.c",
    "meta.c", "mouse.c", "move.c",
    "mvwin.c", "newwin.c", "nodelay.c", "notimeout.c", "overlay.c", "overwrite.c", "pause.c",
    "printw.c", "putchar.c", "refresh.c", "resize.c", "ripoffline.c", "scanw.c", "screen.c",
    "scroll.c", "scrollok.c", "setterm.c", "slk.c", "standout.c", "syncok.c", "timeout.c",
    "toucholap.c", "touchwin.c", "tstp.c", "tty.c", "unctrl.c", "underscore.c", "version.c",
    "cchar.c", "add_wch.c", "add_wchstr.c", "addwstr.c", "echo_wchar.c", "ins_wch.c",
    "ins_wstr.c", "get_wch.c", "get_wstr.c", "in_wch.c", "in_wchstr.c", "inwstr.c",
)

LIBBZ2_SOURCES: tuple[str, ...] = (
    "blocksort.c", "huffman.c", "crctable.c", "randtable.c",
    "compress.c", "decompress.c", "bzlib.c",
)

NETBSD_DB1_SOURCES: tuple[str, ...] = (
    "lib/libc/db/db/db.c",
    "lib/libc/db/db/dbfile.c",
    "lib/libc/db/mpool/mpool.c",
    "lib/libc/db/btree/bt_close.c",
    "lib/libc/db/btree/bt_conv.c",
    "lib/libc/db/btree/bt_debug.c",
    "lib/libc/db/btree/bt_delete.c",
    "lib/libc/db/btree/bt_get.c",
    "lib/libc/db/btree/bt_open.c",
    "lib/libc/db/btree/bt_overflow.c",
    "lib/libc/db/btree/bt_page.c",
    "lib/libc/db/btree/bt_put.c",
    "lib/libc/db/btree/bt_search.c",
    "lib/libc/db/btree/bt_seq.c",
    "lib/libc/db/btree/bt_split.c",
    "lib/libc/db/btree/bt_utils.c",
    "lib/libc/db/recno/rec_close.c",
    "lib/libc/db/recno/rec_delete.c",
    "lib/libc/db/recno/rec_get.c",
    "lib/libc/db/recno/rec_open.c",
    "lib/libc/db/recno/rec_put.c",
    "lib/libc/db/recno/rec_search.c",
    "lib/libc/db/recno/rec_seq.c",
    "lib/libc/db/recno/rec_utils.c",
    "lib/libc/db/hash/hash.c",
    "lib/libc/db/hash/hash_bigkey.c",
    "lib/libc/db/hash/hash_buf.c",
    "lib/libc/db/hash/hash_func.c",
    "lib/libc/db/hash/hash_log2.c",
    "lib/libc/db/hash/hash_page.c",
)

NVI_SOURCES: tuple[str, ...] = (
    "api.c", "cl_bsd.c", "cl_funcs.c", "cl_main.c", "cl_read.c", "cl_screen.c", "cl_term.c",
    "conv.c", "cut.c", "delete.c", "ex.c", "ex_abbrev.c", "ex_append.c",
    "ex_args.c", "ex_argv.c", "ex_at.c", "ex_bang.c", "ex_cd.c", "ex_cmd.c", "ex_cscope.c",
    "ex_delete.c", "ex_display.c", "ex_edit.c", "ex_equal.c", "ex_file.c", "ex_filter.c",
    "ex_global.c", "ex_init.c", "ex_join.c", "ex_map.c", "ex_mark.c", "ex_mkexrc.c",
    "ex_move.c", "ex_open.c", "ex_perl.c", "ex_preserve.c", "ex_print.c", "ex_put.c",
    "ex_quit.c", "ex_read.c", "ex_screen.c", "ex_script.c", "ex_set.c", "ex_shell.c",
    "ex_shift.c", "ex_source.c", "ex_stop.c", "ex_subst.c", "ex_tag.c", "ex_tcl.c",
    "ex_txt.c", "ex_undo.c", "ex_usage.c", "ex_util.c", "ex_version.c", "ex_visual.c",
    "ex_write.c", "ex_yank.c", "ex_z.c", "exf.c", "getc.c", "gs.c",
    "key.c", "trace.c",
    "main.c", "mark.c", "msg.c", "nothread.c", "options.c", "options_f.c", "put.c", "recover.c",
    "screen.c", "search.c", "seq.c", "util.c", "v_at.c", "v_ch.c", "v_cmd.c", "v_delete.c",
    "v_event.c", "v_ex.c", "v_increment.c", "v_init.c", "v_itxt.c", "v_left.c", "v_mark.c",
    "v_match.c", "v_paragraph.c", "v_put.c", "v_redraw.c", "v_replace.c", "v_right.c",
    "v_screen.c", "v_scroll.c", "v_search.c", "v_section.c", "v_sentence.c", "v_status.c",
    "v_txt.c", "v_ulcase.c", "v_undo.c", "v_util.c", "v_word.c", "v_xchar.c", "v_yank.c",
    "v_z.c", "v_zexit.c", "vi.c", "vs_line.c", "vs_msg.c", "vs_refresh.c",
    "vs_relative.c", "vs_smap.c", "vs_split.c",
    "regcomp.c", "regerror.c", "regexec.c", "regfree.c", "vi_db1.c", "log1.c",
)

NVI_NOTUSED_SOURCES: tuple[str, ...] = (
    "ip_funcs.c", "ip_read.c", "ip_screen.c", "ip_term.c",
    "ip_run.c", "ip_send.c", "ip_trans.c", "ipc_cmd.c", "ipc_method.c",
)

FLEX_CORE_SOURCES: tuple[str, ...] = (
    "buf.c", "ccl.c", "dfa.c", "ecs.c", "filter.c", "gen.c", "main.c",
    "misc.c", "nfa.c", "options.c", "regex.c", "scanflags.c", "scanopt.c",
    "sym.c", "tables.c", "tables_shared.c", "tblcmp.c", "yylex.c",
)

MANDOC_SOURCES: tuple[str, ...] = (
    "arch.c", "att.c", "chars.c", "compat_ohash.c", "compat_recallocarray.c",
    "eqn.c", "lib.c", "man.c", "man_macro.c", "man_validate.c", "mandoc.c",
    "mandoc_aux.c", "mandoc_msg.c", "mandoc_ohash.c", "mandoc_xr.c", "mdoc.c",
    "mdoc_argv.c", "mdoc_macro.c", "mdoc_man.c", "mdoc_state.c", "mdoc_validate.c",
    "msec.c", "preconv.c", "read.c", "roff.c", "roff_validate.c", "st.c", "tag.c",
    "tbl.c", "tbl_data.c", "tbl_layout.c", "tbl_opts.c",
    "eqn_html.c", "eqn_term.c", "html.c", "dba.c", "dba_array.c", "dba_read.c",
    "dba_write.c", "dbm.c", "dbm_map.c", "main.c", "man_html.c", "man_term.c",
    "mandocdb.c", "manpath.c", "mansearch.c", "mdoc_html.c", "mdoc_markdown.c",
    "mdoc_term.c", "out.c", "roff_html.c", "roff_term.c", "tbl_html.c", "tbl_term.c",
    "term.c", "term_ascii.c", "term_ps.c", "term_tab.c", "tree.c",
)

NETBSD_USRBIN_SMALL: tuple[tuple[str, tuple[str, ...], tuple[str, ...], tuple[str, ...]], ...] = (
    (
        "infocmp",
        ("usr.bin/infocmp/infocmp.c",),
        ("-I{NB_SRC}/lib/libterminfo",),
        ("-L{LIB_DIR}", "-lterminfo", "-Wl,-rpath,/lib"),
    ),
    (
        "tput",
        ("usr.bin/tput/tput.c",),
        ("-I{NB_SRC}/lib/libterminfo",),
        ("-L{LIB_DIR}", "-lterminfo", "-Wl,-rpath,/lib"),
    ),
    (
        "tabs",
        ("usr.bin/tabs/tabs.c",),
        ("-I{NB_SRC}/lib/libterminfo",),
        ("-L{LIB_DIR}", "-lterminfo", "-Wl,-rpath,/lib"),
    ),
    (
        "bzip2",
        ("external/bsd/bzip2/dist/bzip2.c",),
        ("-I{NB_SRC}/external/bsd/bzip2/dist",),
        ("-L{LIB_DIR}", "-lbz2", "-Wl,-rpath,/lib"),
    ),
    ("column", ("usr.bin/column/column.c",), (), ()),
    (
        "ctags",
        (
            "usr.bin/ctags/C.c", "usr.bin/ctags/ctags.c", "usr.bin/ctags/fortran.c",
            "usr.bin/ctags/lisp.c", "usr.bin/ctags/print.c", "usr.bin/ctags/tree.c",
            "usr.bin/ctags/yacc.c",
        ),
        (),
        (),
    ),
    ("flock", ("usr.bin/flock/flock.c",), (), ()),
    ("getopt", ("usr.bin/getopt/getopt.c",), (), ()),
    ("jot", ("usr.bin/jot/jot.c",), (), ()),
    ("lam", ("usr.bin/lam/lam.c",), (), ()),
    ("look", ("usr.bin/look/look.c",), (), ()),
    ("unvis", ("usr.bin/unvis/unvis.c",), (), ()),
    ("whereis", ("usr.bin/whereis/whereis.c",), (), ()),
)

NETBSD_USRBIN_REQUIRED: tuple[str, ...] = (
    "vi", "tic", "infocmp", "tput", "clear", "tabs", "bzip2",
    "yacc", "flex", "bc", "m4", "mandoc", "tsort",
    *(name for name, _, _, _ in NETBSD_USRBIN_SMALL),
)

HOST_SYS_ENDIAN_H = """#ifndef _MICROS_HOST_SYS_ENDIAN_H
#define _MICROS_HOST_SYS_ENDIAN_H
#include <endian.h>
#include <stdint.h>
#include <string.h>
static inline uint16_t le16dec(const void *p) { uint16_t v; memcpy(&v, p, 2); return le16toh(v); }
static inline uint32_t le32dec(const void *p) { uint32_t v; memcpy(&v, p, 4); return le32toh(v); }
static inline void le16enc(void *p, uint16_t v) { v = htole16(v); memcpy(p, &v, 2); }
static inline void le32enc(void *p, uint32_t v) { v = htole32(v); memcpy(p, &v, 4); }
#endif
"""

HOST_UTIL_H = """#ifndef _MICROS_HOST_UTIL_H
#define _MICROS_HOST_UTIL_H
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <err.h>
static inline void *ecalloc(size_t n, size_t s) { void *p = calloc(n, s); if (!p) err(1, "calloc"); return p; }
static inline void *emalloc(size_t s) { void *p = malloc(s); if (!p) err(1, "malloc"); return p; }
static inline void *erealloc(void *p, size_t s) { p = realloc(p, s); if (!p) err(1, "realloc"); return p; }
static inline char *estrdup(const char *s) { char *p = strdup(s); if (!p) err(1, "strdup"); return p; }
static inline int easprintf(char **ret, const char *fmt, ...) {
    va_list ap; int n;
    va_start(ap, fmt); n = vasprintf(ret, fmt, ap); va_end(ap);
    if (n < 0) err(1, "asprintf");
    return n;
}
#endif
"""

HOST_COMPAT_H = """#ifndef _MICROS_HOST_COMPAT_H
#define _MICROS_HOST_COMPAT_H
#define _GNU_SOURCE
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <err.h>
#include <sys/endian.h>
#define __RCSID(x)
#define __COPYRIGHT(x)
#define __dead __attribute__((__noreturn__))
#define __unused __attribute__((__unused__))
#define __printflike(a,b) __attribute__((__format__(__printf__,a,b)))
#define __arraycount(a) (sizeof(a)/sizeof((a)[0]))
#define __UNCONST(a) ((void *)(uintptr_t)(const void *)(a))
#define __predict_false(x) __builtin_expect(!!(x), 0)
#define __predict_true(x) __builtin_expect(!!(x), 1)
#define __BEGIN_DECLS
#define __END_DECLS
#define _DIAGASSERT(x) ((void)0)
#define __type_fit(t, a) 1
#define __weak_alias(a,b)
#define __GNUC_PREREQ__(x,y) 1
#define hdestroy1(f, d) hdestroy()
static const char *_micros_host_progname = "tool";
static inline void setprogname(const char *s) { _micros_host_progname = s; }
static inline const char *getprogname(void) { return _micros_host_progname; }
void mi_vector_hash(const void *key, size_t len, uint32_t seed, uint32_t hashes[3]);
#endif
"""

RV_BUILD_COMPAT_H = """#ifndef _MICROS_NB_BUILD_COMPAT_H
#define _MICROS_NB_BUILD_COMPAT_H
#include <stdarg.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>
#include <endian.h>
#include <sys/select.h>
#include <sys/cdefs.h>
typedef char *caddr_t;
#ifndef __va_list
#define __va_list va_list
#endif
#ifndef _DIAGASSERT
#define _DIAGASSERT(x) ((void)0)
#endif
#ifndef __type_fit
#define __type_fit(t, a) 1
#endif
#ifndef __CTASSERT
#define __CTASSERT(x) _Static_assert(x, #x)
#endif
#ifndef EFTYPE
#define EFTYPE EINVAL
#endif
#ifndef O_EXLOCK
#define O_EXLOCK 0
#endif
#ifndef O_SHLOCK
#define O_SHLOCK 0
#endif
static inline uint16_t le16dec(const void *p) { uint16_t v; memcpy(&v, p, 2); return le16toh(v); }
static inline uint32_t le32dec(const void *p) { uint32_t v; memcpy(&v, p, 4); return le32toh(v); }
static inline void le16enc(void *p, uint16_t v) { v = htole16(v); memcpy(p, &v, 2); }
static inline void le32enc(void *p, uint32_t v) { v = htole32(v); memcpy(p, &v, 4); }
static inline int fpurge(FILE *fp) { return fflush(fp); }
void mi_vector_hash(const void *key, size_t len, uint32_t seed, uint32_t hashes[3]);
#endif
"""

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


def _host_cc() -> str:
    host_cc = (
        os.environ.get("MICROS_CLANG")
        or os.environ.get("CC")
        or shutil.which("clang")
        or shutil.which("cc")
    )
    if not host_cc:
        raise RuntimeError("no host C compiler found to build NetBSD host bootstrap tools")
    return host_cc


def _prepare_build_compat(nb_src: Path, obj_root: Path) -> tuple[Path, Path, Path, Path]:
    host_inc = obj_root / "host_inc"
    (host_inc / "sys").mkdir(parents=True, exist_ok=True)
    (host_inc / "namespace.h").write_text("", encoding="ascii")
    (host_inc / "sys" / "endian.h").write_text(HOST_SYS_ENDIAN_H, encoding="ascii")
    (host_inc / "sys" / "stdint.h").write_text("#include <stdint.h>\n", encoding="ascii")
    (host_inc / "util.h").write_text(HOST_UTIL_H, encoding="ascii")
    shutil.copy2(nb_src / "sys" / "sys" / "bitops.h", host_inc / "sys" / "bitops.h")
    host_compat_h = obj_root / "host_compat.h"
    host_compat_h.write_text(HOST_COMPAT_H, encoding="ascii")

    rv_inc = obj_root / "rv_inc"
    (rv_inc / "sys").mkdir(parents=True, exist_ok=True)
    (rv_inc / "namespace.h").write_text("", encoding="ascii")
    (rv_inc / "sys" / "stdint.h").write_text("#include <stdint.h>\n", encoding="ascii")
    (rv_inc / "sys" / "endian.h").write_text('#include "nb_build_compat.h"\n', encoding="ascii")
    shutil.copy2(nb_src / "sys" / "sys" / "bitops.h", rv_inc / "sys" / "bitops.h")
    shutil.copy2(nb_src / "sys" / "sys" / "cdbr.h", rv_inc / "cdbr.h")
    for hdr in ("cdbw.h", "db.h", "mpool.h", "bitstring.h"):
        shutil.copy2(nb_src / "include" / hdr, rv_inc / hdr)
    rv_compat_h = rv_inc / "nb_build_compat.h"
    rv_compat_h.write_text(RV_BUILD_COMPAT_H, encoding="ascii")
    return host_inc, host_compat_h, rv_inc, rv_compat_h


def _build_host_byacc(nb_src: Path, obj_dir: Path) -> Path:
    obj_dir.mkdir(parents=True, exist_ok=True)
    byacc_dist = nb_src / "external" / "bsd" / "byacc" / "dist"
    byacc_inc = nb_src / "external" / "bsd" / "byacc" / "include"
    byacc_bin = obj_dir / "host_byacc"
    _run([
        _host_cc(),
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


def _build_host_nbperf(nb_src: Path, host_inc: Path, host_compat_h: Path, obj_dir: Path) -> Path:
    obj_dir.mkdir(parents=True, exist_ok=True)
    nbperf_dir = nb_src / "usr.bin" / "nbperf"
    nbperf_bin = obj_dir / "host_nbperf"
    _run([
        _host_cc(),
        "-O2",
        f"-I{host_inc}",
        "-include",
        str(host_compat_h),
        str(nbperf_dir / "nbperf.c"),
        str(nbperf_dir / "nbperf-bdz.c"),
        str(nbperf_dir / "nbperf-chm.c"),
        str(nbperf_dir / "nbperf-chm3.c"),
        str(nbperf_dir / "graph2.c"),
        str(nbperf_dir / "graph3.c"),
        str(nb_src / "common" / "lib" / "libc" / "stdlib" / "mi_vector_hash.c"),
        "-o",
        str(nbperf_bin),
    ])
    return nbperf_bin


def _build_host_flex(nb_src: Path, host_inc: Path, host_compat_h: Path, obj_dir: Path) -> tuple[Path, Path, str]:
    obj_dir.mkdir(parents=True, exist_ok=True)
    m4_bin = shutil.which("m4")
    if not m4_bin:
        raise RuntimeError("host 'm4' is required to generate NetBSD flex skel.c")
    flex_dist = nb_src / "external" / "bsd" / "flex" / "dist" / "src"
    flex_inc = nb_src / "external" / "bsd" / "flex" / "include"
    flex_ver = ""
    for line in (flex_inc / "config.h").read_text(encoding="utf-8").splitlines():
        if line.startswith('#define VERSION "') and line.endswith('"'):
            flex_ver = line[len('#define VERSION "'):-1]
            break
    if not flex_ver:
        raise RuntimeError(f"failed to parse NetBSD flex VERSION from {flex_inc / 'config.h'}")

    skel_out = subprocess.run(
        ["sh", str(flex_dist / "mkskel.sh"), str(flex_dist), m4_bin, flex_ver],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=True,
    ).stdout
    (obj_dir / "skel.c").write_text(skel_out, encoding="utf-8")
    shutil.copy2(flex_dist / "initparse.h", obj_dir / "parse.h")

    flex_srcs = [
        obj_dir / "skel.c",
        flex_dist / "initparse.c",
        flex_dist / "initscan.c",
        *(flex_dist / s for s in FLEX_CORE_SOURCES),
    ]
    flex_bin = obj_dir / "host_flex"
    _run([
        _host_cc(),
        "-O2",
        "-DHAVE_CONFIG_H",
        f'-DVERSION="{flex_ver}"',
        f'-DM4="{m4_bin}"',
        f"-I{host_inc}",
        "-include",
        str(host_compat_h),
        f"-I{obj_dir}",
        f"-I{flex_inc}",
        f"-I{flex_dist}",
        *[str(s) for s in flex_srcs],
        "-lm",
        "-o",
        str(flex_bin),
    ])
    return flex_bin, obj_dir, flex_ver


def _build_libterminfo(
    cc: Path,
    nb_src: Path,
    host_inc: Path,
    host_compat_h: Path,
    rv_inc: Path,
    rv_compat_h: Path,
    obj_dir: Path,
    rootfs: Path,
    jobs: int,
) -> tuple[Path, Path, Path]:
    obj_dir.mkdir(parents=True, exist_ok=True)
    ti_src = nb_src / "lib" / "libterminfo"
    nbperf_bin = _build_host_nbperf(nb_src, host_inc, host_compat_h, obj_dir / "nbperf")

    gen_env = dict(os.environ)
    gen_env["TOOL_NBPERF"] = str(nbperf_bin)
    gen_env["NETBSDSRCDIR"] = str(nb_src)

    hash_c = subprocess.run(
        ["sh", str(ti_src / "genhash"), str(ti_src / "term.h")],
        env=gen_env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=True,
    ).stdout
    (obj_dir / "hash.c").write_text(hash_c, encoding="utf-8")

    thash_c = subprocess.run(
        ["sh", str(ti_src / "genthash"), str(ti_src / "termcap_map.c")],
        env=gen_env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=True,
    ).stdout
    (obj_dir / "termcap_hash.c").write_text(thash_c, encoding="utf-8")

    host_tic = obj_dir / "host_tic"
    _run([
        _host_cc(),
        "-O2",
        "-DTERMINFO_COMPILE",
        "-DTERMINFO_DB",
        "-DTERMINFO_COMPAT",
        f"-I{host_inc}",
        "-include",
        str(host_compat_h),
        f"-I{obj_dir}",
        f"-I{ti_src}",
        f"-I{rv_inc}",
        str(nb_src / "usr.bin" / "tic" / "tic.c"),
        str(ti_src / "compile.c"),
        str(obj_dir / "hash.c"),
        str(nb_src / "lib" / "libc" / "cdb" / "cdbw.c"),
        str(nb_src / "common" / "lib" / "libc" / "stdlib" / "mi_vector_hash.c"),
        "-o",
        str(host_tic),
    ])

    gen_env["TOOL_TIC"] = str(host_tic)
    compiled_c = subprocess.run(
        ["sh", str(ti_src / "genterms"), str(ti_src / "term.h"), str(nb_src / "share" / "terminfo" / "terminfo")],
        env=gen_env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=True,
    ).stdout
    (obj_dir / "compiled_terms.c").write_text(compiled_c, encoding="utf-8")

    misc_dir = rootfs / "usr" / "share" / "misc"
    misc_dir.mkdir(parents=True, exist_ok=True)
    cdb_path = misc_dir / "terminfo.cdb"
    _run([str(host_tic), "-ax", "-o", str(cdb_path), str(nb_src / "share" / "terminfo" / "terminfo")])
    os.chmod(cdb_path, 0o644)

    ti_srcs = (
        ti_src / "term.c",
        ti_src / "ti.c",
        ti_src / "setupterm.c",
        ti_src / "curterm.c",
        ti_src / "tparm.c",
        ti_src / "tputs.c",
        ti_src / "termcap.c",
        ti_src / "compile.c",
        obj_dir / "hash.c",
        nb_src / "common" / "lib" / "libc" / "cdb" / "cdbr.c",
        nb_src / "common" / "lib" / "libc" / "stdlib" / "mi_vector_hash.c",
    )
    objs: list[Path] = []
    cmds: list[list[str]] = []
    for idx, src in enumerate(ti_srcs):
        obj = obj_dir / f"ti_{idx:02d}_{src.stem}.o"
        objs.append(obj)
        cmds.append([
            str(cc), "-O2", "-fPIC",
            "-DTERMINFO_COMPILE", "-DTERMINFO_DB", "-DTERMINFO_COMPAT",
            "-include", str(rv_compat_h),
            f"-I{obj_dir}", f"-I{ti_src}", f"-I{rv_inc}",
            "-c", str(src), "-o", str(obj),
        ])
    _compile_parallel(cmds, jobs)

    libti = rootfs / "lib" / "libterminfo.so.2"
    _run([str(cc), "-shared", "-Wl,-soname,libterminfo.so.2", *[str(o) for o in objs], "-o", str(libti)])
    for alias in ("libterminfo.so", "libtermcap.so.0", "libtermcap.so"):
        lp = rootfs / "lib" / alias
        if lp.exists() or lp.is_symlink():
            lp.unlink()
        os.symlink("libterminfo.so.2", lp)
    return libti, cdb_path, obj_dir


def _build_libcurses(
    cc: Path,
    nb_src: Path,
    rv_inc: Path,
    rv_compat_h: Path,
    obj_dir: Path,
    rootfs: Path,
    jobs: int,
) -> Path:
    obj_dir.mkdir(parents=True, exist_ok=True)
    cur_src = nb_src / "lib" / "libcurses"
    ti_src = nb_src / "lib" / "libterminfo"
    fileio_h = subprocess.run(
        ["awk", "-f", str(cur_src / "genfileioh.awk"), str(cur_src / "shlib_version")],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=True,
    ).stdout
    (obj_dir / "fileio.h").write_text(fileio_h, encoding="utf-8")

    objs: list[Path] = []
    cmds: list[list[str]] = []
    for fname in LIBCURSES_SOURCES:
        obj = obj_dir / (fname[:-2] + ".o")
        objs.append(obj)
        cmds.append([
            str(cc), "-O2", "-fPIC", "-DHAVE_WCHAR",
            "-include", str(rv_compat_h),
            f"-I{obj_dir}", f"-I{cur_src}", f"-I{ti_src}", f"-I{rv_inc}",
            "-c", str(cur_src / fname), "-o", str(obj),
        ])
    _compile_parallel(cmds, jobs)

    libcur = rootfs / "lib" / "libcurses.so.9"
    _run([
        str(cc), "-shared", "-Wl,-soname,libcurses.so.9",
        *[str(o) for o in objs],
        f"-L{rootfs / 'lib'}", "-lterminfo", "-Wl,-rpath,/lib",
        "-o", str(libcur),
    ])
    lp = rootfs / "lib" / "libcurses.so"
    if lp.exists() or lp.is_symlink():
        lp.unlink()
    os.symlink("libcurses.so.9", lp)
    return libcur


def _build_libbz2(cc: Path, nb_src: Path, obj_dir: Path, rootfs: Path, jobs: int) -> Path:
    obj_dir.mkdir(parents=True, exist_ok=True)
    bz_dist = nb_src / "external" / "bsd" / "bzip2" / "dist"
    objs: list[Path] = []
    cmds: list[list[str]] = []
    for fname in LIBBZ2_SOURCES:
        obj = obj_dir / (fname[:-2] + ".o")
        objs.append(obj)
        cmds.append([
            str(cc), "-O2", "-fPIC", "-include", "sys/cdefs.h",
            "-c", str(bz_dist / fname), "-o", str(obj),
        ])
    _compile_parallel(cmds, jobs)

    libbz2 = rootfs / "lib" / "libbz2.so.1"
    _run([str(cc), "-shared", "-Wl,-soname,libbz2.so.1", *[str(o) for o in objs], "-o", str(libbz2)])
    lp = rootfs / "lib" / "libbz2.so"
    if lp.exists() or lp.is_symlink():
        lp.unlink()
    os.symlink("libbz2.so.1", lp)
    return libbz2


def _build_db1_objs(
    cc: Path,
    nb_src: Path,
    rv_inc: Path,
    rv_compat_h: Path,
    obj_dir: Path,
    jobs: int,
) -> list[Path]:
    obj_dir.mkdir(parents=True, exist_ok=True)
    db_root = nb_src / "lib" / "libc" / "db"
    objs: list[Path] = []
    cmds: list[list[str]] = []
    for idx, rel in enumerate(NETBSD_DB1_SOURCES):
        src = nb_src / rel
        obj = obj_dir / f"db_{idx:02d}_{src.stem}.o"
        objs.append(obj)
        cmds.append([
            str(cc), "-O2", "-D__DBINTERFACE_PRIVATE",
            "-include", str(rv_compat_h),
            f"-I{db_root / 'btree'}", f"-I{db_root / 'recno'}", f"-I{db_root / 'hash'}", f"-I{rv_inc}",
            "-c", str(src), "-o", str(obj),
        ])
    _compile_parallel(cmds, jobs)
    return objs


def _build_nvi(
    cc: Path,
    nb_src: Path,
    rv_inc: Path,
    rv_compat_h: Path,
    db_objs: list[Path],
    obj_dir: Path,
    rootfs: Path,
    jobs: int,
) -> Path:
    obj_dir.mkdir(parents=True, exist_ok=True)
    nvi_dist = nb_src / "external" / "bsd" / "nvi" / "dist"
    nvi_mk = nb_src / "external" / "bsd" / "nvi" / "usr.bin" / "nvi"

    opts_h = subprocess.run(
        ["awk", "-f", str(nvi_dist / "common" / "options.awk"), str(nvi_dist / "common" / "options.c")],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=True,
    ).stdout
    (obj_dir / "options_def.h").write_text(opts_h, encoding="utf-8")

    ex_h = subprocess.run(
        ["awk", "-f", str(nvi_dist / "ex" / "ex.awk"), str(nvi_dist / "ex" / "ex_cmd.c")],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=True,
    ).stdout
    (obj_dir / "ex_def.h").write_text(ex_h, encoding="utf-8")

    vipc_awk = next(nvi_dist.rglob("vipc.awk"))
    ipc1 = subprocess.run(
        ["awk", "-f", str(nvi_dist / "ipc" / "ipc.awk"), str(nvi_dist / "ipc" / "ipc_cmd.c")],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=True,
    ).stdout
    ipc2 = subprocess.run(
        ["awk", "-f", str(vipc_awk), str(nvi_dist / "ip" / "ip_read.c")],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=True,
    ).stdout
    (obj_dir / "ipc_def.h").write_text(ipc1 + ipc2, encoding="utf-8")

    all_nvi_names = (*NVI_SOURCES, *NVI_NOTUSED_SOURCES)
    for sub in ("cl", "common", "ex", "ip", "ipc", "vi"):
        pub_lines: list[str] = []
        sub_dir = nvi_dist / sub
        for name in all_nvi_names:
            cand = sub_dir / name
            if cand.is_file():
                for line in cand.read_text(encoding="utf-8", errors="replace").splitlines():
                    if line.startswith(" * PUBLIC: "):
                        pub_lines.append(line[len(" * PUBLIC: "):])
        (obj_dir / f"{sub}_extern.h").write_text("\n".join(pub_lines) + "\n", encoding="utf-8")

    nvi_ver = "1.81.6"
    mk_inc = nb_src / "external" / "bsd" / "nvi" / "Makefile.inc"
    if mk_inc.is_file():
        for line in mk_inc.read_text(encoding="utf-8").splitlines():
            if line.startswith("VERSION="):
                nvi_ver = line.split("=", 1)[1].strip()
                break
    (obj_dir / "version.h").write_text(f'#define VI_VERSION "({nvi_ver})"\n', encoding="utf-8")

    objs: list[Path] = []
    cmds: list[list[str]] = []
    for idx, name in enumerate(NVI_SOURCES):
        src: Path | None = None
        for sub in ("vi", "ex", "cl", "common", "ipc", "ip", "regex"):
            cand = nvi_dist / sub / name
            if cand.is_file():
                src = cand
                break
        if src is None:
            raise FileNotFoundError(f"missing NetBSD nvi source: {name}")
        obj = obj_dir / f"nvi_{idx:03d}_{src.stem}.o"
        objs.append(obj)
        cmds.append([
            str(cc), "-O2",
            "-DUSE_WIDECHAR", "-DUSE_BUNDLED_DB", "-D__REGEX_PRIVATE",
            "-DGTAGS", "-DIMCTRL", "-DHAVE_OPENPTY", "-DHAVE_UTIL_H",
            "-DHAVE_SIGTIMEDWAIT", "-DHAVE_MVWCHGAT",
            "-Wno-format-nonliteral", "-Wno-unsequenced",
            "-Wno-string-compare", "-Wno-deprecated-non-prototype",
            "-include", str(rv_compat_h),
            f"-I{obj_dir}", f"-I{nvi_mk}", f"-I{nvi_dist / 'include'}", f"-I{nvi_dist / 'regex'}",
            f"-I{nb_src / 'lib' / 'libcurses'}", f"-I{nb_src / 'lib' / 'libterminfo'}", f"-I{rv_inc}",
            "-c", str(src), "-o", str(obj),
        ])
    _compile_parallel(cmds, jobs)

    vi_bin = rootfs / "usr" / "bin" / "vi"
    _run([
        str(cc), *[str(o) for o in objs], *[str(o) for o in db_objs],
        f"-L{rootfs / 'lib'}", "-lcurses", "-lterminfo", "-Wl,-rpath,/lib",
        "-o", str(vi_bin),
    ])
    return vi_bin


def _build_netbsd_usrbin(
    cc: Path,
    nb_src: Path,
    zlib_src: Path,
    rv_inc: Path,
    rv_compat_h: Path,
    db_objs: list[Path],
    byacc_bin: Path,
    flex_bin: Path,
    flex_skel_dir: Path,
    flex_ver: str,
    ti_gen_dir: Path,
    obj_dir: Path,
    rootfs: Path,
    jobs: int,
) -> list[Path]:
    obj_dir.mkdir(parents=True, exist_ok=True)
    lib_dir = rootfs / "lib"
    usr_bin = rootfs / "usr" / "bin"
    usr_bin.mkdir(parents=True, exist_ok=True)

    # Generate parser/scanner sources for bc and m4 via host byacc + host flex.
    bc_gen = obj_dir / "bc_gen"
    bc_gen.mkdir(exist_ok=True)
    bc_dist = nb_src / "external" / "bsd" / "bc" / "dist"
    _run([str(byacc_bin), "-d", "-o", str(bc_gen / "bc.c"), str(bc_dist / "bc.y")])
    _run([str(flex_bin), "-I8", "-o", str(bc_gen / "scan.c"), str(bc_dist / "scan.l")])

    m4_gen = obj_dir / "m4_gen"
    m4_gen.mkdir(exist_ok=True)
    m4_dir = nb_src / "usr.bin" / "m4"
    _run([str(byacc_bin), "-d", "-o", str(m4_gen / "parser.c"), str(m4_dir / "parser.y")])
    _run([str(flex_bin), "-o", str(m4_gen / "tokenizer.c"), str(m4_dir / "tokenizer.l")])
    (m4_gen / "setlocale_local.h").write_text(
        "#define _current_locale() NULL\n"
        "#define strtoimax_l(a,b,c,l) strtoimax((a),(b),(c))\n",
        encoding="ascii",
    )
    (m4_gen / "m4_strtoi.h").write_text(
        "#include <inttypes.h>\n"
        "intmax_t strtoi(const char *restrict, char **restrict, int, intmax_t, intmax_t, int *);\n",
        encoding="ascii",
    )
    yywrap_c = obj_dir / "yywrap.c"
    yywrap_c.write_text("int yywrap(void);\nint yywrap(void) { return 1; }\n", encoding="ascii")

    subs = {
        "NB_SRC": str(nb_src),
        "LIB_DIR": str(lib_dir),
    }

    compile_cmds: list[list[str]] = []
    link_specs: list[tuple[Path, list[Path], list[str]]] = []

    def add_prog(
        name: str,
        srcs: list[Path],
        cflags: list[str],
        ldflags: list[str],
        extra_objs: list[Path] | None = None,
    ) -> None:
        p_objs: list[Path] = []
        for idx, src in enumerate(srcs):
            obj = obj_dir / f"{name}_{idx:02d}_{src.stem}.o"
            p_objs.append(obj)
            compile_cmds.append([str(cc), "-O2", *cflags, "-c", str(src), "-o", str(obj)])
        if extra_objs:
            p_objs.extend(extra_objs)
        link_specs.append((usr_bin / name, p_objs, ldflags))

    # 1. Target tic (shares terminfo hash.c via -lterminfo + NetBSD cdbw).
    add_prog(
        "tic",
        [
            nb_src / "usr.bin" / "tic" / "tic.c",
            nb_src / "lib" / "libc" / "cdb" / "cdbw.c",
            nb_src / "common" / "lib" / "libc" / "stdlib" / "mi_vector_hash.c",
        ],
        [
            "-DTERMINFO_COMPILE", "-DTERMINFO_DB", "-DTERMINFO_COMPAT",
            "-Dhdestroy1(f,d)=hdestroy()",
            "-include", str(rv_compat_h),
            f"-I{ti_gen_dir}", f"-I{nb_src / 'lib' / 'libterminfo'}", f"-I{rv_inc}",
        ],
        [f"-L{lib_dir}", "-lterminfo", "-Wl,-rpath,/lib"],
    )

    # 2. Target byacc (/usr/bin/yacc).
    byacc_dist = nb_src / "external" / "bsd" / "byacc" / "dist"
    add_prog(
        "yacc",
        [byacc_dist / s for s in BYACC_HOST_SOURCES],
        [
            "-DHAVE_CONFIG_H", "-include", "sys/cdefs.h",
            f"-I{nb_src / 'external' / 'bsd' / 'byacc' / 'include'}", f"-I{byacc_dist}",
        ],
        [],
    )

    # 3. Target flex (/usr/bin/flex, symlink lex).
    flex_dist = nb_src / "external" / "bsd" / "flex" / "dist" / "src"
    flex_inc = nb_src / "external" / "bsd" / "flex" / "include"
    add_prog(
        "flex",
        [
            flex_skel_dir / "skel.c",
            flex_dist / "initparse.c",
            flex_dist / "initscan.c",
            *(flex_dist / s for s in FLEX_CORE_SOURCES),
        ],
        [
            "-DHAVE_CONFIG_H", f'-DVERSION="{flex_ver}"', '-DM4="/usr/bin/m4"',
            "-include", str(rv_compat_h),
            f"-I{flex_skel_dir}", f"-I{flex_inc}", f"-I{flex_dist}", f"-I{rv_inc}",
        ],
        ["-lm"],
    )

    # 4. Target bc (/usr/bin/bc).
    add_prog(
        "bc",
        [
            bc_gen / "bc.c",
            bc_gen / "scan.c",
            *(bc_dist / s for s in (
                "global.c", "load.c", "util.c", "execute.c",
                "main.c", "number.c", "storage.c", "warranty.c",
            )),
        ],
        [
            "-funsigned-char", "-D_POSIX_SOURCE",
            "-include", str(rv_compat_h),
            f"-I{bc_gen}", f"-I{bc_dist}",
            f"-I{nb_src / 'lib' / 'libedit'}", f"-I{nb_src / 'lib' / 'libterminfo'}", f"-I{rv_inc}",
        ],
        [f"-L{lib_dir}", "-ledit", "-lterminfo", "-Wl,-rpath,/lib"],
    )

    # 5. Target m4 (/usr/bin/m4).
    m4_lib = m4_dir / "lib"
    add_prog(
        "m4",
        [
            m4_gen / "parser.c",
            m4_gen / "tokenizer.c",
            *(m4_dir / s for s in ("eval.c", "expr.c", "look.c", "main.c", "misc.c", "gnum4.c", "trace.c")),
            *sorted(m4_lib.glob("ohash_*.c")),
            nb_src / "common" / "lib" / "libc" / "stdlib" / "strtoi.c",
            yywrap_c,
        ],
        [
            "-DEXTENDED",
            "-include", str(rv_compat_h),
            "-include", str(m4_gen / "m4_strtoi.h"),
            f"-I{m4_gen}", f"-I{m4_dir}", f"-I{m4_lib}",
            f"-I{nb_src / 'common' / 'lib' / 'libc' / 'stdlib'}", f"-I{rv_inc}",
        ],
        [],
    )

    # 6. Target mandoc (/usr/bin/mandoc, symlinks man/apropos/whatis/makewhatis).
    md_dist = nb_src / "external" / "bsd" / "mdocml" / "dist"
    md_inc = nb_src / "external" / "bsd" / "mdocml" / "include"
    add_prog(
        "mandoc",
        [md_dist / s for s in MANDOC_SOURCES],
        [
            "-DUSE_WCHAR",
            "-include", str(rv_compat_h),
            f"-I{md_inc}", f"-I{md_dist}", f"-I{zlib_src}", f"-I{rv_inc}",
        ],
        [f"-L{lib_dir}", "-lz", "-Wl,-rpath,/lib"],
    )

    # 7. Target tsort (shares NetBSD DB1 objects with nvi).
    add_prog(
        "tsort",
        [nb_src / "usr.bin" / "tsort" / "tsort.c"],
        ["-include", str(rv_compat_h), f"-I{rv_inc}"],
        [],
        extra_objs=db_objs,
    )

    # 8. Small /usr/bin utilities.
    for name, rel_files, extra_cflags, extra_ldflags in NETBSD_USRBIN_SMALL:
        cflags = ["-include", str(rv_compat_h), f"-I{rv_inc}", *(f.format(**subs) for f in extra_cflags)]
        ldflags = [f.format(**subs) for f in extra_ldflags]
        add_prog(name, [nb_src / rel for rel in rel_files], cflags, ldflags)

    _compile_parallel(compile_cmds, jobs)
    link_cmds = [
        [str(cc), *[str(o) for o in objs], *ldflags, "-o", str(out_bin)]
        for out_bin, objs, ldflags in link_specs
    ]
    _compile_parallel(link_cmds, jobs)

    # Install unmodified NetBSD clear.sh as /usr/bin/clear.
    clear_dst = usr_bin / "clear"
    shutil.copy2(nb_src / "usr.bin" / "tput" / "clear.sh", clear_dst)
    os.chmod(clear_dst, 0o755)

    # Install unmodified NetBSD man pages under /usr/share/man/man1/.
    man1_dir = rootfs / "usr" / "share" / "man" / "man1"
    man1_dir.mkdir(parents=True, exist_ok=True)
    for dst_name, rel_src in NETBSD_MAN1_PAGES:
        dst_man = man1_dir / dst_name
        shutil.copy2(nb_src / rel_src, dst_man)
        os.chmod(dst_man, 0o644)

    return [out_bin for out_bin, _, _ in link_specs]


def _build_netbsd_coreutils(
    cc: Path,
    nb_src: Path,
    zlib_src: Path,
    byacc_bin: Path,
    obj_dir: Path,
    rootfs: Path,
    jobs: int,
) -> list[Path]:
    obj_dir.mkdir(parents=True, exist_ok=True)
    nawk_inc = obj_dir / "nawk_inc"
    nawk_inc.mkdir(exist_ok=True)
    shutil.copy2(nb_src / "external" / "historical" / "nawk" / "dist" / "ytab.h", nawk_inc / "awkgram.h")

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
        rootfs / "lib" / "libterminfo.so.2",
        rootfs / "lib" / "libcurses.so.9",
        rootfs / "lib" / "libbz2.so.1",
        rootfs / "usr" / "share" / "misc" / "terminfo.cdb",
        rootfs / "bin" / "sh",
        rootfs / "bin" / "bmake",
        rootfs / "bin" / "true",
        rootfs / "bin" / "false",
        *(rootfs / "bin" / name for name, _, _, _ in NETBSD_COREUTILS),
        *(rootfs / "bin" / alias for alias, _ in NETBSD_BIN_SYMLINKS),
        *(rootfs / "usr" / "bin" / name for name in NETBSD_USRBIN_REQUIRED),
        *(rootfs / "usr" / "bin" / alias for alias, _ in NETBSD_USRBIN_SYMLINKS),
        *(rootfs / "usr" / "share" / "man" / "man1" / name for name, _ in NETBSD_MAN1_PAGES),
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
    (rootfs / "usr" / "share" / "misc").mkdir(parents=True, exist_ok=True)
    (rootfs / "usr" / "share" / "man" / "man1").mkdir(parents=True, exist_ok=True)

    zlib_src = fetch_upstream.ensure_package(repo_root, manifest, "zlib", cache_dir, src_root)
    bmake_src = fetch_upstream.ensure_package(repo_root, manifest, "bmake", cache_dir, src_root)
    nb_src = fetch_upstream.ensure_package(repo_root, manifest, "netbsd", cache_dir, src_root)

    with tempfile.TemporaryDirectory(prefix="micros-nb-build-") as tmp_obj:
        obj_root = Path(tmp_obj)
        host_inc, host_compat_h, rv_inc, rv_compat_h = _prepare_build_compat(nb_src, obj_root)
        libz = _build_libz(cc, zlib_src, obj_root / "zlib", rootfs, jobs)
        libti, _cdb, ti_gen_dir = _build_libterminfo(
            cc, nb_src, host_inc, host_compat_h, rv_inc, rv_compat_h,
            obj_root / "libterminfo", rootfs, jobs,
        )
        libcur = _build_libcurses(cc, nb_src, rv_inc, rv_compat_h, obj_root / "libcurses", rootfs, jobs)
        libbz2 = _build_libbz2(cc, nb_src, obj_root / "libbz2", rootfs, jobs)
        libedit = _build_libedit(cc, nb_src, obj_root / "libedit", rootfs, jobs)
        bmake_bin = _build_bmake(cc, bmake_src, obj_root / "bmake", rootfs, jobs)
        sh_bin = _build_netbsd_sh(cc, nb_src, obj_root / "sh", rootfs, jobs)
        byacc_bin = _build_host_byacc(nb_src, obj_root / "host_byacc")
        flex_bin, flex_skel_dir, flex_ver = _build_host_flex(
            nb_src, host_inc, host_compat_h, obj_root / "host_flex",
        )
        util_bins = _build_netbsd_coreutils(
            cc, nb_src, zlib_src, byacc_bin, obj_root / "coreutils", rootfs, jobs,
        )
        db_objs = _build_db1_objs(cc, nb_src, rv_inc, rv_compat_h, obj_root / "db1", jobs)
        vi_bin = _build_nvi(cc, nb_src, rv_inc, rv_compat_h, db_objs, obj_root / "nvi", rootfs, jobs)
        usrbin_bins = _build_netbsd_usrbin(
            cc, nb_src, zlib_src, rv_inc, rv_compat_h, db_objs,
            byacc_bin, flex_bin, flex_skel_dir, flex_ver, ti_gen_dir,
            obj_root / "usrbin", rootfs, jobs,
        )

    for shlib in (libz, libti, libcur, libbz2, libedit):
        build_upstream_pkgs._verify_rv64_softfloat_elf(shlib, expect_pie=False)
        os.chmod(shlib, 0o755)
    for exe in (bmake_bin, sh_bin, *util_bins, vi_bin, *usrbin_bins):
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
    for alias, target in NETBSD_USRBIN_SYMLINKS:
        lp = rootfs / "usr" / "bin" / alias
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

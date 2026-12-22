#!/usr/bin/env -S python3.15 -E -S -B
"""Two-boot 4-hart QEMU verification of the standalone micros + unmodified NetBSD 10 ext2 OS (M22.2)."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import build_netbsd_os_image
from tools import build_netbsd_userland
from tools import build_upstream_pkgs
from tools import fetch_upstream
from tools import qemu_smoke_cli
from tools.run_qemu_blk_reboot import build_smoke_argv
from tools.run_qemu_ext2_root import PASS, verify_host_ext2


CURSES_PTY_PROBE_C = r"""
#include <curses.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <util.h>

static int set_nonblock(int fd)
{
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0) {
        return -1;
    }
    return fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static int write_all(int fd, const char *buf, size_t len)
{
    size_t off = 0U;
    while (off < len) {
        ssize_t n = write(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN) {
                struct pollfd pfd = { .fd = fd, .events = POLLOUT };
                (void)poll(&pfd, 1, 100);
                continue;
            }
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int drain_until(int mfd, char *buf, size_t cap, size_t *len_io, const char *needle, int max_ms)
{
    int elapsed = 0;
    while (elapsed < max_ms) {
        if (needle != NULL && *len_io > 0U && memmem(buf, *len_io, needle, strlen(needle)) != NULL) {
            return 1;
        }
        struct pollfd pfd = { .fd = mfd, .events = POLLIN };
        int pr = poll(&pfd, 1, 50);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (pr == 0) {
            elapsed += 50;
            continue;
        }
        if ((pfd.revents & POLLIN) != 0) {
            char tmp[256];
            ssize_t n = read(mfd, tmp, sizeof(tmp));
            if (n > 0) {
                size_t avail = cap - 1U - *len_io;
                size_t take = (size_t)n < avail ? (size_t)n : avail;
                if (take > 0U) {
                    memcpy(buf + *len_io, tmp, take);
                    *len_io += take;
                    buf[*len_io] = '\0';
                }
                continue;
            }
            if (n == 0) {
                return 0;
            }
            if (errno != EAGAIN && errno != EINTR) {
                return 0;
            }
        }
        if ((pfd.revents & (POLLHUP | POLLERR)) != 0) {
            return 0;
        }
    }
    return (needle != NULL && *len_io > 0U && memmem(buf, *len_io, needle, strlen(needle)) != NULL) ? 1 : 0;
}

static int test_libcurses_pty(void)
{
    struct winsize ws = { .ws_row = 24, .ws_col = 80, .ws_xpixel = 0, .ws_ypixel = 0 };
    int mfd = -1;
    int sfd = -1;
    pid_t pid;
    char out[4096];
    size_t out_len = 0U;
    int st = 0;

    if (openpty(&mfd, &sfd, NULL, NULL, &ws) != 0) {
        fprintf(stderr, "openpty curses failed: %d\n", errno);
        return 1;
    }
    pid = fork();
    if (pid < 0) {
        return 2;
    }
    if (pid == 0) {
        WINDOW *w;
        (void)close(mfd);
        (void)setsid();
        (void)ioctl(sfd, TIOCSCTTY, 0);
        (void)dup2(sfd, 0);
        (void)dup2(sfd, 1);
        (void)dup2(sfd, 2);
        if (sfd > 2) {
            (void)close(sfd);
        }
        (void)setenv("TERM", "vt100", 1);
        if (initscr() == NULL) {
            _exit(10);
        }
        (void)cbreak();
        (void)noecho();
        w = newwin(5, 30, 2, 4);
        if (w == NULL) {
            (void)endwin();
            _exit(11);
        }
        (void)box(w, 0, 0);
        (void)mvwprintw(w, 2, 3, "MICROS_CURSES_OK");
        (void)wrefresh(w);
        (void)delwin(w);
        (void)endwin();
        _exit(0);
    }
    (void)close(sfd);
    (void)set_nonblock(mfd);
    out[0] = '\0';
    (void)drain_until(mfd, out, sizeof(out), &out_len, NULL, 20000);
    pid_t w = waitpid(pid, &st, WNOHANG);
    if (w == 0) {
        (void)drain_until(mfd, out, sizeof(out), &out_len, NULL, 10000);
        w = waitpid(pid, &st, WNOHANG);
    }
    (void)close(mfd);
    if (w == 0) {
        (void)kill(pid, SIGKILL);
    }
    while (w != pid) {
        w = waitpid(pid, &st, 0);
        if (w < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
    if (w != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        fprintf(stderr, "curses child failed w=%ld st=0x%x out_len=%zu\n", (long)w, st, out_len);
        return 3;
    }
    if (memmem(out, out_len, "\033[", 2U) == NULL
        || memmem(out, out_len, "MICROS_CURSES_OK", 16U) == NULL) {
        fprintf(stderr, "curses PTY output missing VT100/text (len=%zu)\n", out_len);
        return 4;
    }
    return 0;
}

static int test_nvi_pty(const char *path)
{
    struct winsize ws = { .ws_row = 24, .ws_col = 80, .ws_xpixel = 0, .ws_ypixel = 0 };
    int mfd = -1;
    int sfd = -1;
    pid_t pid;
    char out[8192];
    size_t out_len = 0U;
    int st = 0;
    FILE *fp;
    char file_buf[128];
    size_t nread;

    (void)unlink(path);
    if (openpty(&mfd, &sfd, NULL, NULL, &ws) != 0) {
        fprintf(stderr, "openpty nvi failed: %d\n", errno);
        return 11;
    }
    pid = fork();
    if (pid < 0) {
        return 12;
    }
    if (pid == 0) {
        char *av[3];
        (void)close(mfd);
        (void)setsid();
        (void)ioctl(sfd, TIOCSCTTY, 0);
        (void)dup2(sfd, 0);
        (void)dup2(sfd, 1);
        (void)dup2(sfd, 2);
        if (sfd > 2) {
            (void)close(sfd);
        }
        (void)setenv("TERM", "vt100", 1);
        (void)setenv("HOME", "/tmp", 1);
        (void)unsetenv("EXINIT");
        av[0] = (char *)"/usr/bin/vi";
        av[1] = (char *)(uintptr_t)path;
        av[2] = NULL;
        (void)execv("/usr/bin/vi", av);
        _exit(127);
    }
    (void)close(sfd);
    (void)set_nonblock(mfd);
    out[0] = '\0';

    /* Wait for vi initial VT100 screen draw. */
    if (drain_until(mfd, out, sizeof(out), &out_len, "\033[", 8000) <= 0) {
        fprintf(stderr, "nvi initial screen timeout (len=%zu)\n", out_len);
        (void)kill(pid, SIGKILL);
        (void)waitpid(pid, &st, 0);
        (void)close(mfd);
        return 13;
    }
    /* Enter insert mode and type two lines. */
    if (write_all(mfd, "iHELLO_NVI_PTY\rSECOND_LINE", 26U) != 0) {
        (void)kill(pid, SIGKILL);
        (void)waitpid(pid, &st, 0);
        (void)close(mfd);
        return 14;
    }
    if (drain_until(mfd, out, sizeof(out), &out_len, "SECOND_LINE", 8000) <= 0) {
        fprintf(stderr, "nvi insert echo timeout (len=%zu)\n", out_len);
        (void)kill(pid, SIGKILL);
        (void)waitpid(pid, &st, 0);
        (void)close(mfd);
        return 15;
    }
    /* Leave insert mode and save + quit. */
    if (write_all(mfd, "\033:wq\r", 5U) != 0) {
        (void)kill(pid, SIGKILL);
        (void)waitpid(pid, &st, 0);
        (void)close(mfd);
        return 16;
    }
    (void)drain_until(mfd, out, sizeof(out), &out_len, NULL, 8000);
    (void)close(mfd);
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        fprintf(stderr, "nvi exit failed st=0x%x\n", st);
        return 17;
    }
    fp = fopen(path, "r");
    if (fp == NULL) {
        fprintf(stderr, "nvi did not create %s\n", path);
        return 18;
    }
    nread = fread(file_buf, 1U, sizeof(file_buf) - 1U, fp);
    (void)fclose(fp);
    file_buf[nread] = '\0';
    if (strcmp(file_buf, "HELLO_NVI_PTY\nSECOND_LINE\n") != 0) {
        fprintf(stderr, "nvi unexpected file content: [%s]\n", file_buf);
        return 19;
    }
    return 0;
}

int main(void)
{
    int rc = test_libcurses_pty();
    if (rc != 0) {
        return rc;
    }
    rc = test_nvi_pty("/persist/vi_pty.txt");
    if (rc != 0) {
        return rc;
    }
    puts("CURSES_AND_NVI_PTY_OK");
    return 0;
}
"""


def _compile_curses_pty_probe(
    repo_root: Path,
    sysroot: Path,
    nb_rootfs: Path,
    nb_src: Path,
    out_dir: Path,
) -> Path:
    cc = sysroot / "bin" / "micros-rv64-cc"
    src = out_dir / "curses_pty_probe.c"
    probe = out_dir / "curses_pty_probe"
    src.write_text(CURSES_PTY_PROBE_C, encoding="ascii")
    subprocess.run(
        [
            str(cc),
            "-O2",
            "-D__va_list=va_list",
            "-include", "stdarg.h",
            f"-I{nb_src / 'lib' / 'libcurses'}",
            f"-I{nb_src / 'lib' / 'libterminfo'}",
            str(src),
            f"-L{nb_rootfs / 'lib'}",
            "-lcurses",
            "-lterminfo",
            "-Wl,-rpath,/lib",
            "-o",
            str(probe),
        ],
        check=True,
    )
    build_upstream_pkgs._verify_rv64_softfloat_elf(probe, expect_pie=True)
    os.chmod(probe, 0o755)
    return probe


DEMO_MAKEFILE = """\
# Unmodified NetBSD bmake + NetBSD 10 sh + NetBSD 10 coreutils pipeline test
OUT = /persist/nb_build/report.txt
RAW = /persist/nb_build/raw.txt
CLEAN = /persist/nb_build/clean.txt

all: $(OUT)

$(RAW):
\tmkdir -m 0755 -p /persist/nb_build
\tprintf 'zeta:10\\nalpha:20\\nalpha:20\\nbeta:30\\n' > $(RAW)

$(CLEAN): $(RAW)
\tcat $(RAW) | sed 's/:/=/g' | tr 'a-z' 'A-Z' | uniq > $(CLEAN)

$(OUT): $(CLEAN)
\tcut -d= -f1 $(CLEAN) | head -n 3 | tee /persist/nb_build/copy.txt > $(OUT)
\tcmp $(OUT) /persist/nb_build/copy.txt
\techo BMAKE_ARCH=$(MACHINE)/$(MACHINE_ARCH)
\techo BMAKE_TARGET_BUILT
"""


def _run_boot(
    args: argparse.Namespace,
    disk: Path,
    extra_disk: Path,
    share_dir: Path,
    commands: tuple[tuple[str, tuple[str, ...]], ...],
) -> int:
    argv_run = build_smoke_argv(args, disk, PASS)
    argv_run.extend((
        "--memory", "256M",
        "--smp", "4",
        "--virtio-blk-extra", str(extra_disk),
        "--virtio-net", "peer",
        "--virtio-rng",
        "--virtio-9p", f"hostshare:{share_dir}",
        "--report-transcript",
        "--exact-transcript-line", "MICROS_INIT_TEST_READY pid=1",
    ))
    for command, lines in commands:
        if len(command.encode("ascii")) > 254:
            raise ValueError(f"command exceeds 254-byte canonical TTY limit: {len(command)}")
        argv_run.extend((
            "--serial-input-step-trigger", "# ",
            "--serial-input-step-hex", (command + "\r").encode("ascii").hex(),
            "--exact-transcript-line", "# " + command,
        ))
        for line in lines:
            argv_run.append(f"--exact-transcript-line={line}")
    return qemu_smoke_cli.main(argv_run)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"))
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--sysroot", required=True, type=Path)
    parser.add_argument("--ports-work-dir", required=True, type=Path)
    parser.add_argument("--timeout", type=int, default=450)
    parser.add_argument("--marker", action="append", default=[])
    args = parser.parse_args(argv)

    repo_root = Path(__file__).resolve().parent.parent
    work_dir = args.ports_work_dir.resolve()
    cache_override = os.environ.get("MICROS_UPSTREAM_CACHE")
    cache_dir = Path(cache_override).resolve() if cache_override else (work_dir / "cache")

    with tempfile.TemporaryDirectory(prefix="micros-netbsd-userland-") as tmp:
        root_tmp = Path(tmp)
        disk = root_tmp / "ext2-root.img"
        extra_disk = root_tmp / "extra.img"
        extra_disk.write_bytes(b"\x00" * (1024 * 1024))
        share_dir = root_tmp / "share"
        share_dir.mkdir()
        demo_mk = root_tmp / "Makefile"
        demo_mk.write_text(DEMO_MAKEFILE, encoding="ascii")

        jobs = max(1, min(4, os.cpu_count() or 2))
        nb_rootfs = build_netbsd_userland.build_all(
            repo_root=repo_root,
            sysroot=args.sysroot.resolve(),
            work_dir=work_dir,
            cache_dir=cache_dir,
            jobs=jobs,
        )
        nb_src = fetch_upstream.ensure_package(
            repo_root, repo_root / "ports" / "upstream.json", "netbsd", cache_dir, work_dir / "src",
        )
        curses_probe = _compile_curses_pty_probe(
            repo_root, args.sysroot.resolve(), nb_rootfs, nb_src, root_tmp,
        )

        # Build standalone 64 MiB native ext2 root image directly from scratch (no mfs-root.seed.img).
        build_netbsd_os_image.build_netbsd_os_image(
            repo_root=repo_root,
            sysroot=args.sysroot.resolve(),
            app_dir=args.build_dir.resolve() / "applications",
            work_dir=work_dir,
            output=disk,
            cache_dir=cache_dir,
            size_mb=64,
            inode_count=8192,
            jobs=jobs,
            prebuilt_netbsd_rootfs=nb_rootfs,
            extra_files=(
                ("/usr/share/nbtest/Makefile", demo_mk, 0o644),
                ("/usr/libexec/nbtest/curses_pty_probe", curses_probe, 0o755),
            ),
        )

        boot1_cmds = (
            (
                "grep -q '^hostname=micros$' /var/run/rc.booted && mount | grep -q ' on / type ext2 ' && mount | grep -q ' on /run type tmpfs ' && ! test -e /bin/putils && ! test -e /bin/xutils && ! test -e /bin/butils && echo NB_STANDALONE_OK",
                ("NB_STANDALONE_OK",),
            ),
            (
                "ps -e | grep -q '\\[vfs\\]' && free -k | grep -q 'Mem:' && ifconfig | grep -q 'eth0' && readelf -d /bin/mount | grep -q 'libc.so' && echo NB_OS_TOOLS_OK",
                ("NB_OS_TOOLS_OK",),
            ),
            (
                "readelf -d /bin/sh | grep -q libedit.so.0 && readelf -d /bin/gzip | grep -q libz.so.1 && set -o emacs && fc -l >/dev/null && set +o emacs && echo NB_LIBEDIT_OK",
                ("NB_LIBEDIT_OK",),
            ),
            (
                "cd /tmp && pwd && basename /usr/share/nbtest/Makefile && dirname /usr/share/nbtest/Makefile",
                (
                    "/tmp",
                    "Makefile",
                    "/usr/share/nbtest",
                ),
            ),
            (
                "uname -s && uname -m && uname -p && hostname && id -un && logname && env NB_K=42 printenv NB_K && sleep 0.05 && /bin/true && ! /bin/false && echo NB_SYS_OK",
                (
                    "micros",
                    "riscv64",
                    "riscv64",
                    "micros",
                    "root",
                    "root",
                    "42",
                    "NB_SYS_OK",
                ),
            ),
            (
                "umask 0022 && mkdir -m =rx /tmp/nbd && ls -ld /tmp/nbd | cut -d' ' -f1 && ln -s /tmp/nbd /tmp/nbl && readlink /tmp/nbl && realpath /tmp/nbl && rm -f /tmp/nbl && rmdir /tmp/nbd && echo NB_FS_OK",
                (
                    "dr-xr-xr-x",
                    "/tmp/nbd",
                    "/tmp/nbd",
                    "NB_FS_OK",
                ),
            ),
            (
                "f=$(mktemp /tmp/nbt.XXXXXX) && chmod 0640 \"$f\" && chown 0:0 \"$f\" && chgrp 0 \"$f\" && ls -l \"$f\" | cut -d' ' -f1 && mkfifo /tmp/nbfifo && test -p /tmp/nbfifo && rm -f \"$f\" /tmp/nbfifo && echo NB_PERM_OK",
                (
                    "-rw-r-----",
                    "NB_PERM_OK",
                ),
            ),
            (
                "mkdir /tmp/cp1 && printf 'hello cp\\n' > /tmp/cp1/a && touch -d '2026-06-15 12:00:00' /tmp/cp1/a && cp -rp /tmp/cp1 /tmp/cp2 && mv /tmp/cp2/a /tmp/cp2/b && stat -f '%z' /tmp/cp2/b && rm -rf /tmp/cp1 /tmp/cp2 && echo NB_CPMV_OK",
                (
                    "9",
                    "NB_CPMV_OK",
                ),
            ),
            (
                "dd if=/dev/zero of=/tmp/dd.bin bs=1k count=4 2>/dev/null && stat -f '%z' /tmp/dd.bin && du -sk /tmp/dd.bin | awk '{print ($1>=4)}' && df -h / | grep -q ext2 && rm -f /tmp/dd.bin && echo NB_DDDF_OK",
                (
                    "4096",
                    "1",
                    "NB_DDDF_OK",
                ),
            ),
            (
                "seq 1 3 | sort -rn | nl -ba | tr -s ' \\t' ' ' && printf 'a\\nb\\n' > /tmp/j1 && printf 'a 1\\nb 2\\n' > /tmp/j2 && join /tmp/j1 /tmp/j2 && paste -d: /tmp/j1 /tmp/j1 && rm -f /tmp/j1 /tmp/j2 && echo NB_TEXT_OK",
                (
                    " 1 3",
                    " 2 2",
                    " 3 1",
                    "a 1",
                    "b 2",
                    "a:a",
                    "b:b",
                    "NB_TEXT_OK",
                ),
            ),
            (
                "printf 'l1\\nl2\\nl3\\n' | tail -n 2 && printf 'abc\\n' | rev && printf 'AB' | hexdump -v -e '1/1 \"%02x\"' && echo '' && printf 'AB' | od -An -tx1 | tr -d ' \\n' && echo '' && echo NB_TAIL_OK",
                (
                    "l2",
                    "l3",
                    "cba",
                    "4142",
                    "4142",
                    "NB_TAIL_OK",
                ),
            ),
            (
                "printf 'foo 10\\nbar 25\\nfoo 5\\n' | grep -E '^(foo|bar) [0-9]+' | awk '{s[$1]+=$2} END{print s[\"foo\"], s[\"bar\"]}' && printf 'x.y\\n' | fgrep 'x.y' && echo NB_GAWK_OK",
                (
                    "15 25",
                    "x.y",
                    "NB_GAWK_OK",
                ),
            ),
            (
                "printf 'a\\nhello ed\\n.\\nw /tmp/ed.out\\nq\\n' | ed -s && cat /tmp/ed.out && printf '123456\\n' | fold -w 3 && rm -f /tmp/ed.out && echo NB_ED_OK",
                (
                    "hello ed",
                    "123",
                    "456",
                    "NB_ED_OK",
                ),
            ),
            (
                "printf 'line1\\nold\\n' > /tmp/p.txt && printf '--- a\\n+++ b\\n@@ -1,2 +1,2 @@\\n line1\\n-old\\n+new\\n' | patch -s /tmp/p.txt && cat /tmp/p.txt && rm -f /tmp/p.txt && echo NB_PATCH_OK",
                (
                    "line1",
                    "new",
                    "NB_PATCH_OK",
                ),
            ),
            (
                "mkdir /tmp/tx && printf 'TAR_PAYLOAD\\n' > /tmp/tx/f.txt && tar -cf /tmp/t.tar -C /tmp/tx f.txt && gzip -k /tmp/t.tar && zcat /tmp/t.tar.gz | tar -tf - && rm -rf /tmp/tx /tmp/t.tar /tmp/t.tar.gz && echo NB_TARGZ_OK",
                (
                    "f.txt",
                    "NB_TARGZ_OK",
                ),
            ),
            (
                "date -u +%Y | grep -q '^[0-9][0-9][0-9][0-9]$' && cal 6 2026 | grep -q 'June 2026' && stty -a | grep -q icanon && pathchk /tmp/ok_name && printf 'LESS_PASS\\n' | less | cat && timeout 5 /bin/true && echo NB_MISC_OK",
                (
                    "LESS_PASS",
                    "NB_MISC_OK",
                ),
            ),
            (
                "expr 6 '*' 7 && getconf _POSIX_VERSION && getconf NPROCESSORS_ONLN && nice -n 5 /bin/true && renice 0 $$ >/dev/null 2>&1 && logger -t nbchk -p user.notice NB_LOG_OK && grep -q NB_LOG_OK /tmp/syslog && rm -f /tmp/syslog && echo NB_EXT5_OK",
                (
                    "42",
                    "202405",
                    "4",
                    "NB_EXT5_OK",
                ),
            ),
            (
                "kill -l 9 && kill -l 15 && sh -c 'sleep 30 & p=$!; /bin/kill -9 $p && wait $p; [ $? -eq 137 ]' >/dev/null 2>&1 && nohup /bin/true >/dev/null 2>&1 && time /bin/true 2>&1 | grep -q real && echo NB_KILL_OK",
                (
                    "KILL",
                    "TERM",
                    "NB_KILL_OK",
                ),
            ),
            (
                "printf 'a\\nb\\nc\\n' | xargs -s 1024 -n 1 echo ITEM && printf 'a\\nb\\nc\\n' | xargs -s 1024 echo BATCH && printf 'p1\\np2\\n' | pr -t -l 2 && echo NB_XARGS_OK",
                (
                    "ITEM a",
                    "ITEM b",
                    "ITEM c",
                    "BATCH a b c",
                    "p1",
                    "p2",
                    "NB_XARGS_OK",
                ),
            ),
            (
                "bmake -f /usr/share/nbtest/Makefile all && find /persist/nb_build -name 'report.txt' && wc -l < /persist/nb_build/report.txt | tr -d ' ' && cat /persist/nb_build/report.txt && echo NB_B1_OK",
                (
                    "mkdir -m 0755 -p /persist/nb_build",
                    "printf 'zeta:10\\nalpha:20\\nalpha:20\\nbeta:30\\n' > /persist/nb_build/raw.txt",
                    "cat /persist/nb_build/raw.txt | sed 's/:/=/g' | tr 'a-z' 'A-Z' | uniq > /persist/nb_build/clean.txt",
                    "cut -d= -f1 /persist/nb_build/clean.txt | head -n 3 | tee /persist/nb_build/copy.txt > /persist/nb_build/report.txt",
                    "cmp /persist/nb_build/report.txt /persist/nb_build/copy.txt",
                    "echo BMAKE_ARCH=riscv64/riscv64",
                    "BMAKE_ARCH=riscv64/riscv64",
                    "echo BMAKE_TARGET_BUILT",
                    "BMAKE_TARGET_BUILT",
                    "/persist/nb_build/report.txt",
                    "3",
                    "ZETA",
                    "ALPHA",
                    "BETA",
                    "NB_B1_OK",
                ),
            ),
            (
                "readelf -d /lib/libcurses.so.9 | grep -q libterminfo.so.2 && readelf -d /usr/bin/vi | grep -q libcurses.so.9 && readelf -d /usr/bin/bzip2 | grep -q libbz2.so.1 && readelf -d /bin/less | grep -q libterminfo.so.2 && echo NB_M25_ELF_OK",
                ("NB_M25_ELF_OK",),
            ),
            (
                "tput -T vt100 cols && tput -T xterm-256color colors && infocmp -1 minix-3.0 | grep -q minix-3.0 && tabs -T vt100 -8 >/dev/null && [ \"$(TERM=vt100 clear | wc -c)\" -gt 0 ] && echo NB_M25_TI_OK",
                (
                    "80",
                    "256",
                    "NB_M25_TI_OK",
                ),
            ),
            (
                "printf 'myterm|custom,\\n\\tcolors#99,\\n' > /tmp/mt.ti && tic -o /tmp/mt.cdb /tmp/mt.ti && TERMINFO=/tmp/mt tput -T myterm colors && rm -f /tmp/mt.ti /tmp/mt.cdb && echo NB_M25_TIC_OK",
                (
                    "99",
                    "NB_M25_TIC_OK",
                ),
            ),
            (
                "/usr/libexec/nbtest/curses_pty_probe && cat /persist/vi_pty.txt && echo NB_M25_PTY_OK",
                (
                    "CURSES_AND_NVI_PTY_OK",
                    "HELLO_NVI_PTY",
                    "SECOND_LINE",
                    "NB_M25_PTY_OK",
                ),
            ),
            (
                "printf 'a\\nEX_OLD\\nEX_TWO\\n.\\n1s/OLD/NEW/\\nwq\\n' | TERM=vt100 ex -s /tmp/ex.txt >/dev/null 2>&1 && cat /tmp/ex.txt && rm -f /tmp/ex.txt && test -L /usr/bin/view && echo NB_M25_EX_OK",
                (
                    "EX_NEW",
                    "EX_TWO",
                    "NB_M25_EX_OK",
                ),
            ),
            (
                "printf 'BZIP2_PAYLOAD_123456\\n' > /tmp/bz.txt && bzip2 -k /tmp/bz.txt && bzcat /tmp/bz.txt.bz2 && rm /tmp/bz.txt && bunzip2 /tmp/bz.txt.bz2 && cat /tmp/bz.txt && rm -f /tmp/bz.txt && echo NB_M25_BZ2_OK",
                (
                    "BZIP2_PAYLOAD_123456",
                    "BZIP2_PAYLOAD_123456",
                    "NB_M25_BZ2_OK",
                ),
            ),
            (
                "echo '2^64' | bc && echo 'scale=4; 355/113' | bc && printf 'define(X,42)eval(X+8)\\n' | m4 && echo NB_M25_BCM4_OK",
                (
                    "18446744073709551616",
                    "3.1415",
                    "50",
                    "NB_M25_BCM4_OK",
                ),
            ),
            (
                "printf '%%token A\\n%%%%\\ns: A;\\n' > /tmp/g.y && yacc -b /tmp/y /tmp/g.y && grep -q yyparse /tmp/y.tab.c && printf '%%%%\\n[a-z]+ ;\\n' | flex -o /tmp/l.c && grep -q yylex /tmp/l.c && rm -f /tmp/g.y /tmp/y.tab.c /tmp/l.c && echo NB_M25_YF_OK",
                ("NB_M25_YF_OK",),
            ),
            (
                "mandoc -T ascii /usr/share/man/man1/tput.1 | grep -q 'TPUT(1)' && man -c vi 2>/dev/null | grep -q 'VI(1)' && man -c bc 2>/dev/null | grep -q 'BC(1)' && echo NB_M25_MAN_OK",
                ("NB_M25_MAN_OK",),
            ),
            (
                "touch /tmp/flk.lck && flock /tmp /bin/true && (flock /tmp/flk.lck sh -c 'echo 1>/tmp/f.u; while [ ! -f /tmp/f.g ]; do :; done' & while [ ! -f /tmp/f.u ]; do :; done; ! flock -n /tmp/flk.lck /bin/true; r=$?; touch /tmp/f.g; wait; exit $r) && echo F1",
                ("F1",),
            ),
            (
                "flock -n /tmp/flk.lck /bin/true && rm -f /tmp/flk.lck /tmp/f.u /tmp/f.g && echo NB_M25_FLK_OK",
                ("NB_M25_FLK_OK",),
            ),
            (
                "printf 'a b\\nb c\\n' | tsort && jot 3 10 && printf 'alpha\\nbeta\\ngamma\\n' > /tmp/lk && look be /tmp/lk && printf 'a\\n' > /tmp/l1 && lam /tmp/l1 /tmp/l1 && printf 'x\\040y\\n' | unvis && rm -f /tmp/lk /tmp/l1 && echo NB_M25_UTL1_OK",
                (
                    "a",
                    "b",
                    "c",
                    "10",
                    "11",
                    "12",
                    "beta",
                    "aa",
                    "x y",
                    "NB_M25_UTL1_OK",
                ),
            ),
            (
                "printf 'a 1\\nbb 22\\n' | column -t | wc -l | tr -d ' ' && printf 'int f(void){return 0;}\\n' > /tmp/t.c && ctags -f /tmp/tags /tmp/t.c && grep -q '^f' /tmp/tags && rm -f /tmp/t.c /tmp/tags && echo NB_M25_UTL2_OK",
                (
                    "2",
                    "NB_M25_UTL2_OK",
                ),
            ),
            (
                "getopt ab: -a -b x && whereis vi | grep -q /usr/bin/vi && echo NB_M25_UTL3_OK",
                (
                    " -a -b x --",
                    "NB_M25_UTL3_OK",
                ),
            ),
            (
                "sync && cd / && umount /run && echo RUN_UM_OK",
                ("RUN_UM_OK",),
            ),
            ("exit", (PASS,)),
        )
        rc = _run_boot(args, disk, extra_disk, share_dir, boot1_cmds)
        if rc != 0:
            return rc
        verify_host_ext2(
            disk,
            {
                "/persist/nb_build/report.txt": b"ZETA\nALPHA\nBETA\n",
                "/persist/vi_pty.txt": b"HELLO_NVI_PTY\nSECOND_LINE\n",
            },
        )
        print("# host ext2 verification (boot 1, NetBSD userland): PASS (e2fsck -fn 0 errors)")

        # Boot 2: verify persistence across cold reboot + bmake incremental up-to-date check.
        boot2_cmds = (
            (
                "cmp /persist/nb_build/report.txt /persist/nb_build/copy.txt && cat /persist/nb_build/report.txt && cat /persist/vi_pty.txt && echo NB_B2_PERSIST_OK",
                (
                    "ZETA",
                    "ALPHA",
                    "BETA",
                    "HELLO_NVI_PTY",
                    "SECOND_LINE",
                    "NB_B2_PERSIST_OK",
                ),
            ),
            (
                "bmake -f /usr/share/nbtest/Makefile -q /persist/nb_build/report.txt && echo BMAKE_UPTODATE_OK",
                (
                    "`/persist/nb_build/report.txt' is up to date.",
                    "BMAKE_UPTODATE_OK",
                ),
            ),
            (
                "trap 'echo TRAP_EXIT_OK' EXIT; umount /run && echo RUN_UM_OK && exit 0",
                (
                    "RUN_UM_OK",
                    "TRAP_EXIT_OK",
                    PASS,
                ),
            ),
        )
        rc = _run_boot(args, disk, extra_disk, share_dir, boot2_cmds)
        if rc != 0:
            return rc
        verify_host_ext2(
            disk,
            {
                "/persist/nb_build/report.txt": b"ZETA\nALPHA\nBETA\n",
                "/persist/vi_pty.txt": b"HELLO_NVI_PTY\nSECOND_LINE\n",
            },
        )
        print("# host ext2 verification (boot 2, NetBSD userland): PASS (e2fsck -fn 0 errors)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

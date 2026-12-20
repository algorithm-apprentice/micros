#!/usr/bin/env -S python3.15 -E -S -B
"""Two-boot 4-hart QEMU ext2 verification of unmodified NetBSD 10 /bin/sh, 45 coreutils, and bmake (M21.3/M21.4)."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import build_netbsd_userland
from tools import generate_ext2_root_image as ext2_gen
from tools import qemu_smoke_cli
from tools.run_qemu_blk_reboot import build_smoke_argv
from tools.run_qemu_ext2_root import PASS, verify_host_ext2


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
    parser.add_argument("--mfs-seed-image", required=True, type=Path)
    parser.add_argument("--sysroot", required=True, type=Path)
    parser.add_argument("--ports-work-dir", required=True, type=Path)
    parser.add_argument("--timeout", type=int, default=300)
    parser.add_argument("--marker", action="append", default=[])
    args = parser.parse_args(argv)

    repo_root = Path(__file__).resolve().parent.parent
    work_dir = args.ports_work_dir.resolve()
    cache_override = os.environ.get("MICROS_UPSTREAM_CACHE")
    cache_dir = Path(cache_override).resolve() if cache_override else (work_dir / "cache")

    nb_rootfs = build_netbsd_userland.build_all(
        repo_root=repo_root,
        sysroot=args.sysroot.resolve(),
        work_dir=work_dir,
        cache_dir=cache_dir,
        jobs=max(1, min(4, os.cpu_count() or 2)),
    )

    with tempfile.TemporaryDirectory(prefix="micros-netbsd-userland-") as tmp:
        root_tmp = Path(tmp)
        disk = root_tmp / "ext2-root.img"
        extra_disk = root_tmp / "extra.img"
        extra_disk.write_bytes(b"\x00" * (1024 * 1024))
        share_dir = root_tmp / "share"
        share_dir.mkdir()
        staging = root_tmp / "stage"

        ext2_gen.extract_mfs_image_to_dir(args.mfs_seed_image, staging, rewrite_fstab=True)
        for sub in ("bin", "usr/bin", "usr/share/mk", "usr/share/nbtest"):
            (staging / sub).mkdir(parents=True, exist_ok=True)

        # Install unmodified NetBSD 10 /bin/sh, 45 coreutils, and bmake into /bin.
        # Unlink any existing symlink/hardlink first so underlying multi-call binaries are untouched.
        for item in sorted((nb_rootfs / "bin").iterdir()):
            dst = staging / "bin" / item.name
            if dst.exists() or dst.is_symlink():
                dst.unlink()
            shutil.copy2(item, dst)
            os.chmod(dst, 0o755)

        # Provide [ -> test and make -> bmake symlinks in /bin (and /usr/bin/bmake).
        for link_path, target in (
            (staging / "bin" / "[", "test"),
            (staging / "bin" / "make", "bmake"),
            (staging / "usr" / "bin" / "bmake", "/bin/bmake"),
            (staging / "usr" / "bin" / "make", "/bin/bmake"),
        ):
            if link_path.exists() or link_path.is_symlink():
                link_path.unlink()
            os.symlink(target, link_path)

        # Install unmodified bmake /usr/share/mk system rules and test Makefile.
        mk_dst = staging / "usr" / "share" / "mk"
        if mk_dst.exists():
            shutil.rmtree(mk_dst)
        shutil.copytree(nb_rootfs / "usr" / "share" / "mk", mk_dst)
        (staging / "usr" / "share" / "nbtest" / "Makefile").write_text(
            DEMO_MAKEFILE, encoding="ascii"
        )

        # 48 MiB native ext2 root image (12288 * 4096 B, 4096 inodes).
        ext2_gen.build_ext2_image_from_dir(
            staging, disk, disk_blocks=12288, block_size=4096, inode_count=4096, label="micros-ext2"
        )

        boot1_cmds = (
            (
                "cd /tmp && pwd && basename /usr/share/nbtest/Makefile && dirname /usr/share/nbtest/Makefile",
                (
                    "/tmp",
                    "Makefile",
                    "/usr/share/nbtest",
                ),
            ),
            (
                "uname -s && uname -m && uname -p && hostname && id -un && logname && env NB_K=42 printenv NB_K && sleep 0.05 && echo NB_SYS_OK",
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
                "umask 0022 && mkdir -m =rx /tmp/nbd && ls -ld /tmp/nbd | cut -d' ' -f1 && ln -s /tmp/nbd /tmp/nbl && test -L /tmp/nbl && rm -f /tmp/nbl && rmdir /tmp/nbd && echo NB_FS_OK",
                (
                    "dr-xr-xr-x",
                    "NB_FS_OK",
                ),
            ),
            (
                "f=$(mktemp /tmp/nbt.XXXXXX) && chmod 0640 \"$f\" && ls -l \"$f\" | cut -d' ' -f1 && mkfifo /tmp/nbfifo && test -p /tmp/nbfifo && rm -f \"$f\" /tmp/nbfifo && echo NB_PERM_OK",
                (
                    "-rw-r-----",
                    "NB_PERM_OK",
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
                "printf 'a\\nhello ed\\n.\\nw /tmp/ed.out\\nq\\n' | ed -s && cat /tmp/ed.out && printf '123456\\n' | fold -w 3 && rm -f /tmp/ed.out && echo NB_ED_OK",
                (
                    "hello ed",
                    "123",
                    "456",
                    "NB_ED_OK",
                ),
            ),
            (
                "kill -l 9 && kill -l 15 && sh -c 'sleep 30 & p=$!; /bin/kill -9 $p && wait $p; [ $? -eq 137 ]' >/dev/null 2>&1 && echo NB_KILL_OK",
                (
                    "KILL",
                    "TERM",
                    "NB_KILL_OK",
                ),
            ),
            (
                "printf 'a\\nb\\nc\\n' | xargs -s 1024 -n 1 echo ITEM && printf 'a\\nb\\nc\\n' | xargs -s 1024 echo BATCH && echo NB_XARGS_OK",
                (
                    "ITEM a",
                    "ITEM b",
                    "ITEM c",
                    "BATCH a b c",
                    "NB_XARGS_OK",
                ),
            ),
            (
                "bmake -f /usr/share/nbtest/Makefile all && wc -l < /persist/nb_build/report.txt | tr -d ' ' && cat /persist/nb_build/report.txt && echo NB_B1_OK",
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
                    "3",
                    "ZETA",
                    "ALPHA",
                    "BETA",
                    "NB_B1_OK",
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
        verify_host_ext2(disk, {"/persist/nb_build/report.txt": b"ZETA\nALPHA\nBETA\n"})
        print("# host ext2 verification (boot 1, NetBSD userland): PASS (e2fsck -fn 0 errors)")

        # Boot 2: verify persistence across cold reboot + bmake incremental up-to-date check.
        boot2_cmds = (
            (
                "cmp /persist/nb_build/report.txt /persist/nb_build/copy.txt && cat /persist/nb_build/report.txt && echo NB_B2_PERSIST_OK",
                (
                    "ZETA",
                    "ALPHA",
                    "BETA",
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
        verify_host_ext2(disk, {"/persist/nb_build/report.txt": b"ZETA\nALPHA\nBETA\n"})
        print("# host ext2 verification (boot 2, NetBSD userland): PASS (e2fsck -fn 0 errors)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env -S python3.15 -E -S -B
"""Two-boot 4-hart QEMU ext2 verification of NetBSD/MINIX 3 binary package management (M25.2 / ADR-0274)."""

from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import os
from pathlib import Path
import sys
import tarfile
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import build_netbsd_os_image
from tools import build_upstream_pkgs
from tools import qemu_smoke_cli
from tools.run_qemu_blk_reboot import build_smoke_argv
from tools.run_qemu_ext2_root import PASS, verify_host_ext2


def _add_tar_bytes(tf: tarfile.TarFile, name: str, data: bytes, mode: int = 0o644) -> None:
    ti = tarfile.TarInfo(name=name)
    ti.size = len(data)
    ti.mode = mode
    ti.uid = 0
    ti.gid = 0
    ti.uname = "root"
    ti.gname = "wheel"
    ti.mtime = 0
    ti.type = tarfile.REGTYPE
    tf.addfile(ti, io.BytesIO(data))


def _add_tar_symlink(tf: tarfile.TarFile, name: str, target: str) -> None:
    ti = tarfile.TarInfo(name=name)
    ti.size = 0
    ti.mode = 0o777
    ti.uid = 0
    ti.gid = 0
    ti.uname = "root"
    ti.gname = "wheel"
    ti.mtime = 0
    ti.type = tarfile.SYMTYPE
    ti.linkname = target
    tf.addfile(ti)


def build_pkg_tgz(
    out_path: Path,
    *,
    full_name: str,
    comment: str,
    desc: str = "",
    prefix: str = "/usr/pkg",
    deps: tuple[str, ...] = (),
    conflicts: tuple[str, ...] = (),
    files: tuple[tuple[str, bytes, int], ...] = (),
    symlinks: tuple[tuple[str, str], ...] = (),
) -> dict[str, object]:
    """Create a NetBSD-compatible .tgz binary package and return pkg_summary metadata."""
    contents_lines = [f"@name {full_name}", f"@cwd {prefix}"]
    for dep in deps:
        contents_lines.append(f"@pkgdep {dep}")
    for cfl in conflicts:
        contents_lines.append(f"@pkgcfl {cfl}")
    for rel_path, data, mode in sorted(files, key=lambda x: x[0]):
        digest = hashlib.sha256(data).hexdigest()
        contents_lines.append(rel_path)
        contents_lines.append(f"@mode {mode & 0o777:04o}")
        contents_lines.append(f"@comment SHA256:{digest}")
    for rel_path, target in sorted(symlinks, key=lambda x: x[0]):
        contents_lines.append(rel_path)
        contents_lines.append(f"@comment SYMLINK:{target}")

    contents_bytes = ("\n".join(contents_lines) + "\n").encode("ascii")
    comment_bytes = (comment + "\n").encode("ascii")
    desc_bytes = ((desc or comment) + "\n").encode("ascii")
    build_info_bytes = (
        "OPSYS=micros\n"
        "OS_VERSION=0.1.0\n"
        "MACHINE_ARCH=riscv64\n"
        "PKGTOOLS_VERSION=20261222\n"
    ).encode("ascii")

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with tarfile.open(out_path, mode="w:gz", format=tarfile.USTAR_FORMAT, compresslevel=6) as tf:
        _add_tar_bytes(tf, "+CONTENTS", contents_bytes, 0o644)
        _add_tar_bytes(tf, "+COMMENT", comment_bytes, 0o644)
        _add_tar_bytes(tf, "+DESC", desc_bytes, 0o644)
        _add_tar_bytes(tf, "+BUILD_INFO", build_info_bytes, 0o644)
        for rel_path, data, mode in sorted(files, key=lambda x: x[0]):
            _add_tar_bytes(tf, rel_path, data, mode)
        for rel_path, target in sorted(symlinks, key=lambda x: x[0]):
            _add_tar_symlink(tf, rel_path, target)

    raw_tgz = out_path.read_bytes()
    return {
        "PKGNAME": full_name,
        "COMMENT": comment,
        "MACHINE_ARCH": "riscv64",
        "DEPENDS": deps,
        "CONFLICTS": conflicts,
        "FILE_NAME": out_path.name,
        "FILE_SIZE": len(raw_tgz),
        "FILE_SHA256": hashlib.sha256(raw_tgz).hexdigest(),
    }


def format_pkg_summary(entries: list[dict[str, object]]) -> bytes:
    stanzas: list[str] = []
    for e in entries:
        lines = [
            f"PKGNAME={e['PKGNAME']}",
            f"COMMENT={e['COMMENT']}",
            f"MACHINE_ARCH={e['MACHINE_ARCH']}",
        ]
        for dep in e.get("DEPENDS", ()):
            lines.append(f"DEPENDS={dep}")
        for cfl in e.get("CONFLICTS", ()):
            lines.append(f"CONFLICTS={cfl}")
        lines.append(f"FILE_NAME={e['FILE_NAME']}")
        lines.append(f"FILE_SIZE={e['FILE_SIZE']}")
        lines.append(f"FILE_SHA256={e['FILE_SHA256']}")
        stanzas.append("\n".join(lines))
    return ("\n\n".join(stanzas) + "\n\n").encode("ascii")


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
    parser.add_argument("--netbsd-work-dir", required=True, type=Path)
    parser.add_argument("--timeout", type=int, default=360)
    parser.add_argument("--marker", action="append", default=[])
    args = parser.parse_args(argv)

    repo_root = Path(__file__).resolve().parent.parent
    ports_work_dir = args.ports_work_dir.resolve()
    netbsd_work_dir = args.netbsd_work_dir.resolve()
    cache_override = os.environ.get("MICROS_UPSTREAM_CACHE")
    cache_dir = Path(cache_override).resolve() if cache_override else (ports_work_dir / "cache")

    up_rootfs = build_upstream_pkgs.build_all(
        repo_root=repo_root,
        sysroot=args.sysroot.resolve(),
        work_dir=ports_work_dir,
        cache_dir=cache_dir,
        jobs=max(1, min(4, os.cpu_count() or 2)),
    )

    with tempfile.TemporaryDirectory(prefix="micros-pkg-qemu-") as tmp:
        root_tmp = Path(tmp)
        disk = root_tmp / "ext2-root.img"
        extra_disk = root_tmp / "extra.img"
        extra_disk.write_bytes(b"\x00" * (1024 * 1024))
        share_dir = root_tmp / "share"
        share_dir.mkdir()

        repo_v1 = root_tmp / "repo_v1"
        repo_v2 = root_tmp / "repo_v2"
        repo_v1.mkdir()
        repo_v2.mkdir()

        # Build real upstream RV64 binary packages (.tgz) into repo_v1.
        m_libsql = build_pkg_tgz(
            repo_v1 / "libsqlite3-3.49.1.tgz",
            full_name="libsqlite3-3.49.1",
            comment="SQLite 3.49.1 embedded SQL shared library",
            files=(("lib/libsqlite3.so", (up_rootfs / "lib/libsqlite3.so").read_bytes(), 0o755),),
        )
        m_sqlite = build_pkg_tgz(
            repo_v1 / "sqlite3-3.49.1.tgz",
            full_name="sqlite3-3.49.1",
            comment="SQLite 3.49.1 command-line interface",
            deps=("libsqlite3>=3.49.0",),
            files=(("bin/sqlite3", (up_rootfs / "bin/sqlite3").read_bytes(), 0o755),),
        )
        m_lua = build_pkg_tgz(
            repo_v1 / "lua-5.4.7.tgz",
            full_name="lua-5.4.7",
            comment="Lua 5.4.7 embeddable scripting language",
            files=(
                ("bin/lua", (up_rootfs / "bin/lua").read_bytes(), 0o755),
                ("lib/ltest.so", (up_rootfs / "lib/ltest.so").read_bytes(), 0o755),
            ),
        )
        m_ztools = build_pkg_tgz(
            repo_v1 / "zlib-tools-1.3.1.tgz",
            full_name="zlib-tools-1.3.1",
            comment="zlib 1.3.1 verification utility",
            files=(("bin/zlib_example", (up_rootfs / "bin/zlib_example").read_bytes(), 0o755),),
        )
        m_demo1 = build_pkg_tgz(
            repo_v1 / "pkgdemo-1.0.tgz",
            full_name="pkgdemo-1.0",
            comment="Demo package release 1.0",
            files=(
                ("bin/pkgdemo", b"#!/bin/sh\necho PKGDEMO_V1\n", 0o755),
                ("share/pkgdemo/v1.txt", b"legacy v1\n", 0o644),
            ),
            symlinks=(("bin/pkgdemo-alias", "pkgdemo"),),
        )
        m_demo2 = build_pkg_tgz(
            repo_v2 / "pkgdemo-2.0.tgz",
            full_name="pkgdemo-2.0",
            comment="Demo package release 2.0",
            files=(
                ("bin/pkgdemo", b"#!/bin/sh\necho PKGDEMO_V2\n", 0o755),
            ),
            symlinks=(("bin/pkgdemo-alias", "pkgdemo"),),
        )
        m_bad = dict(m_demo1)
        m_bad["PKGNAME"] = "pkgbad-1.0"
        m_bad["COMMENT"] = "Intentionally tampered SHA-256 package"
        m_bad["FILE_SHA256"] = "0" * 64

        sum_v1_gz = repo_v1 / "pkg_summary.gz"
        sum_v1_gz.write_bytes(
            gzip.compress(
                format_pkg_summary([m_libsql, m_sqlite, m_lua, m_ztools, m_demo1, m_bad]),
                mtime=0,
            )
        )
        sum_v2_gz = repo_v2 / "pkg_summary.gz"
        sum_v2_gz.write_bytes(
            gzip.compress(
                format_pkg_summary([m_libsql, m_sqlite, m_lua, m_ztools, m_demo2]),
                mtime=0,
            )
        )

        extra_files = (
            ("/var/pkgrepo/pkg_summary.gz", sum_v1_gz, 0o644),
            ("/var/pkgrepo/libsqlite3-3.49.1.tgz", repo_v1 / "libsqlite3-3.49.1.tgz", 0o644),
            ("/var/pkgrepo/sqlite3-3.49.1.tgz", repo_v1 / "sqlite3-3.49.1.tgz", 0o644),
            ("/var/pkgrepo/lua-5.4.7.tgz", repo_v1 / "lua-5.4.7.tgz", 0o644),
            ("/var/pkgrepo/zlib-tools-1.3.1.tgz", repo_v1 / "zlib-tools-1.3.1.tgz", 0o644),
            ("/var/pkgrepo/pkgdemo-1.0.tgz", repo_v1 / "pkgdemo-1.0.tgz", 0o644),
            ("/var/pkgrepo/v2/pkg_summary.gz", sum_v2_gz, 0o644),
            ("/var/pkgrepo/v2/pkgdemo-2.0.tgz", repo_v2 / "pkgdemo-2.0.tgz", 0o644),
        )

        build_netbsd_os_image.build_netbsd_os_image(
            repo_root=repo_root,
            sysroot=args.sysroot.resolve(),
            app_dir=args.build_dir.resolve() / "applications",
            work_dir=netbsd_work_dir,
            cache_dir=cache_dir,
            output=disk,
            size_mb=64,
            inode_count=8192,
            jobs=max(1, min(4, os.cpu_count() or 2)),
            extra_files=extra_files,
        )

        boot1_cmds = (
            (
                "echo PATH=$PATH",
                ("PATH=/bin:/sbin:/usr/bin:/usr/pkg/bin",),
            ),
            # Start RS-supervised HTTP package repository on 127.0.0.1:8080.
            (
                "echo http://127.0.0.1:8080 > /var/db/pkgin/repositories.conf && "
                "/sbin/service up -r 2 pkgweb /bin/httpd -p 8080 -d /var/pkgrepo -q -P /tmp/pkgweb.pid >/dev/null && "
                "while [ ! -f /tmp/pkgweb.pid ]; do :; done && echo REPO_HTTP_UP",
                ("REPO_HTTP_UP",),
            ),
            # Sync repo metadata and query avail / search.
            (
                "pkgin update && pkgin search lua && pkgin search sqlite && echo PKGIN_SYNC_OK",
                (
                    "updated repository metadata from http://127.0.0.1:8080",
                    "lua-5.4.7                Lua 5.4.7 embeddable scripting language",
                    "libsqlite3-3.49.1        SQLite 3.49.1 embedded SQL shared library",
                    "sqlite3-3.49.1           SQLite 3.49.1 command-line interface",
                    "PKGIN_SYNC_OK",
                ),
            ),
            # Install real upstream packages over live HTTP (sqlite3 auto-pulls libsqlite3).
            (
                "pkgin -y install sqlite3 lua zlib-tools pkgdemo && echo PKGIN_INST_OK",
                (
                    "installed libsqlite3-3.49.1 (auto)",
                    "installed sqlite3-3.49.1",
                    "installed lua-5.4.7",
                    "installed zlib-tools-1.3.1",
                    "installed pkgdemo-1.0",
                    "PKGIN_INST_OK",
                ),
            ),
            # Execute installed upstream Lua 5.4.7 (+ dynamic C extension) and SQLite 3.49.1 directly from PATH.
            (
                "lua -e 'local m=assert(package.loadlib(\"/usr/pkg/lib/ltest.so\",\"luaopen_ltest\"))(); print(\"LUA_PKG_OK=\"..m.mix(4,2))'",
                ("LUA_PKG_OK=42",),
            ),
            (
                "sqlite3 :memory: \"CREATE TABLE t(k TEXT, v INT); INSERT INTO t VALUES('pkg', 2026); SELECT k||'='||v FROM t;\"",
                ("pkg=2026",),
            ),
            (
                "cd /tmp && zlib_example >/dev/null && rm -f /tmp/foo.gz && cd / && pkgdemo && pkgdemo-alias && echo UPSTREAM_EXEC_OK",
                (
                    "PKGDEMO_V1",
                    "PKGDEMO_V1",
                    "UPSTREAM_EXEC_OK",
                ),
            ),
            # Tampered remote SHA-256 package must be rejected cleanly.
            (
                "(pkgin -y install pkgbad 2>/dev/null && echo BAD_SHOULD_FAIL) || echo TAMPER_REJECT_OK",
                ("TAMPER_REJECT_OK",),
            ),
            # Non-root user cannot mutate /var/db/pkg or /usr/pkg, but can query and audit read-only.
            (
                "useradd -u 1000 -g 0 -d /tmp -s /bin/sh pkgusr && "
                "((su -c 'pkg_delete lua' pkgusr 2>/dev/null && echo BAD_PERM) || echo NONROOT_DENY_OK)",
                ("NONROOT_DENY_OK",),
            ),
            (
                "su -c 'pkg_info -e lua' pkgusr && su -c 'pkg_admin check' pkgusr && echo NONROOT_RO_OK",
                (
                    "lua-5.4.7",
                    "Checked 8 files, 0 errors.",
                    "NONROOT_RO_OK",
                ),
            ),
            # Reverse dependency protection blocks deleting libsqlite3 while sqlite3 is installed.
            (
                "pkg_info -q -R libsqlite3 && ((pkg_delete libsqlite3 2>/dev/null && echo BAD_DEL) || echo REQBY_GUARD_OK)",
                (
                    "sqlite3-3.49.1",
                    "REQBY_GUARD_OK",
                ),
            ),
            # Live TLS 1.3 HTTPS repository upgrade (pkgdemo 1.0 -> 2.0) with CA verification.
            (
                "certgen --ca --cn 'Micros Pkg CA' --out-cert /etc/ssl/pkg-ca.pem --out-key /etc/ssl/pkg-ca.key -q && echo TLS_CA_OK",
                ("TLS_CA_OK",),
            ),
            (
                "certgen --cn localhost --san IP:127.0.0.1 --ca-cert /etc/ssl/pkg-ca.pem --ca-key /etc/ssl/pkg-ca.key "
                "--out-cert /etc/ssl/pkg-srv.pem --out-key /etc/ssl/pkg-srv.key -q && echo TLS_SRV_OK",
                ("TLS_SRV_OK",),
            ),
            (
                "httpd --tls -p 8443 -d /var/pkgrepo --cert /etc/ssl/pkg-srv.pem --key /etc/ssl/pkg-srv.key -q -P /tmp/pkghttps.pid & "
                "while [ ! -f /tmp/pkghttps.pid ]; do :; done && echo HTTPS_REPO_UP",
                ("HTTPS_REPO_UP",),
            ),
            (
                "pkgin --cacert /etc/ssl/pkg-ca.pem -R https://127.0.0.1:8443/v2 update && "
                "pkgin --cacert /etc/ssl/pkg-ca.pem -R https://127.0.0.1:8443/v2 -y upgrade && echo HTTPS_UPG_OK",
                (
                    "updated repository metadata from https://127.0.0.1:8443/v2",
                    "upgraded pkgdemo-1.0 -> pkgdemo-2.0",
                    "HTTPS_UPG_OK",
                ),
            ),
            (
                "pkgdemo && pkgdemo-alias && [ ! -e /usr/pkg/share/pkgdemo/v1.txt ] && pkg_admin check && echo V2_VERIFY_OK",
                (
                    "PKGDEMO_V2",
                    "PKGDEMO_V2",
                    "Checked 7 files, 0 errors.",
                    "V2_VERIFY_OK",
                ),
            ),
            # On-target pkg_create + pkg_info -X + pkg_add + pkg_admin check + pkg_delete.
            (
                "mkdir -p /tmp/lstage/bin && printf '#!/bin/sh\\necho LOCAL_PKG_OK\\n' > /tmp/lstage/bin/localtool && "
                "chmod 755 /tmp/lstage/bin/localtool && pkg_create -n localtool-1.0 -c 'Local pkg' -s /tmp/lstage /tmp/localtool-1.0.tgz",
                (),
            ),
            (
                "pkg_info -X /tmp/localtool-1.0.tgz | grep '^PKGNAME=' && pkg_add /tmp/localtool-1.0.tgz && localtool && "
                "pkg_admin check localtool && pkg_delete localtool && rm -rf /tmp/lstage /tmp/localtool-1.0.tgz && echo ONTARGET_OK",
                (
                    "PKGNAME=localtool-1.0",
                    "LOCAL_PKG_OK",
                    "Checked 1 files, 0 errors.",
                    "ONTARGET_OK",
                ),
            ),
            # pkgin remove sqlite3 + pkgin autoremove cleans orphaned libsqlite3 automatically.
            (
                "pkgin -y remove sqlite3 && pkgin -y autoremove && pkg_info -q && echo AUTOREMOVE_OK",
                (
                    "removed sqlite3-3.49.1",
                    "autoremoved libsqlite3-3.49.1",
                    "lua-5.4.7",
                    "pkgdemo-2.0",
                    "zlib-tools-1.3.1",
                    "AUTOREMOVE_OK",
                ),
            ),
            # Cleanly shut down daemons & unmount /run before reboot to preserve baseline resources.
            (
                "/sbin/service down pkgweb >/dev/null && kill $(cat /tmp/pkghttps.pid) && wait && "
                "rm -f /tmp/pkgweb.pid /tmp/pkghttps.pid && umount /run && echo B1_CLEAN_OK",
                ("B1_CLEAN_OK",),
            ),
            ("exit", (PASS,)),
        )
        rc = _run_boot(args, disk, extra_disk, share_dir, boot1_cmds)
        if rc != 0:
            return rc
        verify_host_ext2(disk, {
            "/var/db/pkg/lua-5.4.7/+COMMENT": b"Lua 5.4.7 embeddable scripting language\n",
            "/var/db/pkg/pkgdemo-2.0/+COMMENT": b"Demo package release 2.0\n",
        })
        print("# host ext2 verification (boot 1, pkg): PASS (e2fsck -fn 0 errors)")

        # Boot 2: verify installed packages and DB survive cold reboot intact.
        boot2_cmds = (
            (
                "pkg_info -q && pkg_admin check && echo B2_DB_OK",
                (
                    "lua-5.4.7",
                    "pkgdemo-2.0",
                    "zlib-tools-1.3.1",
                    "Checked 5 files, 0 errors.",
                    "B2_DB_OK",
                ),
            ),
            (
                "lua -e 'print(\"PERSIST_LUA=\"..(6*7))' && pkgdemo && echo B2_EXEC_OK",
                (
                    "PERSIST_LUA=42",
                    "PKGDEMO_V2",
                    "B2_EXEC_OK",
                ),
            ),
            ("umount /run && echo RUN_UM_OK", ("RUN_UM_OK",)),
            ("exit", (PASS,)),
        )
        rc = _run_boot(args, disk, extra_disk, share_dir, boot2_cmds)
        if rc != 0:
            return rc
        verify_host_ext2(disk, {
            "/var/db/pkg/lua-5.4.7/+COMMENT": b"Lua 5.4.7 embeddable scripting language\n",
            "/var/db/pkg/pkgdemo-2.0/+COMMENT": b"Demo package release 2.0\n",
        })
        print("# host ext2 verification (boot 2, pkg): PASS (e2fsck -fn 0 errors)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

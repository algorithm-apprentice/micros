#!/usr/bin/env -S python3.15 -E -S -B
"""Two-boot 4-hart QEMU ext2 verification of unmodified upstream zlib 1.3.1, Lua 5.4.7, and SQLite 3.49.1 (M21.2)."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import build_netbsd_os_image
from tools import build_upstream_pkgs
from tools import qemu_smoke_cli
from tools.run_qemu_blk_reboot import build_smoke_argv
from tools.run_qemu_ext2_root import PASS, verify_host_ext2


LUA_BOOT1_SCRIPT = r"""
local sum = 0
for i = 1, 10 do sum = sum + i end
local ok, msg = pcall(function() error("boom42") end)
assert(not ok and string.find(msg, "boom42", 1, true) ~= nil)
local co = coroutine.create(function(x)
  coroutine.yield(x * 2)
  return x * 3
end)
local ok1, v1 = coroutine.resume(co, 7)
local ok2, v2 = coroutine.resume(co)
assert(ok1 and v1 == 14 and ok2 and v2 == 21)
local loader, err = package.loadlib("/lib/ltest.so", "luaopen_ltest")
assert(loader ~= nil, tostring(err))
local ext = loader()
local mixed = ext.mix(4, 2)
local fp = math.sqrt(9.0) + math.cos(0.0)
local f = assert(io.open("/persist/lua_b1.txt", "w"))
f:write(string.format("LUA_PERSIST %d %.1f %d\n", sum, fp, mixed))
f:close()
print(string.format("LUA_B1_OK sum=%d fp=%.1f ext=%d co=%d", sum, fp, mixed, v1 + v2))
"""

SQL_BOOT1_SCRIPT = """
CREATE TABLE items(id INTEGER PRIMARY KEY, name TEXT NOT NULL, val INTEGER, meta TEXT);
CREATE VIRTUAL TABLE docs USING fts5(title, body);
BEGIN;
INSERT INTO items VALUES(1, 'alpha', 100, '{"k":"v1"}');
INSERT INTO items VALUES(2, 'beta', 250, '{"k":"v2"}');
INSERT INTO docs VALUES('microkernel', 'riscv64 sv39 ext2 posix');
INSERT INTO docs VALUES('sqlite', 'acid btree fts5 json1');
COMMIT;
BEGIN;
INSERT INTO items VALUES(3, 'rolled_back', 999, '{"k":"bad"}');
ROLLBACK;
PRAGMA integrity_check;
SELECT 'SQL_B1_OK', COUNT(*), SUM(val), json_extract(meta, '$.k') FROM items WHERE id=2;
SELECT 'SQL_FTS_B1', title FROM docs WHERE docs MATCH 'ext2';
"""

SQL_BOOT2_SCRIPT = """
PRAGMA integrity_check;
BEGIN;
INSERT INTO items VALUES(4, 'gamma', 50, '{"k":"v4"}');
COMMIT;
SELECT 'SQL_B2_OK', COUNT(*), SUM(val) FROM items;
SELECT 'SQL_FTS_B2', title FROM docs WHERE docs MATCH 'btree';
SELECT 'SQL_JSON_B2', json_extract(meta, '$.k') FROM items WHERE id=1;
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
    parser.add_argument("--netbsd-work-dir", required=True, type=Path)
    parser.add_argument("--timeout", type=int, default=300)
    parser.add_argument("--marker", action="append", default=[])
    args = parser.parse_args(argv)

    repo_root = Path(__file__).resolve().parent.parent
    work_dir = args.ports_work_dir.resolve()
    netbsd_work_dir = args.netbsd_work_dir.resolve()
    cache_override = os.environ.get("MICROS_UPSTREAM_CACHE")
    cache_dir = Path(cache_override).resolve() if cache_override else (work_dir / "cache")

    rootfs = build_upstream_pkgs.build_all(
        repo_root=repo_root,
        sysroot=args.sysroot.resolve(),
        work_dir=work_dir,
        cache_dir=cache_dir,
        jobs=max(1, min(4, os.cpu_count() or 2)),
    )

    with tempfile.TemporaryDirectory(prefix="micros-upstream-pkgs-") as tmp:
        root_tmp = Path(tmp)
        disk = root_tmp / "ext2-root.img"
        extra_disk = root_tmp / "extra.img"
        extra_disk.write_bytes(b"\x00" * (1024 * 1024))
        share_dir = root_tmp / "share"
        share_dir.mkdir()

        lua_b1 = root_tmp / "test_lua_b1.lua"
        sql_b1 = root_tmp / "test_sql_b1.sql"
        sql_b2 = root_tmp / "test_sql_b2.sql"
        lua_b1.write_text(LUA_BOOT1_SCRIPT.lstrip(), encoding="ascii")
        sql_b1.write_text(SQL_BOOT1_SCRIPT.lstrip(), encoding="ascii")
        sql_b2.write_text(SQL_BOOT2_SCRIPT.lstrip(), encoding="ascii")

        extra_files = (
            ("/lib/libz.so.1", rootfs / "lib/libz.so.1", 0o755),
            ("/lib/ltest.so", rootfs / "lib/ltest.so", 0o755),
            ("/lib/libsqlite3.so", rootfs / "lib/libsqlite3.so", 0o755),
            ("/bin/zlib_example", rootfs / "bin/zlib_example", 0o755),
            ("/bin/lua", rootfs / "bin/lua", 0o755),
            ("/bin/sqlite3", rootfs / "bin/sqlite3", 0o755),
            ("/usr/share/test_lua_b1.lua", lua_b1, 0o644),
            ("/usr/share/test_sql_b1.sql", sql_b1, 0o644),
            ("/usr/share/test_sql_b2.sql", sql_b2, 0o644),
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
                "cd /tmp && /bin/zlib_example && rm -f /tmp/foo.gz && cd / && echo ZLIB_RUN_OK",
                (
                    "zlib version 1.3.1 = 0x1310, compile flags = 0xa9",
                    "uncompress(): hello, hello!",
                    "gzread(): hello, hello!",
                    "gzgets() after gzseek:  hello!",
                    "inflate(): hello, hello!",
                    "large_inflate(): OK",
                    "after inflateSync(): hello, hello!",
                    "inflate with dictionary: hello, hello!",
                    "ZLIB_RUN_OK",
                ),
            ),
            (
                "/bin/lua /usr/share/test_lua_b1.lua && echo LUA_B1_DONE",
                (
                    "LUA_B1_OK sum=55 fp=4.0 ext=42 co=35",
                    "LUA_B1_DONE",
                ),
            ),
            (
                "/bin/sqlite3 -bail /persist/app.db < /usr/share/test_sql_b1.sql && echo SQL_B1_DONE",
                (
                    "ok",
                    "SQL_B1_OK|1|250|v2",
                    "SQL_FTS_B1|microkernel",
                    "SQL_B1_DONE",
                ),
            ),
            ("umount /run && echo RUN_UM_OK", ("RUN_UM_OK",)),
            ("exit", (PASS,)),
        )
        rc = _run_boot(args, disk, extra_disk, share_dir, boot1_cmds)
        if rc != 0:
            return rc
        verify_host_ext2(disk, {"/persist/lua_b1.txt": b"LUA_PERSIST 55 4.0 42\n"})
        print("# host ext2 verification (boot 1, upstream pkgs): PASS (e2fsck -fn 0 errors)")

        boot2_cmds = (
            (
                "cat /persist/lua_b1.txt",
                ("LUA_PERSIST 55 4.0 42",),
            ),
            (
                "/bin/sqlite3 -bail /persist/app.db < /usr/share/test_sql_b2.sql && echo SQL_B2_DONE",
                (
                    "ok",
                    "SQL_B2_OK|3|400",
                    "SQL_FTS_B2|sqlite",
                    "SQL_JSON_B2|v1",
                    "SQL_B2_DONE",
                ),
            ),
            ("umount /run && echo RUN_UM_OK", ("RUN_UM_OK",)),
            ("exit", (PASS,)),
        )
        rc = _run_boot(args, disk, extra_disk, share_dir, boot2_cmds)
        if rc != 0:
            return rc
        verify_host_ext2(disk, {"/persist/lua_b1.txt": b"LUA_PERSIST 55 4.0 42\n"})
        print("# host ext2 verification (boot 2, upstream pkgs): PASS (e2fsck -fn 0 errors)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

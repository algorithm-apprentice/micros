#!/usr/bin/env -S python3.15 -E -S -B
"""Drive the real 4-hart QEMU gate for independent RS-supervised user-space FS services (M24.3, ADR-0273).

Verifies end-to-end on real QEMU RISC-V64 virt hardware:
  1. Simultaneous RS supervision & standard POSIX /bin/mount of all three decoupled user-space
     filesystem servers over the strictly acyclic /proc/fs_driver bridge:
       - /sbin/iso9660d (ECMA-119 + Rock Ridge NM/PX/SL read-only) at /mnt/iso
       - /sbin/memfsd   (read-write in-memory POSIX FS with compact SEF tree transfer) at /mnt/mem
       - /sbin/ext2fsd  (independent read-write Linux ext2 Rev 0/1 over POSIX pread/pwrite/fsync) at /mnt/ext2
  2. Full POSIX operations: directories, files, multi-chunk reads (>2048 B), symlinks, hardlinks,
     rename, chmod, unlink/rmdir, cd + pwd across mount boundaries, df (statvfs), EROFS, EXDEV,
     sandbox unveil enforcement, and non-root EPERM on /proc/fs_driver.
  3. SEF Live Update of all three daemons (/sbin/memfsd preserving live in-memory tree across LU,
     /sbin/ext2fsd preserving an open shell fd across LU, and /sbin/iso9660d preserving live mount).
  4. Hard kill -9 crash + RS automatic reincarnation & reattach of /sbin/ext2fsd with zero remount.
  5. Clean umount + teardown + resources=baseline + host Linux e2fsck -fn (0 errors) on BOTH
     the root ext2 disk and the extracted /sbin/ext2fsd-mutated ext2 image.
"""

from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import selectors
import shutil
import struct
import subprocess
import sys
import tempfile
import time

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import generate_ext2_root_image as ext2_gen
from tools.run_qemu_ext2_root import PASS, verify_host_ext2
from tools.run_qemu_storage import build_seeded_fat32_partition, verify_fat32_slice


def _iso_both16(v: int) -> bytes:
    return struct.pack("<HH", v, v)[:-2] + struct.pack(">H", v)


def _iso_both32(v: int) -> bytes:
    return struct.pack("<I", v) + struct.pack(">I", v)


def _rr_px(mode: int, nlink: int, uid: int = 0, gid: int = 0) -> bytes:
    return (
        b"PX"
        + bytes([36, 1])
        + _iso_both32(mode)
        + _iso_both32(nlink)
        + _iso_both32(uid)
        + _iso_both32(gid)
    )


def _rr_nm(name: str) -> bytes:
    nb = name.encode("ascii")
    return b"NM" + bytes([5 + len(nb), 1, 0]) + nb


def _rr_sl(target: str) -> bytes:
    tb = target.encode("ascii")
    # Single component record: flags=0, len=len(tb), bytes
    comp = bytes([0, len(tb)]) + tb
    return b"SL" + bytes([5 + len(comp), 1, 0]) + comp


def _iso_dir_rec(ident: bytes, lba: int, data_len: int, flags: int, susp: bytes = b"") -> bytes:
    pad = b"\x00" if (len(ident) % 2 == 0) else b""
    body = (
        bytes([0])  # ext attr len
        + _iso_both32(lba)
        + _iso_both32(data_len)
        + bytes([126, 12, 22, 12, 0, 0, 0])  # date
        + bytes([flags, 0, 0])
        + struct.pack("<H", 1) + struct.pack(">H", 1)
        + bytes([len(ident)])
        + ident
        + pad
        + susp
    )
    if (1 + len(body)) % 2 != 0:
        body += b"\x00"
    rec_len = 1 + len(body)
    assert rec_len <= 254, f"ISO dir record too large: {rec_len}"
    return bytes([rec_len]) + body


def build_test_iso(out_path: Path) -> tuple[bytes, str]:
    """Build a standard ECMA-119 + Rock Ridge (PX/NM/SL) ISO 9660 image in pure Python."""
    sec_sz = 2048
    total_sectors = 32
    img = bytearray(total_sectors * sec_sz)

    readme_data = b"Hello from pure user-space iso9660d with Rock Ridge!\n"
    nested_data = b"nested-rock-ridge-payload\n"
    # 5000-byte deterministic multi-sector file (> 2 * USERFS_DATA_MAX)
    big_data = (b"ISO9660-MULTI-SECTOR-CHUNK-0123456789ABCDEF\n" * 120)[:5000]
    big_sha = hashlib.sha256(big_data).hexdigest()

    # Sector 16: Primary Volume Descriptor
    pvd = bytearray(sec_sz)
    pvd[0] = 1
    pvd[1:6] = b"CD001"
    pvd[6] = 1
    pvd[8:40] = b"MICROS".ljust(32, b" ")
    pvd[40:72] = b"MICROS_USERFS_ISO".ljust(32, b" ")
    pvd[80:88] = _iso_both32(total_sectors)
    pvd[120:124] = struct.pack("<H", 1) + struct.pack(">H", 1)
    pvd[124:128] = struct.pack("<H", 1) + struct.pack(">H", 1)
    pvd[128:132] = struct.pack("<H", sec_sz) + struct.pack(">H", sec_sz)
    root_rec = _iso_dir_rec(b"\x00", 18, sec_sz, 0x02)
    pvd[156 : 156 + len(root_rec)] = root_rec
    img[16 * sec_sz : 17 * sec_sz] = pvd

    # Sector 17: Volume Descriptor Set Terminator
    term = bytearray(sec_sz)
    term[0] = 0xFF
    term[1:6] = b"CD001"
    term[6] = 1
    img[17 * sec_sz : 18 * sec_sz] = term

    # Sector 18: Root directory
    root_dir = bytearray()
    root_dir += _iso_dir_rec(b"\x00", 18, sec_sz, 0x02, _rr_px(0o040555, 3))
    root_dir += _iso_dir_rec(b"\x01", 18, sec_sz, 0x02, _rr_px(0o040555, 3))
    root_dir += _iso_dir_rec(
        b"README.TXT;1", 20, len(readme_data), 0x00,
        _rr_px(0o100444, 1) + _rr_nm("README.txt"),
    )
    root_dir += _iso_dir_rec(
        b"BIGFILE.BIN;1", 21, len(big_data), 0x00,
        _rr_px(0o100444, 1) + _rr_nm("big-multi-sector.txt"),
    )
    root_dir += _iso_dir_rec(
        b"SUBDIR", 19, sec_sz, 0x02,
        _rr_px(0o040555, 2) + _rr_nm("LongSubDirName"),
    )
    root_dir += _iso_dir_rec(
        b"LINK.TXT;1", 0, 0, 0x00,
        _rr_px(0o120777, 1) + _rr_nm("link-to-readme") + _rr_sl("README.txt"),
    )
    assert len(root_dir) <= sec_sz
    img[18 * sec_sz : 18 * sec_sz + len(root_dir)] = root_dir

    # Sector 19: Subdirectory LongSubDirName
    sub_dir = bytearray()
    sub_dir += _iso_dir_rec(b"\x00", 19, sec_sz, 0x02, _rr_px(0o040555, 2))
    sub_dir += _iso_dir_rec(b"\x01", 18, sec_sz, 0x02, _rr_px(0o040555, 3))
    sub_dir += _iso_dir_rec(
        b"NESTED.TXT;1", 24, len(nested_data), 0x00,
        _rr_px(0o100444, 1) + _rr_nm("nested-file.txt"),
    )
    assert len(sub_dir) <= sec_sz
    img[19 * sec_sz : 19 * sec_sz + len(sub_dir)] = sub_dir

    # Data sectors: 20 = README.txt, 21..23 = big_data, 24 = nested-file.txt
    img[20 * sec_sz : 20 * sec_sz + len(readme_data)] = readme_data
    img[21 * sec_sz : 21 * sec_sz + len(big_data)] = big_data
    img[24 * sec_sz : 24 * sec_sz + len(nested_data)] = nested_data

    out_path.write_bytes(bytes(img))
    return big_data, big_sha


def build_test_ext2(out_path: Path, staging_dir: Path) -> None:
    """Build a 2 MiB native Linux ext2 test image with a seeded file."""
    staging_dir.mkdir(parents=True, exist_ok=True)
    seed = staging_dir / "seed.txt"
    seed.write_bytes(b"ext2-seed-v1\n")
    os.chmod(seed, 0o644)
    ext2_gen.build_ext2_image_from_dir(
        staging_dir,
        out_path,
        disk_blocks=512,  # 2 MiB @ 4 KiB
        block_size=4096,
        inode_count=256,
        label="userfs-ext2",
    )


def _debugfs_cmd(disk: Path, request: str, *, writable: bool = False) -> None:
    debugfs = shutil.which("debugfs") or "/usr/sbin/debugfs"
    if not os.access(debugfs, os.X_OK):
        raise RuntimeError(f"required host tool debugfs unavailable: {debugfs}")
    args = [debugfs]
    if writable:
        args.append("-w")
    args.extend(["-R", request, str(disk)])
    res = subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=False)
    if res.returncode != 0:
        raise RuntimeError(f"debugfs {request!r} failed (rc={res.returncode}):\n{res.stdout}")


class SerialSession:
    """Interactive line-oriented QEMU serial session with canonical line-length guard."""

    def __init__(self, proc: subprocess.Popen[bytes], deadline: float) -> None:
        self.proc = proc
        self.deadline = deadline
        self.transcript = bytearray()
        self.sel = selectors.DefaultSelector()
        assert proc.stdout is not None
        os.set_blocking(proc.stdout.fileno(), False)
        self.sel.register(proc.stdout, selectors.EVENT_READ)

    def close(self) -> None:
        self.sel.close()

    def _read_more(self) -> bool:
        rem = self.deadline - time.monotonic()
        if rem <= 0:
            raise TimeoutError("QEMU userfs test timed out waiting for serial output")
        events = self.sel.select(timeout=min(0.25, rem))
        if not events:
            if self.proc.poll() is not None:
                return False
            return True
        assert self.proc.stdout is not None
        chunk = self.proc.stdout.read(4096)
        if not chunk:
            return False
        self.transcript.extend(chunk)
        return True

    def wait_substrings(self, needles: tuple[str, ...], start_pos: int) -> int:
        encoded = [n.encode("utf-8") for n in needles]
        while True:
            window = bytes(self.transcript[start_pos:])
            if all(n in window for n in encoded):
                return len(self.transcript)
            if not self._read_more():
                missing = [n.decode() for n in encoded if n not in window]
                raise RuntimeError(
                    f"QEMU exited before expected markers {missing}; "
                    f"rc={self.proc.poll()}"
                )

    def wait_lines_and_prompt(
        self,
        expected_lines: tuple[str, ...],
        start_pos: int,
        prompt: bytes | None = b"micros# ",
    ) -> int:
        targets = [ln.encode("utf-8") for ln in expected_lines]
        while True:
            seg = bytes(self.transcript[start_pos:])
            raw_lines = seg.split(b"\n")
            complete_lines = [ln.rstrip(b"\r") for ln in raw_lines[:-1]]
            tail_line = raw_lines[-1].rstrip(b"\r")
            if all(t in complete_lines for t in targets):
                if prompt is None or tail_line.endswith(prompt):
                    return len(self.transcript)
            if not self._read_more():
                missing = [t.decode() for t in targets if t not in complete_lines]
                if prompt is not None and not tail_line.endswith(prompt):
                    missing.append(prompt.decode())
                raise RuntimeError(
                    f"QEMU exited before expected lines/prompt {missing}; "
                    f"rc={self.proc.poll()}"
                )

    def send_cmd(
        self,
        line: str,
        expect: tuple[str, ...],
        *,
        prompt: bytes | None = b"micros# ",
    ) -> str:
        # Canonical serial TTY line buffer is 256 B; keep every command < 220 B.
        assert len(line.encode("utf-8")) < 220, f"command exceeds 220 B limit: {len(line)}: {line}"
        assert self.proc.stdin is not None
        start = len(self.transcript)
        self.proc.stdin.write((line + "\r").encode("utf-8"))
        self.proc.stdin.flush()
        self.wait_lines_and_prompt(expect, start, prompt=prompt)
        return self.transcript[start:].decode("utf-8", errors="replace")


def run_gate(args: argparse.Namespace) -> int:
    with tempfile.TemporaryDirectory(prefix="micros-userfs-") as tmp_str:
        tmp = Path(tmp_str)
        disk = tmp / "root.ext2.img"
        iso_host = tmp / "userfs_test.iso"
        ext2_host = tmp / "userfs_ext2.img"
        ext2_extracted = tmp / "userfs_ext2_after.img"
        vfat_host = tmp / "userfs_vfat.img"
        vfat_extracted = tmp / "userfs_vfat_after.img"
        p9_share = tmp / "share9p"
        p9_share.mkdir(parents=True, exist_ok=True)
        os.chmod(p9_share, 0o755)
        (p9_share / "host_seed.txt").write_text("p9fsd-host-seed\n", encoding="utf-8")
        os.chmod(p9_share / "host_seed.txt", 0o644)
        nonroot_uid = 65000 if os.getuid() != 65000 else 65001

        shutil.copy2(args.os_image, disk)
        _, big_sha = build_test_iso(iso_host)
        build_test_ext2(ext2_host, tmp / "ext2_seed")
        vfat_host.write_bytes(
            build_seeded_fat32_partition(1024, "Host_Seed_VFAT.txt", b"vfat-seed-v1\n")
        )

        # Stage test ISO, ext2, and FAT32 backing images onto the temporary root disk copy.
        _debugfs_cmd(disk, f"write {iso_host} /var/tmp/userfs_test.iso", writable=True)
        _debugfs_cmd(disk, f"write {ext2_host} /var/tmp/userfs_ext2.img", writable=True)
        _debugfs_cmd(disk, f"write {vfat_host} /var/tmp/userfs_vfat.img", writable=True)

        cmd = [
            args.qemu,
            "-machine", "virt,aia=none",
            "-cpu", "rv64",
            "-smp", "4",
            "-m", "256M",
            "-display", "none",
            "-monitor", "none",
            "-serial", "stdio",
            "-nic", "none",
            "-bios", "default",
            "-kernel", str(args.kernel),
            "-no-reboot",
            "-global", "virtio-mmio.force-legacy=false",
            "-drive", f"file={disk},if=none,format=raw,id=hd0",
            "-device", "virtio-blk-device,drive=hd0",
            "-fsdev", f"local,id=fs0,path={p9_share},security_model=none",
            "-device", "virtio-9p-device,fsdev=fs0,mount_tag=hostshare",
        ]

        deadline = time.monotonic() + args.timeout
        proc = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        sess = SerialSession(proc, deadline)
        try:
            boot_needles = tuple(args.marker) + ("MICROS_INIT_TEST_READY pid=1", "# ")
            sess.wait_substrings(boot_needles, 0)
            sess.send_cmd("PS1='micros''# '", ())

            # 1. Start all 5 RS-supervised user-space FS servers concurrently (ADR-0273 + ADR-0277).
            sess.send_cmd(
                '/sbin/service up -r 2 iso /sbin/iso9660d -f /var/tmp/userfs_test.iso '
                '-t iso0 -P /tmp/iso.p -S /tmp/iso.s >/dev/null && echo ISO_UP',
                ("ISO_UP",),
            )
            sess.send_cmd(
                '/sbin/service up -r 2 mem /sbin/memfsd -t mem0 '
                '-P /tmp/mem.p -S /tmp/mem.s >/dev/null && echo MEM_UP',
                ("MEM_UP",),
            )
            sess.send_cmd(
                '/sbin/service up -r 2 e2d /sbin/ext2fsd -f /var/tmp/userfs_ext2.img '
                '-t ext2u0 -P /tmp/e2.p -S /tmp/e2.s >/dev/null && echo E2_UP',
                ("E2_UP",),
            )
            sess.send_cmd(
                '/sbin/service up -r 2 vfd /sbin/vfatd -f /var/tmp/userfs_vfat.img '
                '-t vfat0 -P /tmp/vf.p -S /tmp/vf.s >/dev/null && echo VF_UP',
                ("VF_UP",),
            )
            sess.send_cmd(
                'grep -q "tag=hostshare" /proc/platform && '
                'P9B=$(awk \'/\\(9p\\)/{for(i=1;i<=NF;i++)if($i~/^base=/){sub(/base=/,"",$i);print $i}}\' '
                '/proc/platform) && [ -n "$P9B" ] && echo P9_PLAT_OK',
                ("P9_PLAT_OK",),
            )
            sess.send_cmd(
                '/sbin/service up -r 2 -M "$P9B:0x1000:0x70:0" -D 7 p9d /sbin/p9fsd '
                '-P /tmp/p9.p -S /tmp/p9.s >/dev/null && echo P9_UP',
                ("P9_UP",),
            )
            sess.send_cmd(
                'while [ ! -f /tmp/iso.p ] || [ ! -f /tmp/mem.p ] || [ ! -f /tmp/e2.p ] || '
                '[ ! -f /tmp/vf.p ] || [ ! -f /tmp/p9.p ]; do :; done && echo ALL_DAEMONS_READY',
                ("ALL_DAEMONS_READY",),
            )

            # 2. Mount all 5 simultaneously via standard POSIX /bin/mount and verify /proc/mounts.
            sess.send_cmd(
                'mkdir -p /mnt/iso /mnt/mem /mnt/ext2 /mnt/vfat /mnt/9p && '
                'mount -t iso9660 iso0 /mnt/iso && mount -t memfs mem0 /mnt/mem && '
                'mount -t ext2 ext2u0 /mnt/ext2 && echo MOUNTS_1_OK',
                ("MOUNTS_1_OK",),
            )
            sess.send_cmd(
                'mount -t vfat vfat0 /mnt/vfat && mount -t 9p hostshare /mnt/9p && echo MOUNTS_2_OK',
                ("MOUNTS_2_OK",),
            )
            sess.send_cmd(
                'grep -q "^iso0 /mnt/iso iso9660 ro " /proc/mounts && '
                'grep -q "^mem0 /mnt/mem memfs rw " /proc/mounts && '
                'grep -q "^ext2u0 /mnt/ext2 ext2 rw " /proc/mounts && echo PM1_OK',
                ("PM1_OK",),
            )
            sess.send_cmd(
                'grep -q "^vfat0 /mnt/vfat vfat rw " /proc/mounts && '
                'grep -q "^hostshare /mnt/9p 9p rw " /proc/mounts && echo PM2_OK',
                ("PM2_OK",),
            )

            # 3. Verify /sbin/iso9660d (Rock Ridge NM/PX/SL, multi-sector >2048B read, cd+pwd, EROFS).
            sess.send_cmd(
                'ls /mnt/iso | grep -q "^README.txt$" && '
                'ls /mnt/iso | grep -q "^LongSubDirName$" && '
                'cat /mnt/iso/README.txt | grep -q "iso9660d with Rock Ridge" && echo ISO_RR_OK',
                ("ISO_RR_OK",),
            )
            sess.send_cmd(
                'cat /mnt/iso/LongSubDirName/nested-file.txt | grep -q "^nested-rock-ridge-payload$" && '
                '[ "$(readlink /mnt/iso/link-to-readme)" = "README.txt" ] && '
                'cat /mnt/iso/link-to-readme | grep -q "Rock Ridge" && echo ISO_SYM_OK',
                ("ISO_SYM_OK",),
            )
            sess.send_cmd(
                f'[ "$(wc -c < /mnt/iso/big-multi-sector.txt | tr -d " ")" = "5000" ] && '
                f'sha256sum /mnt/iso/big-multi-sector.txt | grep -q "^{big_sha}" && echo ISO_BIG_OK',
                ("ISO_BIG_OK",),
            )
            sess.send_cmd(
                '(cd /mnt/iso/LongSubDirName && [ "$(pwd)" = "/mnt/iso/LongSubDirName" ]) && '
                '{ echo x > /mnt/iso/nope 2>/dev/null && exit 1 || true; } && '
                '{ mount -o remount,rw /mnt/iso 2>/dev/null && exit 1 || true; } && echo ISO_RO_OK',
                ("ISO_RO_OK",),
            )

            # 4. Verify /sbin/memfsd (CRUD, hardlink, symlink, rename, EXDEV, cd/pwd, df, unveil).
            sess.send_cmd(
                'mkdir -p /mnt/mem/dir/sub && printf "memfs-v1\\n" > /mnt/mem/keep.txt && '
                'ln /mnt/mem/keep.txt /mnt/mem/hard.txt && '
                'ln -s keep.txt /mnt/mem/sym.txt && echo MEM_CREATE_OK',
                ("MEM_CREATE_OK",),
            )
            sess.send_cmd(
                'chmod 0640 /mnt/mem/keep.txt && '
                'printf "moved\\n" > /mnt/mem/dir/a.txt && mv /mnt/mem/dir/a.txt /mnt/mem/dir/sub/b.txt && '
                'grep -q "^moved$" /mnt/mem/dir/sub/b.txt && echo MEM_CRUD_OK',
                ("MEM_CRUD_OK",),
            )
            sess.send_cmd(
                '[ "$(readlink /mnt/mem/sym.txt)" = "keep.txt" ] && '
                'grep -q "^memfs-v1$" /mnt/mem/sym.txt && grep -q "^memfs-v1$" /mnt/mem/hard.txt && '
                '{ ln /mnt/mem/keep.txt /tmp/xdev 2>/dev/null && exit 1 || true; } && echo MEM_LINK_OK',
                ("MEM_LINK_OK",),
            )
            sess.send_cmd(
                '(cd /mnt/mem/dir/sub && [ "$(pwd)" = "/mnt/mem/dir/sub" ] && cd .. && '
                '[ "$(pwd)" = "/mnt/mem/dir" ]) && df /mnt/mem >/dev/null && echo MEM_PWD_DF_OK',
                ("MEM_PWD_DF_OK",),
            )
            sess.send_cmd(
                'sandbox -u /bin:rx -u /lib:rx -u /usr/lib:rx -u /mnt/mem:r '
                '-- /bin/cat /mnt/mem/keep.txt | grep -q "^memfs-v1$" && echo UNVEIL_ALLOW_OK',
                ("UNVEIL_ALLOW_OK",),
            )
            sess.send_cmd(
                '{ sandbox -u /bin:rx -u /lib:rx -u /usr/lib:rx '
                '-- /bin/cat /mnt/mem/keep.txt 2>/dev/null && exit 1 || true; } && echo UNVEIL_OK',
                ("UNVEIL_OK",),
            )

            # 5. SEF Live Update of /sbin/memfsd: verify full live in-memory tree survives with zero loss!
            sess.send_cmd(
                'rm -f /tmp/mem.p && '
                '/sbin/service update mem /sbin/memfsd -t mem0 -P /tmp/mem.p -S /tmp/mem.s | grep -q updates=1 && '
                'echo MEM_LU_CMD_OK',
                ("MEM_LU_CMD_OK",),
            )
            sess.send_cmd(
                'while [ ! -f /tmp/mem.p ]; do :; done && '
                'grep -q "lu_transfers=1" /tmp/mem.s && '
                'grep -q "^memfs-v1$" /mnt/mem/keep.txt && '
                'grep -q "^moved$" /mnt/mem/dir/sub/b.txt && echo MEM_LU_DATA_OK',
                ("MEM_LU_DATA_OK",),
            )

            # 6. Verify /sbin/ext2fsd (seeded file, full RW CRUD, hardlink, symlink, cd/pwd, chmod).
            sess.send_cmd(
                'grep -q "^ext2-seed-v1$" /mnt/ext2/seed.txt && '
                'mkdir -p /mnt/ext2/sub /mnt/ext2/tmpd && '
                'printf "line-before-lu\\nline-after-lu\\n" > /mnt/ext2/persist.txt && echo E2_W1_OK',
                ("E2_W1_OK",),
            )
            sess.send_cmd(
                'printf "deep-ext2-data\\n" > /mnt/ext2/sub/deep.txt && '
                'ln /mnt/ext2/seed.txt /mnt/ext2/hard.txt && '
                'ln -s seed.txt /mnt/ext2/sym.txt && chmod 0640 /mnt/ext2/seed.txt && echo E2_W2_OK',
                ("E2_W2_OK",),
            )
            sess.send_cmd(
                'printf "rmme" > /mnt/ext2/tmpd/t && rm /mnt/ext2/tmpd/t && rmdir /mnt/ext2/tmpd && '
                '(cd /mnt/ext2/sub && [ "$(pwd)" = "/mnt/ext2/sub" ]) && '
                '[ "$(readlink /mnt/ext2/sym.txt)" = "seed.txt" ] && echo E2_CRUD_OK',
                ("E2_CRUD_OK",),
            )

            # 7. Open shell fd across SEF Live Update of /sbin/ext2fsd!
            sess.send_cmd(
                'exec 5</mnt/ext2/persist.txt && read L1 <&5 && [ "$L1" = "line-before-lu" ] && echo E2_FD_PRE_OK',
                ("E2_FD_PRE_OK",),
            )
            sess.send_cmd(
                'rm -f /tmp/e2.p && /sbin/service update e2d /sbin/ext2fsd '
                '-f /var/tmp/userfs_ext2.img -t ext2u0 -P /tmp/e2.p -S /tmp/e2.s | grep -q updates=1 && echo E2_LU_CMD_OK',
                ("E2_LU_CMD_OK",),
            )
            sess.send_cmd(
                'while [ ! -f /tmp/e2.p ]; do :; done && grep -q "lu_transfers=1" /tmp/e2.s && '
                'read L2 <&5 && exec 5<&- && [ "$L2" = "line-after-lu" ] && echo E2_FD_LU_OK',
                ("E2_FD_LU_OK",),
            )

            # 8. SEF Live Update of /sbin/iso9660d while mounted!
            sess.send_cmd(
                'rm -f /tmp/iso.p && /sbin/service update iso /sbin/iso9660d '
                '-f /var/tmp/userfs_test.iso -t iso0 -P /tmp/iso.p -S /tmp/iso.s | grep -q updates=1 && echo ISO_LU_CMD_OK',
                ("ISO_LU_CMD_OK",),
            )
            sess.send_cmd(
                'while [ ! -f /tmp/iso.p ]; do :; done && grep -q "lu_transfers=1" /tmp/iso.s && '
                'cat /mnt/iso/README.txt | grep -q "Rock Ridge" && echo ISO_LU_OK',
                ("ISO_LU_OK",),
            )

            # 9. Hard kill -9 crash + RS reincarnation & live reattach of /sbin/ext2fsd (zero remount!).
            sess.send_cmd(
                'OLDPID=$(cat /tmp/e2.p) && rm -f /tmp/e2.p && kill -9 "$OLDPID" && '
                'while [ ! -f /tmp/e2.p ]; do :; done && '
                '[ "$(cat /tmp/e2.p)" != "$OLDPID" ] && echo E2_CRASH_RECOVERED',
                ("E2_CRASH_RECOVERED",),
            )
            sess.send_cmd(
                'grep -q "^line-after-lu$" /mnt/ext2/persist.txt && '
                'printf "after-rs-reincarnation\\n" > /mnt/ext2/post_crash.txt && '
                'sync && echo E2_POST_CRASH_OK',
                ("E2_POST_CRASH_OK",),
            )

            # 9b. Verify /sbin/vfatd (LFN CRUD, open-fd SEF Live Update, kill -9 RS reincarnation).
            sess.send_cmd(
                'grep -q "^vfat-seed-v1$" /mnt/vfat/Host_Seed_VFAT.txt && '
                'mkdir -p /mnt/vfat/LongDir && '
                'printf "vf-before\\nvf-after\\n" > /mnt/vfat/LongDir/Keep_Long.txt && echo VF_W_OK',
                ("VF_W_OK",),
            )
            sess.send_cmd(
                'exec 6</mnt/vfat/LongDir/Keep_Long.txt && read VL1 <&6 && '
                '[ "$VL1" = "vf-before" ] && echo VF_FD_PRE_OK',
                ("VF_FD_PRE_OK",),
            )
            sess.send_cmd(
                'rm -f /tmp/vf.p && /sbin/service update vfd /sbin/vfatd '
                '-f /var/tmp/userfs_vfat.img -t vfat0 -P /tmp/vf.p -S /tmp/vf.s | grep -q updates=1 && echo VF_LU_OK',
                ("VF_LU_OK",),
            )
            sess.send_cmd(
                'while [ ! -f /tmp/vf.p ]; do :; done && grep -q "lu_transfers=1" /tmp/vf.s && '
                'read VL2 <&6 && exec 6<&- && [ "$VL2" = "vf-after" ] && echo VF_FD_LU_OK',
                ("VF_FD_LU_OK",),
            )
            sess.send_cmd(
                'VFPID=$(cat /tmp/vf.p) && rm -f /tmp/vf.p && kill -9 "$VFPID" && '
                'while [ ! -f /tmp/vf.p ]; do :; done && [ "$(cat /tmp/vf.p)" != "$VFPID" ] && '
                'printf "vf-post-crash\\n" > /mnt/vfat/Post_Crash_VFAT.txt && echo VF_CRASH_OK',
                ("VF_CRASH_OK",),
            )

            # 9c. Verify /sbin/p9fsd (host 9P2000.L CRUD, open-fd SEF Live Update, kill -9 RS reincarnation).
            sess.send_cmd(
                'grep -q "^p9fsd-host-seed$" /mnt/9p/host_seed.txt && '
                'mkdir -p /mnt/9p/p9sub && printf "p9-nested\\n" > /mnt/9p/p9sub/nested.txt && echo P9_W1_OK',
                ("P9_W1_OK",),
            )
            sess.send_cmd(
                'printf "p9-l1\\np9-l2\\n" > /mnt/9p/guest_p9.txt && '
                'chmod 0600 /mnt/9p/guest_p9.txt && echo P9_W2_OK',
                ("P9_W2_OK",),
            )
            sess.send_cmd(
                'ln -s host_seed.txt /mnt/9p/p9_link && [ "$(readlink /mnt/9p/p9_link)" = "host_seed.txt" ] && '
                'grep -q "^p9fsd-host-seed$" /mnt/9p/p9_link && '
                'printf "tmp" > /mnt/9p/delme.txt && rm /mnt/9p/delme.txt && echo P9_SYM_OK',
                ("P9_SYM_OK",),
            )
            sess.send_cmd(
                'exec 7</mnt/9p/guest_p9.txt && read PL1 <&7 && [ "$PL1" = "p9-l1" ] && echo P9_FD_PRE_OK',
                ("P9_FD_PRE_OK",),
            )
            sess.send_cmd(
                'rm -f /tmp/p9.p && /sbin/service update p9d /sbin/p9fsd '
                '-P /tmp/p9.p -S /tmp/p9.s | grep -q updates=1 && echo P9_LU_OK',
                ("P9_LU_OK",),
            )
            sess.send_cmd(
                'while [ ! -f /tmp/p9.p ]; do :; done && grep -q "lu_transfers=1" /tmp/p9.s && '
                'read PL2 <&7 && exec 7<&- && [ "$PL2" = "p9-l2" ] && echo P9_FD_LU_OK',
                ("P9_FD_LU_OK",),
            )
            sess.send_cmd(
                'P9PID=$(cat /tmp/p9.p) && rm -f /tmp/p9.p && kill -9 "$P9PID" && '
                'while [ ! -f /tmp/p9.p ]; do :; done && [ "$(cat /tmp/p9.p)" != "$P9PID" ] && '
                'printf "p9-post-crash\\n" > /mnt/9p/post_crash_p9.txt && echo P9_CRASH_OK',
                ("P9_CRASH_OK",),
            )

            # 9d. M27.2 4-hart parallel async concurrency stress (zero EBUSY on memfsd/ext2fsd/vfatd!).
            sess.send_cmd(
                'P=""; for w in 1 2 3 4; do (i=0; while [ $i -lt 10 ]; do '
                'echo "w$w-$i" >> /mnt/mem/plog.txt && read L < /mnt/mem/keep.txt || exit 1; '
                'i=$((i+1)); done) & P="$P $!"; done; echo MP_GO',
                ("MP_GO",),
            )
            sess.send_cmd(
                'for p in $P; do wait $p || exit 1; done && '
                '[ "$(wc -l < /mnt/mem/plog.txt | tr -d " ")" = "40" ] && '
                'cat /tmp/mem.s && grep -q "batch_max=" /tmp/mem.s && echo MEM_PAR_OK',
                ("MEM_PAR_OK",),
            )
            sess.send_cmd(
                'P=""; for w in 1 2 3 4; do (echo e2-$w >/mnt/ext2/p$w.txt && '
                'grep -q ^e2-$w$ /mnt/ext2/p$w.txt && echo vf-$w >/mnt/vfat/P$w.txt && '
                'grep -q ^vf-$w$ /mnt/vfat/P$w.txt || exit 1) & P="$P $!"; done; echo DP_GO',
                ("DP_GO",),
            )
            sess.send_cmd(
                'for p in $P; do wait $p || exit 1; done && sync && echo PAR_DISK_OK',
                ("PAR_DISK_OK",),
            )

            # 10. Non-root EPERM/EACCES enforcement on /proc/fs_driver and all RW USERFS mounts.
            sess.send_cmd(
                f'useradd -u {nonroot_uid} -m u1 && '
                '{ su u1 -c "cat /proc/fs_driver" 2>/dev/null && exit 1 || true; } && echo PERM_FSDRV_OK',
                ("PERM_FSDRV_OK",),
            )
            sess.send_cmd(
                '{ su u1 -c "echo bad > /mnt/ext2/seed.txt" 2>/dev/null && exit 1 || true; } && '
                '{ su u1 -c "chmod 777 /mnt/ext2/seed.txt" 2>/dev/null && exit 1 || true; } && '
                'grep -q "^ext2-seed-v1$" /mnt/ext2/seed.txt && echo DAC_E2_OK',
                ("DAC_E2_OK",),
            )
            sess.send_cmd(
                'F=/mnt/vfat/Host_Seed_VFAT.txt; { su u1 -c "echo x > $F" 2>/dev/null && exit 1 || true; } && '
                '{ su u1 -c "rm -f $F" 2>/dev/null && exit 1 || true; } && '
                'grep -q "^vfat-seed-v1$" $F && echo DAC_VF_OK',
                ("DAC_VF_OK",),
            )
            sess.send_cmd(
                'F=/mnt/9p/host_seed.txt; { su u1 -c "echo x > $F" 2>/dev/null && exit 1 || true; } && '
                '{ su u1 -c "cat /mnt/9p/guest_p9.txt" 2>/dev/null && exit 1 || true; } && '
                'grep -q "^p9fsd-host-seed$" $F && echo DAC_P9_OK',
                ("DAC_P9_OK",),
            )
            sess.send_cmd(
                '{ su u1 -c "rm -f /mnt/mem/keep.txt" 2>/dev/null && exit 1 || true; } && '
                'grep -q "^memfs-v1$" /mnt/mem/keep.txt && userdel -r u1 && echo DAC_MEM_OK',
                ("DAC_MEM_OK",),
            )

            # 11. Clean unmount, service teardown, cleanup, exit -> resources=baseline!
            sess.send_cmd(
                'umount /mnt/iso && umount /mnt/mem && umount /mnt/ext2 && '
                'umount /mnt/vfat && umount /mnt/9p && '
                'rmdir /mnt/iso /mnt/mem /mnt/ext2 /mnt/vfat /mnt/9p && echo UMOUNTS_OK',
                ("UMOUNTS_OK",),
            )
            sess.send_cmd(
                '/sbin/service down iso >/dev/null && /sbin/service down mem >/dev/null && '
                '/sbin/service down e2d >/dev/null && /sbin/service down vfd >/dev/null && '
                '/sbin/service down p9d >/dev/null && echo SVC_DOWN_OK',
                ("SVC_DOWN_OK",),
            )
            sess.send_cmd(
                'rm -f /tmp/iso.p /tmp/iso.s /tmp/mem.p /tmp/mem.s /tmp/e2.p /tmp/e2.s '
                '/tmp/vf.p /tmp/vf.s /tmp/p9.p /tmp/p9.s /var/run/iso9660.sock /var/run/memfs.sock && echo CL1_OK',
                ("CL1_OK",),
            )
            sess.send_cmd(
                'rm -f /var/run/ext2fs.sock /var/run/vfat.sock /var/run/p9fs.sock '
                '/var/tmp/userfs_test.iso && umount /run && echo CLEAN_OK',
                ("CLEAN_OK",),
            )
            sess.send_cmd("exit", (PASS,), prompt=None)
            proc.wait(timeout=max(5.0, deadline - time.monotonic()))
        except Exception:
            text = sess.transcript.decode("utf-8", errors="replace")
            cut = text.find("MICROS_DIAGNOSTIC_HISTORY")
            if cut > 0:
                text = text[:cut]
            print("=== QEMU SERIAL TRANSCRIPT TAIL ===", file=sys.stderr)
            print(text[-4096:], file=sys.stderr)
            raise
        finally:
            sess.close()
            if proc.poll() is None:
                proc.kill()
                proc.wait()

        # 12. Host verification: root + ext2fsd e2fsck=0, vfatd FAT32+LFN, and real host 9P share!
        verify_host_ext2(disk, {})
        _debugfs_cmd(disk, f"dump /var/tmp/userfs_ext2.img {ext2_extracted}", writable=False)
        verify_host_ext2(
            ext2_extracted,
            {
                "/seed.txt": b"ext2-seed-v1\n",
                "/hard.txt": b"ext2-seed-v1\n",
                "/persist.txt": b"line-before-lu\nline-after-lu\n",
                "/sub/deep.txt": b"deep-ext2-data\n",
                "/post_crash.txt": b"after-rs-reincarnation\n",
                "/p1.txt": b"e2-1\n",
                "/p2.txt": b"e2-2\n",
                "/p3.txt": b"e2-3\n",
                "/p4.txt": b"e2-4\n",
            },
        )
        _debugfs_cmd(disk, f"dump /var/tmp/userfs_vfat.img {vfat_extracted}", writable=False)
        verify_fat32_slice(
            vfat_extracted.read_bytes(),
            {
                "Host_Seed_VFAT.txt": b"vfat-seed-v1\n",
                "LongDir/Keep_Long.txt": b"vf-before\nvf-after\n",
                "Post_Crash_VFAT.txt": b"vf-post-crash\n",
                "P1.txt": b"vf-1\n",
                "P2.txt": b"vf-2\n",
                "P3.txt": b"vf-3\n",
                "P4.txt": b"vf-4\n",
            },
        )
        gp9 = p9_share / "guest_p9.txt"
        if not gp9.is_file() or gp9.read_text(encoding="utf-8") != "p9-l1\np9-l2\n":
            raise AssertionError("host 9P share missing expected guest_p9.txt")
        if (gp9.stat().st_mode & 0o777) != 0o600:
            raise AssertionError(f"host 9P guest_p9.txt mode={oct(gp9.stat().st_mode & 0o777)}")
        if (p9_share / "p9sub" / "nested.txt").read_text(encoding="utf-8") != "p9-nested\n":
            raise AssertionError("host 9P share missing expected p9sub/nested.txt")
        if os.readlink(p9_share / "p9_link") != "host_seed.txt":
            raise AssertionError("host 9P share missing expected p9_link symlink")
        if (p9_share / "delme.txt").exists():
            raise AssertionError("host 9P share still has unlinked delme.txt")
        if (p9_share / "post_crash_p9.txt").read_text(encoding="utf-8") != "p9-post-crash\n":
            raise AssertionError("host 9P share missing expected post_crash_p9.txt")

    print(
        "ok 1 - qemu-userfs (5 simultaneous RS FS daemons: iso9660d, memfsd, ext2fsd, "
        "vfatd+LFN+open-fd-LU+RS-crash, p9fsd+VirtIO9p-MMIO/DMA+open-fd-LU+RS-crash, "
        "e2fsck=0, FAT32+host-9P verified, resources=baseline)"
    )
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Run real 4-hart QEMU independent user-space FS servers gate")
    parser.add_argument("--qemu", default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"))
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--os-image", required=True, type=Path)
    parser.add_argument("--timeout", type=int, default=300)
    parser.add_argument("--marker", action="append", default=[])
    return run_gate(parser.parse_args(argv))


if __name__ == "__main__":
    raise SystemExit(main())

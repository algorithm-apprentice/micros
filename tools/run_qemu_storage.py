#!/usr/bin/env -S python3.15 -E -S -B

"""Drive the two-boot RISC-V64 QEMU multi-disk GPT/MBR FAT32+ext2 durability and host-interop gate."""

import argparse
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import qemu_smoke_cli


PASS_BANNER = (
    "MICROS_STORAGE_TEST_PASS init=production shell=foreground resources=baseline"
)
BOOT1_PASS = "MICROS_STORAGE_BOOT1_PASS"
BOOT2_PASS = "MICROS_STORAGE_BOOT2_PASS"

SECTOR_SIZE = 512
DISK_SECTORS = 4096      # 2 MiB
PART1_START = 64
PART1_SECS = 1024        # 512 KiB FAT32
PART2_START = 1088
PART2_SECS = 2048        # 1024 KiB ext2


def _lfn_checksum(short11: bytes) -> int:
    s = 0
    for b in short11:
        s = (((s & 1) << 7) + (s >> 1) + b) & 0xFF
    return s


def _encode_lfn_entry(seq: int, is_last: bool, cksum: int, name: str) -> bytes:
    buf = bytearray(32)
    buf[0] = seq | (0x40 if is_last else 0)
    buf[11] = 0x0F
    buf[13] = cksum
    base = (seq - 1) * 13
    offs = (1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30)
    for k, off in enumerate(offs):
        idx = base + k
        if idx < len(name):
            ch = ord(name[idx])
        elif idx == len(name):
            ch = 0x0000
        else:
            ch = 0xFFFF
        struct.pack_into("<H", buf, off, ch)
    return bytes(buf)


def build_seeded_fat32_partition(sectors: int, filename: str, payload: bytes) -> bytearray:
    """Build a spec-compliant Microsoft FAT32 partition image seeded with one VFAT LFN file."""
    img = bytearray(sectors * SECTOR_SIZE)
    rsvd = 32
    num_fats = 2
    spc = 1
    fat_sz = 16
    first_data = rsvd + num_fats * fat_sz
    data_clus = (sectors - first_data) // spc

    # BPB at sector 0 and backup at sector 6
    bpb = bytearray(512)
    bpb[0:3] = b"\xeb\x58\x90"
    bpb[3:11] = b"LINUX   "
    struct.pack_into("<H", bpb, 11, 512)
    bpb[13] = spc
    struct.pack_into("<H", bpb, 14, rsvd)
    bpb[16] = num_fats
    bpb[21] = 0xF8
    struct.pack_into("<HH", bpb, 24, 63, 255)
    struct.pack_into("<II", bpb, 32, sectors, fat_sz)
    struct.pack_into("<IHH", bpb, 44, 2, 1, 6)
    bpb[64] = 0x80
    bpb[66] = 0x29
    struct.pack_into("<I", bpb, 67, 0x20261503)
    bpb[71:82] = b"HOST_FAT32 "
    bpb[82:90] = b"FAT32   "
    bpb[510:512] = b"\x55\xaa"
    img[0:512] = bpb
    img[6 * 512 : 7 * 512] = bpb

    # FSInfo at sector 1 and backup at sector 7
    fsi = bytearray(512)
    struct.pack_into("<I", fsi, 0, 0x41615252)
    struct.pack_into("<III", fsi, 484, 0x61417272, data_clus - 2, 4)
    struct.pack_into("<I", fsi, 508, 0xAA550000)
    img[512:1024] = fsi
    img[7 * 512 : 8 * 512] = fsi

    # FAT1 & FAT2: cluster 2 = root dir (EOC), cluster 3 = seeded file (EOC)
    fat = bytearray(fat_sz * 512)
    struct.pack_into("<IIII", fat, 0, 0x0FFFFFF8, 0x0FFFFFFF, 0x0FFFFFFF, 0x0FFFFFFF)
    img[rsvd * 512 : (rsvd + fat_sz) * 512] = fat
    img[(rsvd + fat_sz) * 512 : (rsvd + 2 * fat_sz) * 512] = fat

    # Root directory at cluster 2: LFN entries + 8.3 entry for filename -> cluster 3
    short11 = b"HOST_S~1TXT"
    cksum = _lfn_checksum(short11)
    lfn_n = (len(filename) + 12) // 13
    root_off = first_data * 512
    pos = 0
    for i in range(lfn_n):
        seq = lfn_n - i
        ent = _encode_lfn_entry(seq, i == 0, cksum, filename)
        img[root_off + pos : root_off + pos + 32] = ent
        pos += 32
    sde = bytearray(32)
    sde[0:11] = short11
    sde[11] = 0x20
    struct.pack_into("<H", sde, 26, 3)
    struct.pack_into("<I", sde, 28, len(payload))
    img[root_off + pos : root_off + pos + 32] = sde

    # File data at cluster 3
    file_off = (first_data + 1) * 512
    img[file_off : file_off + len(payload)] = payload
    return img


def build_seeded_ext2_partition(size_bytes: int, seed_dir: Path) -> bytes:
    """Create a real Linux ext2 image via /usr/sbin/mkfs.ext2 -d."""
    mkfs = shutil.which("mkfs.ext2") or "/usr/sbin/mkfs.ext2"
    with tempfile.NamedTemporaryFile(prefix="micros-e2seed-", delete=False) as tf:
        e2_path = Path(tf.name)
    try:
        e2_path.write_bytes(b"\x00" * size_bytes)
        subprocess.run(
            [mkfs, "-q", "-F", "-b", "1024", "-L", "HOST_E2", "-d", str(seed_dir), str(e2_path)],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        return e2_path.read_bytes()
    finally:
        e2_path.unlink(missing_ok=True)


def build_gpt_disk(path: Path, part1_img: bytes, part2_img: bytes) -> None:
    raw = bytearray(DISK_SECTORS * SECTOR_SIZE)
    # Protective MBR at LBA 0
    raw[446 + 4] = 0xEE
    struct.pack_into("<II", raw, 446 + 8, 1, DISK_SECTORS - 1)
    raw[510:512] = b"\x55\xaa"

    # GPT Partition entries at LBA 2..33 (128 * 128 B)
    ents = bytearray(128 * 128)
    # Partition 1: Microsoft Basic Data GUID
    ents[0:16] = bytes.fromhex("a2a0d0ebe5b9334487c068b6b72699c7")
    ents[16:32] = bytes.fromhex("0102030405060708090a0b0c0d0e0f10")
    struct.pack_into("<QQ", ents, 32, PART1_START, PART1_START + PART1_SECS - 1)
    # Partition 2: Linux Filesystem GUID
    ents[128:144] = bytes.fromhex("af3dc60f838472478e793d69d8477de4")
    ents[144:160] = bytes.fromhex("1112131415161718191a1b1c1d1e1f20")
    struct.pack_into("<QQ", ents, 128 + 32, PART2_START, PART2_START + PART2_SECS - 1)
    ecrc = zlib.crc32(ents) & 0xFFFFFFFF
    raw[2 * 512 : 2 * 512 + len(ents)] = ents

    # GPT Header at LBA 1
    hdr = bytearray(512)
    hdr[0:8] = b"EFI PART"
    struct.pack_into("<II", hdr, 8, 0x00010000, 92)
    struct.pack_into("<QQQQ", hdr, 24, 1, DISK_SECTORS - 1, 34, DISK_SECTORS - 34)
    hdr[56:72] = bytes.fromhex("4d4943524f5347505430303030303031")
    struct.pack_into("<QIII", hdr, 72, 2, 128, 128, ecrc)
    hcrc = zlib.crc32(hdr[:92]) & 0xFFFFFFFF
    struct.pack_into("<I", hdr, 16, hcrc)
    raw[512:1024] = hdr

    raw[PART1_START * 512 : (PART1_START + PART1_SECS) * 512] = part1_img
    raw[PART2_START * 512 : (PART2_START + PART2_SECS) * 512] = part2_img
    path.write_bytes(raw)


def build_mbr_disk(path: Path) -> None:
    raw = bytearray(DISK_SECTORS * SECTOR_SIZE)
    raw[446 + 0] = 0x80
    raw[446 + 4] = 0x0C  # FAT32 LBA
    struct.pack_into("<II", raw, 446 + 8, PART1_START, PART1_SECS)
    raw[446 + 16 + 4] = 0x83  # Linux ext2
    struct.pack_into("<II", raw, 446 + 16 + 8, PART2_START, PART2_SECS)
    raw[510:512] = b"\x55\xaa"
    path.write_bytes(raw)


def verify_fat32_slice(slice_bytes: bytes, expected_files: dict[str, bytes]) -> None:
    if slice_bytes[510:512] != b"\x55\xaa":
        raise AssertionError("FAT32 boot signature corrupt")
    bps, spc, rsvd, nfats = struct.unpack_from("<HBHB", slice_bytes, 11)
    tot_sec, fat_sz = struct.unpack_from("<II", slice_bytes, 32)
    root_clus, fsi_sec = struct.unpack_from("<IH", slice_bytes, 44)
    if bps != 512 or nfats != 2 or root_clus < 2:
        raise AssertionError("unexpected FAT32 BPB geometry")
    fat1 = slice_bytes[rsvd * 512 : (rsvd + fat_sz) * 512]
    fat2 = slice_bytes[(rsvd + fat_sz) * 512 : (rsvd + 2 * fat_sz) * 512]
    if fat1 != fat2:
        raise AssertionError("FAT1 != FAT2 after guest mutations!")
    if fsi_sec != 0:
        fsi = slice_bytes[fsi_sec * 512 : (fsi_sec + 1) * 512]
        lead = struct.unpack_from("<I", fsi, 0)[0]
        struc = struct.unpack_from("<I", fsi, 484)[0]
        trail = struct.unpack_from("<I", fsi, 508)[0]
        if lead != 0x41615252 or struc != 0x61417272 or trail != 0xAA550000:
            raise AssertionError("FSInfo signatures corrupt")

    first_data = rsvd + nfats * fat_sz

    def read_chain(start_c: int) -> bytes:
        out = bytearray()
        c = start_c
        seen = set()
        while 2 <= c < 0x0FFFFFF8:
            if c in seen:
                raise AssertionError(f"circular FAT chain at cluster {c}")
            seen.add(c)
            off = (first_data + (c - 2) * spc) * 512
            out.extend(slice_bytes[off : off + spc * 512])
            c = struct.unpack_from("<I", fat1, c * 4)[0] & 0x0FFFFFFF
        return bytes(out)

    # Parse directory tree recursively (root + subdirectories) with LFN entries
    found: dict[str, bytes] = {}

    def walk_dir(dir_clus: int, prefix: str) -> None:
        raw_dir = read_chain(dir_clus)
        lfn_parts: dict[int, str] = {}
        lfn_cksum = -1
        for i in range(0, len(raw_dir), 32):
            de = raw_dir[i : i + 32]
            if de[0] == 0x00:
                break
            if de[0] == 0xE5:
                lfn_parts.clear()
                continue
            attr = de[11]
            if (attr & 0x3F) == 0x0F:
                seq = de[0] & 0x1F
                if de[0] & 0x40:
                    lfn_parts.clear()
                    lfn_cksum = de[13]
                offs = (1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30)
                chars = []
                for o in offs:
                    ch = struct.unpack_from("<H", de, o)[0]
                    if ch in (0x0000, 0xFFFF):
                        break
                    chars.append(chr(ch))
                lfn_parts[seq] = "".join(chars)
                continue
            if attr & 0x08:
                lfn_parts.clear()
                continue
            if lfn_parts and _lfn_checksum(de[0:11]) == lfn_cksum:
                name = "".join(lfn_parts[k] for k in sorted(lfn_parts))
            else:
                base = de[0:8].decode("ascii").rstrip()
                ext = de[8:11].decode("ascii").rstrip()
                name = f"{base}.{ext}" if ext else base
            lfn_parts.clear()
            if name in (".", ".."):
                continue
            fc = ((struct.unpack_from("<H", de, 20)[0] << 16) | struct.unpack_from("<H", de, 26)[0]) & 0x0FFFFFFF
            rel = f"{prefix}/{name}" if prefix else name
            if attr & 0x10:
                if fc >= 2:
                    walk_dir(fc, rel)
            else:
                sz = struct.unpack_from("<I", de, 28)[0]
                found[rel] = read_chain(fc)[:sz] if fc >= 2 else b""

    walk_dir(root_clus, "")

    for fname, exp in expected_files.items():
        if fname not in found:
            raise AssertionError(f"host FAT32 verifier missing LFN file {fname!r} (have {sorted(found)})")
        if found[fname] != exp:
            raise AssertionError(f"host FAT32 verifier content mismatch for {fname!r}")


def verify_ext2_slice(slice_bytes: bytes, label: str, expected_files: dict[str, bytes]) -> None:
    e2fsck = shutil.which("e2fsck") or "/usr/sbin/e2fsck"
    debugfs = shutil.which("debugfs") or "/usr/sbin/debugfs"
    with tempfile.NamedTemporaryFile(prefix=f"micros-verify-{label}-", delete=False) as tf:
        p = Path(tf.name)
    try:
        p.write_bytes(slice_bytes)
        if not os.access(e2fsck, os.X_OK):
            raise AssertionError(f"required host tool e2fsck not found/executable: {e2fsck}")
        res = subprocess.run(
            [e2fsck, "-fn", str(p)],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            check=False,
        )
        if res.returncode != 0:
            raise AssertionError(f"e2fsck -fn failed on {label} (rc={res.returncode}):\n{res.stdout}")
        if not os.access(debugfs, os.X_OK):
            raise AssertionError(f"required host tool debugfs not found/executable: {debugfs}")
        for fpath, exp in expected_files.items():
            res = subprocess.run(
                [debugfs, "-R", f"cat {fpath}", str(p)],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                check=False,
            )
            if res.returncode != 0 or res.stdout != exp:
                raise AssertionError(f"debugfs cat {fpath} mismatch on {label}")
    finally:
        p.unlink(missing_ok=True)


def run_boot(args, disk_gpt: Path, disk_mbr: Path, boot_num: int) -> int:
    probe_cmd = f"/sbin/storagetest boot{boot_num}"
    probe_pass = BOOT1_PASS if boot_num == 1 else BOOT2_PASS
    forbid_pass = BOOT2_PASS if boot_num == 1 else BOOT1_PASS

    argv = [
        "--qemu", args.qemu,
        "--kernel", str(args.kernel),
        "--virtio-blk-extra", str(disk_gpt),
        "--virtio-blk-extra", str(disk_mbr),
        "--marker", "MICROS_FDT_READY",
        "--marker", "MICROS_TRAP_READY",
        "--marker", probe_pass,
        "--marker", PASS_BANNER,
        "--forbid-marker", forbid_pass,
        "--serial-input-step-trigger", "micros$ ",
        "--serial-input-step-hex", (probe_cmd + "\r").encode("ascii").hex(),
        "--serial-input-step-trigger", "micros$ ",
        "--serial-input-step-hex", "exit\r".encode("ascii").hex(),
        "--exact-transcript-line", "MICROS_INIT_TEST_READY pid=1",
        "--exact-transcript-line", "micros shell 0.1.0",
        "--exact-transcript-line", "micros$ " + probe_cmd,
        "--exact-transcript-line", probe_pass,
        "--exact-transcript-line", "micros$ exit",
        "--exact-transcript-line", PASS_BANNER,
        "--report-transcript",
        "--require-fdt-events",
        "--require-fdt-reservations",
        "--require-trap-ready",
        "--require-frame-allocator-ready",
        "--require-mmu-ready",
        "--require-frame-ownership-ready",
        "--require-objects-ready",
        "--timeout", str(args.timeout),
    ]
    for marker in args.marker:
        argv.extend(["--marker", marker])
    return qemu_smoke_cli.main(argv)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--qemu",
        default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"),
    )
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--timeout", type=int, default=180)
    parser.add_argument("--marker", action="append", default=[])
    args = parser.parse_args(argv)

    with tempfile.TemporaryDirectory(prefix="micros-storage-gate-") as tmp:
        tmp_dir = Path(tmp)
        seed_e2_dir = tmp_dir / "e2seed"
        (seed_e2_dir / "sub").mkdir(parents=True)
        (seed_e2_dir / "host_seed.txt").write_text("hello-from-host-ext2\n", encoding="utf-8")
        (seed_e2_dir / "sub" / "nested.txt").write_text("host-nested-ext2\n", encoding="utf-8")

        part1_img = build_seeded_fat32_partition(
            PART1_SECS, "Host_Seed_LFN.txt", b"hello-from-host-fat32\n"
        )
        part2_img = build_seeded_ext2_partition(PART2_SECS * SECTOR_SIZE, seed_e2_dir)

        disk_gpt = tmp_dir / "disk_gpt.img"
        disk_mbr = tmp_dir / "disk_mbr.img"
        build_gpt_disk(disk_gpt, bytes(part1_img), part2_img)
        build_mbr_disk(disk_mbr)

        for boot_num in (1, 2):
            rc = run_boot(args, disk_gpt, disk_mbr, boot_num)
            if rc != 0:
                return rc

        # Post-reboot host-side interoperability verification
        try:
            gpt_raw = disk_gpt.read_bytes()
            mbr_raw = disk_mbr.read_bytes()
            expected_fat_big = bytes((i * 29 + 13) & 0xFF for i in range(9000))
            verify_fat32_slice(
                gpt_raw[PART1_START * 512 : (PART1_START + PART1_SECS) * 512],
                {
                    "Host_Seed_LFN.txt": b"hello-from-host-fat32\n",
                    "Guest_Boot1_Report.txt": b"guest-fat32-persisted\n",
                    "Sub_Dir/Nested_Payload.bin": expected_fat_big,
                },
            )
            verify_fat32_slice(
                mbr_raw[PART1_START * 512 : (PART1_START + PART1_SECS) * 512],
                {"Guest_Created_FAT32.txt": b"mkfs-vfat-on-guest-ok\n"},
            )
            expected_e2_big = bytes(((i * 19) ^ 0x6B) & 0xFF for i in range(20000))
            verify_ext2_slice(
                gpt_raw[PART2_START * 512 : (PART2_START + PART2_SECS) * 512],
                "gpt-vda2",
                {
                    "host_seed.txt": b"hello-from-host-ext2\n",
                    "sub/hard_indirect.bin": expected_e2_big,
                },
            )
            verify_ext2_slice(
                mbr_raw[PART2_START * 512 : (PART2_START + PART2_SECS) * 512],
                "mbr-vdb2",
                {"guest_ext2.txt": b"mkfs-ext2-on-guest-ok\n"},
            )
        except AssertionError as exc:
            print(f"not ok - host storage verification failed: {exc}", file=sys.stderr)
            return 1

    print("# host storage verification: PASS (GPT+MBR, FAT1==FAT2+LFN, e2fsck -fn 0 errors, debugfs verified)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

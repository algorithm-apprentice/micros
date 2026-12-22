#!/usr/bin/env -S python3.15 -E -S -B

"""Drive the two-boot 4-hart native Linux ext2 root filesystem gate (Milestone 19.1b)."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import qemu_smoke_cli
from tools.run_qemu_blk_reboot import build_smoke_argv


PASS = "MICROS_FULL_OS_TEST_PASS init=production shell=foreground resources=baseline"
LONG_NAME_255 = "E" + ("x" * 253) + "Z"
LONG_PAYLOAD = b"EXT2_ROOT_255_PERSIST\n"
SLOW_TARGET = "/" + ("s" * 139)


def verify_host_ext2(disk: Path, expected_files: dict[str, bytes]) -> None:
    e2fsck = shutil.which("e2fsck") or "/usr/sbin/e2fsck"
    debugfs = shutil.which("debugfs") or "/usr/sbin/debugfs"
    if not os.access(e2fsck, os.X_OK):
        raise RuntimeError(f"required host tool e2fsck unavailable: {e2fsck}")
    if not os.access(debugfs, os.X_OK):
        raise RuntimeError(f"required host tool debugfs unavailable: {debugfs}")
    res = subprocess.run(
        [e2fsck, "-fn", str(disk)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=False,
    )
    if res.returncode != 0:
        raise RuntimeError(f"e2fsck -fn failed (rc={res.returncode}):\n{res.stdout}")
    for fpath, expected in expected_files.items():
        cat = subprocess.run(
            [debugfs, "-R", f"cat {fpath}", str(disk)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False,
        )
        if cat.returncode != 0 or cat.stdout != expected:
            raise RuntimeError(
                f"debugfs cat {fpath!r} mismatch (rc={cat.returncode}, got={cat.stdout!r}, exp={expected!r})"
            )


def _boot_commands(
    boot_number: int, *, nvme: bool = False, ahci: bool = False, sifive_u: bool = False
) -> tuple[tuple[str, tuple[str, ...]], ...]:
    if boot_number == 1:
        cmds: list[tuple[str, tuple[str, ...]]] = [
            # 1. Verify /proc/mounts reports native ext2 root + /etc/fstab /run tmpfs
            (
                "head -n 1 /proc/mounts && grep -q '^ext2 / ext2 rw 0 0$' /proc/mounts && echo E2_MNT_OK",
                ("ext2 / ext2 rw 0 0", "E2_MNT_OK"),
            ),
            # 2. 255-byte filename create/write/read/ls on ext2 root + 256-byte rejection
            (
                "N=$(awk 'BEGIN{s=\"E\";for(i=1;i<254;i++)s=s \"x\";print s \"Z\"}'); cd /persist && printf 'EXT2_ROOT_255_PERSIST\\n' > \"$N\" && cat \"$N\" && ls | awk 'length==255&&/^E.*Z$/{ok=1}END{exit !ok}' && echo E2_255_OK",
                ("EXT2_ROOT_255_PERSIST", "E2_255_OK"),
            ),
            (
                "N=$(awk 'BEGIN{s=\"E\";for(i=1;i<254;i++)s=s \"x\";print s \"Z\"}'); cd /persist && { touch \"${N}X\" 2>/dev/null || echo E2_256_REJ; }",
                ("E2_256_REJ",),
            ),
            # 3. Simultaneous multi-file inode burst on ext2 root (1050 files on DMA VirtIO/NVMe; 64 files on PIO SPI-SD)
            (
                (
                    "mkdir /persist/ib && awk 'BEGIN{for(i=0;i<64;i++){f=sprintf(\"/persist/ib/f%04d\",i);print i>f;close(f)}}' && cat /persist/ib/f0063 && ls /persist/ib | wc -l | tr -d ' ' && rm -rf /persist/ib && echo E2_INO_OK",
                    ("63", "64", "E2_INO_OK"),
                )
                if sifive_u
                else (
                    "mkdir /persist/ib && awk 'BEGIN{for(i=0;i<1050;i++){f=sprintf(\"/persist/ib/f%04d\",i);print i>f;close(f)}}' && cat /persist/ib/f1049 && ls /persist/ib | wc -l | tr -d ' ' && rm -rf /persist/ib && echo E2_INO_OK",
                    ("1049", "1050", "E2_INO_OK"),
                )
            ),
            # 4. Hardlinks, fast + slow symlinks, cross-dir directory mv, chmod, truncate
            (
                "printf 'HL_DATA\\n' > /persist/hl_a && ln /persist/hl_a /persist/hl_b && rm /persist/hl_a && cat /persist/hl_b && echo E2_HL_OK",
                ("HL_DATA", "E2_HL_OK"),
            ),
            (
                "ST=$(awk 'BEGIN{s=\"/\";for(i=0;i<139;i++)s=s \"s\";print s}'); ln -s fast_t /persist/sfast && ln -s \"$ST\" /persist/sslow && readlink /persist/sfast && [ \"$(readlink /persist/sslow)\" = \"$ST\" ] && echo E2_SYM_OK",
                ("fast_t", "E2_SYM_OK"),
            ),
            (
                "mkdir -p /persist/mv_a/sub /persist/mv_b && mv /persist/mv_a/sub /persist/mv_b/sub2 && [ -d /persist/mv_b/sub2 ] && rmdir /persist/mv_b/sub2 /persist/mv_b /persist/mv_a && echo E2_MV_OK",
                ("E2_MV_OK",),
            ),
            # 5. VM swap on 4 KiB ext2 root + RS live crash recovery with active swap + clean swapoff
            (
                "dd if=/dev/zero of=/persist/e2swp bs=4096 count=16 2>/dev/null && chmod 600 /persist/e2swp && mkswap /persist/e2swp >/dev/null && swapon /persist/e2swp && echo E2_SWP_OK",
                ("E2_SWP_OK",),
            ),
            (
                "echo 'PRE_CRASH' > /persist/rec.txt && echo 'crash mfs' > /proc/service_ctl && /sbin/service status mfs | grep -q restarts=1/4 && echo E2_CRASH_OK",
                ("E2_CRASH_OK",),
            ),
        ]
        if nvme:
            # Verify live NVMe BLK hardware-fault crash recovery (kernel CC=0 quiesce + warm BAR0 reuse + RS reincarnation).
            cmds.append((
                "echo 'crash blk' > /proc/service_ctl && /sbin/service status blk | grep -q restarts=1/4 && echo E2_NVME_BLK_CRASH_OK",
                ("E2_NVME_BLK_CRASH_OK",),
            ))
        if ahci:
            # Verify simultaneous PCIe AHCI SATA + Intel e1000 GbE + xHCI USB 3.0 delegation & SEF Live Update (ADR-0271).
            cmds.extend((
                (
                    "while ! ifconfig eth0 | grep -q '10\\.0\\.2\\.16'; do :; done && ifconfig eth0 | grep -q '52:54:00:12:34:56' && echo E1000_IF_OK",
                    ("E1000_IF_OK",),
                ),
                (
                    "ping -q -c 2 10.0.2.2 >/dev/null && ping -q -6 -c 2 fd00::2 >/dev/null && echo E1000_PING_OK",
                    ("E1000_PING_OK",),
                ),
                (
                    'host peer.micros.test | grep -q "10\\.0\\.2\\.2" && echo "hello-e1000" | nc 10.0.2.2 8080 && httpget http://10.0.2.2/hello',
                    ("HELLO-E1000", "hello from micros"),
                ),
                (
                    "echo 'crash blk' > /proc/service_ctl && /sbin/service status blk | grep -q restarts=1/4 && echo AHCI_BLK_CRASH_OK",
                    ("AHCI_BLK_CRASH_OK",),
                ),
                (
                    'echo crash > /proc/net/ctl && /sbin/service status net | grep -q restarts=1/4 && while ! ifconfig eth0 | grep -q "10\\.0\\.2\\.16"; do :; done && ping -q -c 2 10.0.2.2 >/dev/null && echo "e1k-rec" | nc 10.0.2.2 8080 && echo E1000_CRASH_OK',
                    ("E1K-REC", "E1000_CRASH_OK"),
                ),
                (
                    'PB=$(awk \'/^pcie/{sub(/base=/,"",$4);sub(/size=/,"",$5);print $4":"$5}\' /proc/platform); /sbin/service up -r 2 -M $PB pci /sbin/pcid -P /tmp/p.p -S /tmp/p.s >/dev/null && while [ ! -f /tmp/p.p ]; do :; done && echo PCI_UP_OK',
                    ("PCI_UP_OK",),
                ),
                (
                    'XB=$(/sbin/lspci -n | awk \'/0c03:/{print $1; exit}\'); OUT=$(/sbin/lspci --enable-bar0 "$XB"); XM=$(echo "$OUT" | awk \'{sub(/bar0=/,"",$3);sub(/size=/,"",$4);print $3":"$4}\'); echo "$OUT" | grep -q "size=0x4000" && echo XHCI_BAR_OK',
                    ("XHCI_BAR_OK",),
                ),
                (
                    '/sbin/service up -r 2 -M $XM:0x40:0 -D 10 xhci /sbin/xhcid -b "$XB" -P /tmp/x.p -S /tmp/x.s >/dev/null && while [ ! -f /tmp/x.p ]; do :; done && /sbin/lspci -v | grep -q "Driver in use: xhcid" && echo XHCI_UP_OK',
                    ("XHCI_UP_OK",),
                ),
                (
                    'useradd -m u1 && /sbin/lsusb -v | grep -q "46f4:0001" && su u1 -c "/sbin/lsusb" | grep -q "0627:0001" && su u1 -c "/sbin/lsusb --rescan" 2>&1 | grep -q "rescan failed (-1)" && echo XHCI_PERM_OK',
                    ("XHCI_PERM_OK",),
                ),
                (
                    '/sbin/lsusb --rescan | grep -q "2 device" && userdel -r u1 && echo XHCI_ENUM_OK',
                    ("XHCI_ENUM_OK",),
                ),
                (
                    'rm -f /tmp/x.p; /sbin/service update xhci /sbin/xhcid -b "$XB" -P /tmp/x.p -S /tmp/x.s | grep -q updates=1 && while [ ! -f /tmp/x.p ]; do :; done && /sbin/lsusb --stats | grep -q lu_transfers=1 && echo XHCI_LU_OK',
                    ("XHCI_LU_OK",),
                ),
                (
                    '/sbin/service down xhci >/dev/null && /sbin/service down pci >/dev/null && rm -f /tmp/x.p /tmp/x.s /tmp/p.p /tmp/p.s /var/run/usb.sock /var/run/pci.sock && echo XHCI_DN_OK',
                    ("XHCI_DN_OK",),
                ),
            ))
        if sifive_u:
            # Verify Cadence GEM (cdns,macb) Ethernet over PLIC IRQ 53 + live RS crash recovery of SPI-SD BLK and GEM NET.
            cmds.extend((
                (
                    "ifconfig eth0 | grep -q '52:54:00:12:34:56' && ifconfig eth0 | grep -q '10\\.0\\.2\\.16' && echo GEM_IF_OK",
                    ("GEM_IF_OK",),
                ),
                (
                    "ping -q -c 2 10.0.2.2 >/dev/null && ping -q -6 -c 2 fd00::2 >/dev/null && echo GEM_PING_OK",
                    ("GEM_PING_OK",),
                ),
                (
                    'host peer.micros.test | grep -q "10\\.0\\.2\\.2" && echo "hello-gem" | nc 10.0.2.2 8080 && httpget http://10.0.2.2/hello',
                    ("HELLO-GEM", "hello from micros"),
                ),
                (
                    "echo 'crash blk' > /proc/service_ctl && /sbin/service status blk | grep -q restarts=1/4 && echo SPI_BLK_CRASH_OK",
                    ("SPI_BLK_CRASH_OK",),
                ),
                (
                    'echo crash > /proc/net/ctl && /sbin/service status net | grep -q restarts=1/4 && ping -q -c 1 10.0.2.2 >/dev/null && echo "gem-rec" | nc 10.0.2.2 8080 && echo GEM_CRASH_OK',
                    ("GEM-REC", "GEM_CRASH_OK"),
                ),
            ))
        cmds.extend((
            (
                "grep -q PRE_CRASH /persist/rec.txt && echo 'POST_CRASH' >> /persist/rec.txt && swapoff /persist/e2swp && rm -f /persist/e2swp && echo E2_REC_OK",
                ("E2_REC_OK",),
            ),
            # 6. Clean unmount /run + exit (verifies resources=baseline)
            ("umount /run && echo RUN_UM_OK", ("RUN_UM_OK",)),
            ("exit", (PASS,)),
        ))
        return tuple(cmds)
    cmds2: list[tuple[str, tuple[str, ...]]] = [
        (
            "head -n 1 /proc/mounts && grep -q '^ext2 / ext2 rw 0 0$' /proc/mounts && echo E2_B2_MNT_OK",
            ("ext2 / ext2 rw 0 0", "E2_B2_MNT_OK"),
        ),
        (
            "N=$(awk 'BEGIN{s=\"E\";for(i=1;i<254;i++)s=s \"x\";print s \"Z\"}'); cd /persist && cat \"$N\" && cat /persist/hl_b && readlink /persist/sfast && echo E2_B2_PERSIST_OK",
            ("EXT2_ROOT_255_PERSIST", "HL_DATA", "fast_t", "E2_B2_PERSIST_OK"),
        ),
        (
            "ST=$(awk 'BEGIN{s=\"/\";for(i=0;i<139;i++)s=s \"s\";print s}'); [ \"$(readlink /persist/sslow)\" = \"$ST\" ] && grep -q POST_CRASH /persist/rec.txt && echo E2_B2_REC_OK",
            ("E2_B2_REC_OK",),
        ),
    ]
    if ahci:
        cmds2.append((
            'while ! ifconfig eth0 | grep -q "10\\.0\\.2\\.16"; do :; done && ping -q -c 2 10.0.2.2 >/dev/null && echo E1000_B2_OK',
            ("E1000_B2_OK",),
        ))
    if sifive_u:
        cmds2.append((
            "ping -q -c 1 10.0.2.2 >/dev/null && echo GEM_B2_OK",
            ("GEM_B2_OK",),
        ))
    cmds2.extend((
        ("umount /run && echo RUN_UM_OK", ("RUN_UM_OK",)),
        ("exit", (PASS,)),
    ))
    return tuple(cmds2)


def run_boot(
    args, disk: Path, extra_disk: Path, usb_disk: Path, share_dir: Path, *, boot_number: int
) -> int:
    if args.nvme:
        argv = [
            "--qemu", args.qemu,
            "--kernel", str(args.kernel),
            "--nvme-drive", str(disk),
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
        argv.extend(["--marker", PASS])
        argv.extend((
            "--memory", "256M",
            "--smp", "4",
            "--virtio-net", "peer",
            "--virtio-rng",
            "--virtio-9p", f"hostshare:{share_dir}",
            "--report-transcript",
        ))
    elif args.ahci:
        argv = [
            "--qemu", args.qemu,
            "--kernel", str(args.kernel),
            "--ahci-drive", str(disk),
            "--xhci-usb-drive", str(usb_disk),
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
        argv.extend(["--marker", PASS])
        argv.extend((
            "--memory", "256M",
            "--smp", "4",
            "--e1000-net", "peer",
            "--report-transcript",
        ))
    elif args.sifive_u:
        argv = [
            "--qemu", args.qemu,
            "--machine", "sifive_u",
            "--kernel", str(args.kernel),
            "--sd-drive", str(disk),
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
        argv.extend(["--marker", PASS])
        argv.extend((
            "--memory", "512M",
            "--smp", "5",
            "--gem-net", "peer",
            "--report-transcript",
        ))
    else:
        argv = build_smoke_argv(args, disk, PASS)
        argv.extend((
            "--memory", "256M",
            "--smp", "4",
            "--virtio-blk-extra", str(extra_disk),
            "--virtio-net", "peer",
            "--virtio-rng",
            "--virtio-9p", f"hostshare:{share_dir}",
            "--report-transcript",
        ))
    argv.extend(("--exact-transcript-line", "MICROS_INIT_TEST_READY pid=1"))
    for command, lines in _boot_commands(
        boot_number, nvme=args.nvme, ahci=args.ahci, sifive_u=args.sifive_u
    ):
        if len(command.encode("ascii")) > 254:
            raise ValueError(f"command exceeds 254-byte canonical TTY limit: {len(command)}")
        argv.extend((
            "--serial-input-step-trigger", "# ",
            "--serial-input-step-hex", (command + "\r").encode("ascii").hex(),
            "--exact-transcript-line", "# " + command,
        ))
        for line in lines:
            argv.append(f"--exact-transcript-line={line}")
    return qemu_smoke_cli.main(argv)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"))
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--os-image", required=True, type=Path, help="Standalone NetBSD 10 native ext2 OS root image")
    parser.add_argument("--nvme", action="store_true", help="Attach root ext2 disk via PCIe NVMe instead of VirtIO-Blk")
    parser.add_argument("--ahci", action="store_true", help="Boot zero-VirtIO PCIe full OS on QEMU virt (AHCI SATA + Intel e1000 + xHCI USB)")
    parser.add_argument("--sifive-u", action="store_true", help="Boot zero-VirtIO full OS on QEMU sifive_u (SPI-SD + Cadence GEM)")
    parser.add_argument("--timeout", type=int, default=300)
    parser.add_argument("--marker", action="append", default=[])
    args = parser.parse_args(argv)
    if sum(bool(x) for x in (args.nvme, args.ahci, args.sifive_u)) > 1:
        parser.error("--nvme, --ahci, and --sifive-u are mutually exclusive")

    with tempfile.TemporaryDirectory(prefix="micros-ext2-root-") as tmp:
        root_tmp = Path(tmp)
        disk = root_tmp / "ext2-root.img"
        shutil.copyfile(args.os_image, disk)

        extra_disk = root_tmp / "secondary.img"
        extra_raw = bytearray(512 * 1024)
        extra_raw[446 + 4] = 0x83
        extra_raw[446 + 8 : 446 + 12] = (64).to_bytes(4, "little")
        extra_raw[446 + 12 : 446 + 16] = (512).to_bytes(4, "little")
        extra_raw[510:512] = b"\x55\xaa"
        extra_disk.write_bytes(extra_raw)

        usb_disk = root_tmp / "usb-storage.img"
        usb_disk.write_bytes(b"\x00" * (256 * 1024))

        share_dir = root_tmp / "share9p"
        share_dir.mkdir(parents=True, exist_ok=True)
        (share_dir / "host_seed.txt").write_text("ext2-root-9p\n", encoding="utf-8")

        expected = {
            f"/persist/{LONG_NAME_255}": LONG_PAYLOAD,
            "/persist/hl_b": b"HL_DATA\n",
            "/persist/rec.txt": b"PRE_CRASH\nPOST_CRASH\n",
        }

        status = run_boot(args, disk, extra_disk, usb_disk, share_dir, boot_number=1)
        if status != 0:
            return status
        verify_host_ext2(disk, expected)
        print("# host ext2 verification (after Boot 1): PASS (e2fsck -fn 0 errors, debugfs 255-byte name verified)")

        status = run_boot(args, disk, extra_disk, usb_disk, share_dir, boot_number=2)
        if status != 0:
            return status
        verify_host_ext2(disk, expected)
        print("# host ext2 verification (after Boot 2): PASS (e2fsck -fn 0 errors, debugfs verified)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

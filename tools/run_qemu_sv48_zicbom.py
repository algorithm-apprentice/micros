#!/usr/bin/env -S python3.15 -E -S -B
"""4-hart QEMU E2E gate for runtime-adaptive Sv48 paging and Zicbom DMA cache maintenance (M26.1 / ADR-0275)."""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools.run_qemu_ext2_root import PASS, verify_host_ext2
from tools.run_qemu_userfs import SerialSession


def _run_session(
    *,
    qemu: str,
    kernel: Path,
    disk: Path,
    cpu: str,
    use_nvme: bool,
    timeout: int,
    expected_mmu_mode: str,
    markers: list[str],
    commands: tuple[tuple[str, tuple[str, ...]], ...],
) -> None:
    cmd = [
        qemu,
        "-machine", "virt,aia=none",
        "-cpu", cpu,
        "-smp", "4",
        "-m", "256M",
        "-display", "none",
        "-monitor", "none",
        "-serial", "stdio",
        "-nic", "none",
        "-bios", "default",
        "-kernel", str(kernel),
        "-no-reboot",
        "-drive", f"file={disk},if=none,format=raw,id=hd0",
    ]
    if use_nvme:
        cmd.extend(["-device", "nvme,drive=hd0,serial=micros-sv48-cbom"])
    else:
        cmd.extend([
            "-global", "virtio-mmio.force-legacy=false",
            "-device", "virtio-blk-device,drive=hd0",
        ])

    deadline = time.monotonic() + timeout
    proc = subprocess.Popen(
        cmd,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    sess = SerialSession(proc, deadline)
    try:
        boot_needles = (
            tuple(markers)
            + (
                f"MICROS_MMU_READY mode={expected_mmu_mode} ",
                "MICROS_SMP_READY harts=0x0000000000000004 online=0x0000000000000004",
                "MICROS_INIT_TEST_READY pid=1",
                "# ",
            )
        )
        sess.wait_substrings(boot_needles, 0)
        sess.send_cmd("PS1='micros''# '", ())
        for command, expect in commands:
            sess.send_cmd(command, expect)
        sess.send_cmd("umount /run && echo RUN_UM_OK", ("RUN_UM_OK",))
        assert proc.stdin is not None
        proc.stdin.write(b"exit\r")
        proc.stdin.flush()
        sess.wait_substrings((PASS,), len(sess.transcript))
        proc.wait(timeout=max(5.0, deadline - time.monotonic()))
        if proc.returncode != 0:
            raise RuntimeError(f"QEMU exited with code {proc.returncode}")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"))
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--os-image", required=True, type=Path)
    parser.add_argument("--timeout", type=int, default=240)
    parser.add_argument("--marker", action="append", default=[])
    args = parser.parse_args(argv)

    with tempfile.TemporaryDirectory(prefix="micros-sv48-zicbom-") as tmp_str:
        tmp = Path(tmp_str)
        disk_sv48 = tmp / "root-sv48-nvme.ext2.img"
        disk_sv39 = tmp / "root-sv39-virtio.ext2.img"
        shutil.copy2(args.os_image, disk_sv48)
        shutil.copy2(args.os_image, disk_sv39)

        # Boot 1: 4-hart Sv48 + Zicbom (64-byte CBOM) + PCIe NVMe DMA root.
        _run_session(
            qemu=args.qemu,
            kernel=args.kernel.resolve(),
            disk=disk_sv48,
            cpu="rv64,sv48=on,zicbom=on,cbom_blocksize=64",
            use_nvme=True,
            timeout=args.timeout,
            expected_mmu_mode="sv48",
            markers=args.marker,
            commands=(
                (
                    "grep -E '^(mmu_mode|cbom_block_size)' /proc/platform && echo PLAT_SV48_OK",
                    (
                        "mmu_mode\t: sv48",
                        "cbom_block_size\t: 64",
                        "PLAT_SV48_OK",
                    ),
                ),
                # Heavy multi-block NVMe write + read + SHA-256 exercising Zicbom DMA sync.
                (
                    "awk 'BEGIN{for(i=0;i<512;i++)printf \"SV48_ZICBOM_LINE_%04d_0123456789abcdef\\n\",i}' "
                    "> /persist/cbom_blob.txt && sha256sum /persist/cbom_blob.txt > /persist/cbom.sha && "
                    "sync && echo NVME_CBOM_B1_OK",
                    ("NVME_CBOM_B1_OK",),
                ),
                (
                    "printf 'SV48_ZICBOM_PERSIST\\n' > /persist/sv48_ok.txt && sync && echo SV48_MARK_OK",
                    ("SV48_MARK_OK",),
                ),
            ),
        )
        verify_host_ext2(disk_sv48, {"/persist/sv48_ok.txt": b"SV48_ZICBOM_PERSIST\n"})
        print("# boot 1 (4-hart Sv48 + Zicbom 64B + NVMe DMA): PASS (e2fsck -fn 0 errors)")

        # Boot 2: Cold reboot on Sv48 + Zicbom + NVMe verifying intact DMA-synced ext2 data.
        _run_session(
            qemu=args.qemu,
            kernel=args.kernel.resolve(),
            disk=disk_sv48,
            cpu="rv64,sv48=on,zicbom=on,cbom_blocksize=64",
            use_nvme=True,
            timeout=args.timeout,
            expected_mmu_mode="sv48",
            markers=args.marker,
            commands=(
                (
                    "cat /persist/sv48_ok.txt && sha256sum /persist/cbom_blob.txt > /tmp/cbom2.sha && "
                    "cmp /persist/cbom.sha /tmp/cbom2.sha && rm -f /tmp/cbom2.sha && echo NVME_CBOM_B2_OK",
                    ("SV48_ZICBOM_PERSIST", "NVME_CBOM_B2_OK"),
                ),
            ),
        )
        verify_host_ext2(disk_sv48, {"/persist/sv48_ok.txt": b"SV48_ZICBOM_PERSIST\n"})
        print("# boot 2 (4-hart Sv48 + Zicbom 64B cold reboot): PASS (e2fsck -fn 0 errors)")

        # Boot 3: Explicit runtime fallback to Sv39 + coherent DMA (-cpu rv64,sv48=off,zicbom=off).
        _run_session(
            qemu=args.qemu,
            kernel=args.kernel.resolve(),
            disk=disk_sv39,
            cpu="rv64,sv48=off,zicbom=off",
            use_nvme=False,
            timeout=args.timeout,
            expected_mmu_mode="sv39",
            markers=args.marker,
            commands=(
                (
                    "grep -E '^(mmu_mode|cbom_block_size)' /proc/platform && "
                    "printf 'SV39_FALLBACK_OK\\n' > /persist/sv39_ok.txt && sync && echo SV39_FB_DONE",
                    (
                        "mmu_mode\t: sv39",
                        "cbom_block_size\t: 0",
                        "SV39_FB_DONE",
                    ),
                ),
            ),
        )
        verify_host_ext2(disk_sv39, {"/persist/sv39_ok.txt": b"SV39_FALLBACK_OK\n"})
        print("# boot 3 (4-hart Sv39 fallback + zicbom=off): PASS (e2fsck -fn 0 errors)")

    print("TAP version 13\nok 1 - Sv48 + Zicbom DMA and Sv39 fallback verified")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

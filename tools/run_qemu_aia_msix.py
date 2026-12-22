#!/usr/bin/env -S python3.15 -E -S -B
"""4-hart QEMU E2E gate for RISC-V AIA (APLIC + IMSIC) and PCIe MSI-X (ADR-0276)."""

from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools.run_qemu_ext2_root import PASS, verify_host_ext2
from tools.run_qemu_userfs import SerialSession

MSI_DELIVERED_RE = re.compile(r"msi_active=(\d+)\s+msi_delivered=(\d+)")
BOOT_HART_RE = re.compile(r"^boot_hart\t:\s+(\d+)\r?$", re.MULTILINE)
CPU_STAT_RE = re.compile(r"^cpu(\d+)\s+\d+\s+\d+\s+\d+\s+\d+\s+\d+\s+(\d+)\s+\d+\r?$", re.MULTILINE)


def _run_aia_session(
    *,
    qemu: str,
    kernel: Path,
    disk: Path,
    timeout: int,
    markers: list[str],
    commands: list[tuple[str, tuple[str, ...]]],
) -> str:
    cmd = [
        qemu,
        "-machine", "virt,aia=aplic-imsic",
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
        "-device", "nvme,drive=hd0,serial=micros-aia-msix",
    ]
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
                "MICROS_MMU_READY mode=sv48 ",
                "MICROS_SMP_READY harts=0x0000000000000004 online=0x0000000000000004",
                "MICROS_INIT_TEST_READY pid=1",
                "# ",
            )
        )
        sess.wait_substrings(boot_needles, 0)
        sess.send_cmd("PS1='micros''# '", ())
        for line, expected in commands:
            sess.send_cmd(line, expected)
        sess.send_cmd("umount /run && echo RUN_UM_OK", ("RUN_UM_OK",))
        assert proc.stdin is not None
        proc.stdin.write(b"exit\r")
        proc.stdin.flush()
        sess.wait_substrings((PASS,), len(sess.transcript))
        proc.wait(timeout=max(5.0, deadline - time.monotonic()))
        if proc.returncode != 0:
            raise RuntimeError(f"QEMU exited with code {proc.returncode}")
        return sess.transcript.decode("utf-8", "replace")
    except Exception as exc:
        tail = sess.transcript.decode("utf-8", "replace")[-6000:]
        raise RuntimeError(f"{exc}\n--- transcript tail ---\n{tail}") from exc
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=10)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--qemu", required=True)
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--os-image", required=True)
    ap.add_argument("--marker", action="append", default=[])
    ap.add_argument("--timeout", type=int, default=180)
    args = ap.parse_args()

    with tempfile.TemporaryDirectory(prefix="micros-aia-msix-") as td:
        disk = Path(td) / "root.ext2.img"
        shutil.copyfile(args.os_image, disk)

        # Boot 1: 4-hart AIA (APLIC+IMSIC) + PCIe NVMe MSI-X + secondary-hart delivery + BLK crash recovery
        boot1_cmds = [
            (
                "cat /proc/platform",
                (
                    "irq_controller\t: aia-aplic-imsic",
                    "aplic\t\t: base=0x0d000000 size=0x00008000 sources=96",
                ),
            ),
            (
                "mkdir -p /var/tmp && dd if=/dev/urandom bs=4096 count=4 of=/var/tmp/aia1.bin 2>/dev/null",
                (),
            ),
            (
                "sync && sha256sum /var/tmp/aia1.bin && echo PRE_IO_OK",
                ("PRE_IO_OK",),
            ),
            (
                "grep msi_delivered /proc/platform && cat /proc/stat && echo STAT_OK",
                ("STAT_OK",),
            ),
            (
                "echo 'crash blk' > /proc/service_ctl && /sbin/service status blk | grep -q restarts=1/4 && echo BLK_CRASH_OK",
                ("BLK_CRASH_OK",),
            ),
            (
                "dd if=/dev/urandom bs=4096 count=4 of=/var/tmp/aia2.bin 2>/dev/null && sync",
                (),
            ),
            (
                "sha256sum /var/tmp/aia2.bin && grep msi_delivered /proc/platform && echo POST_OK",
                ("POST_OK",),
            ),
        ]
        log1 = _run_aia_session(
            qemu=args.qemu,
            kernel=Path(args.kernel),
            disk=disk,
            timeout=args.timeout,
            markers=args.marker,
            commands=boot1_cmds,
        )
        if "imsic\t\t: base=0x28000000 size=0x00004000 ids=255 msi_active=1" not in log1:
            raise RuntimeError(f"missing expected imsic line in boot 1\n{log1}")
        msi_samples = [(int(m.group(1)), int(m.group(2))) for m in MSI_DELIVERED_RE.finditer(log1)]
        if len(msi_samples) < 3:
            raise RuntimeError(f"expected >= 3 msi_delivered samples in boot 1, got {msi_samples}")
        (a0, d0), (a1, d1), (a2, d2) = msi_samples[0], msi_samples[1], msi_samples[-1]
        if a0 != 1 or a1 != 1 or a2 != 1 or not (d0 > 0 and d1 > d0 and d2 > d1):
            raise RuntimeError(
                f"expected strictly increasing live PCIe MSI-X deliveries across IO & crash recovery, "
                f"got samples={msi_samples}"
            )
        boot_hart_match = BOOT_HART_RE.search(log1)
        if boot_hart_match is None:
            raise RuntimeError(f"missing boot_hart in /proc/platform\n{log1}")
        boot_hart = int(boot_hart_match.group(1))
        sec_ext_irqs = sum(
            int(m.group(2))
            for m in CPU_STAT_RE.finditer(log1)
            if int(m.group(1)) != boot_hart
        )
        if sec_ext_irqs <= 0:
            raise RuntimeError(
                f"expected non-boot hart (hart != {boot_hart}) ext_irqs > 0 for MSI-X\n{log1}"
            )
        verify_host_ext2(disk, {})
        print(
            f"# boot 1 (4-hart AIA APLIC+IMSIC + NVMe MSI-X + BLK recovery): PASS "
            f"(msi_delivered={d0}->{d1}->{d2}, secondary_ext_irqs={sec_ext_irqs}, e2fsck 0 errors)"
        )

        # Boot 2: Cold reboot verifying persisted NVMe ext2 payloads and fresh MSI-X delivery
        boot2_cmds = [
            (
                "cat /proc/platform",
                (
                    "irq_controller\t: aia-aplic-imsic",
                    "aplic\t\t: base=0x0d000000 size=0x00008000 sources=96",
                ),
            ),
            (
                "sha256sum /var/tmp/aia1.bin /var/tmp/aia2.bin && rm -f /var/tmp/aia1.bin /var/tmp/aia2.bin",
                (),
            ),
            (
                "sync && echo REBOOT_OK",
                ("REBOOT_OK",),
            ),
        ]
        log2 = _run_aia_session(
            qemu=args.qemu,
            kernel=Path(args.kernel),
            disk=disk,
            timeout=args.timeout,
            markers=args.marker,
            commands=boot2_cmds,
        )
        # Verify both persisted SHA-256 digests match Boot 1 bit-for-bit
        sha_re = re.compile(r"([0-9a-f]{64})\s+/var/tmp/(aia[12]\.bin)")
        digests1 = {m.group(2): m.group(1) for m in sha_re.finditer(log1)}
        digests2 = {m.group(2): m.group(1) for m in sha_re.finditer(log2)}
        if (
            set(digests1.keys()) != {"aia1.bin", "aia2.bin"}
            or digests1 != digests2
        ):
            raise RuntimeError(f"SHA-256 mismatch across reboot: boot1={digests1} boot2={digests2}")
        msi2 = [(int(m.group(1)), int(m.group(2))) for m in MSI_DELIVERED_RE.finditer(log2)]
        if not msi2 or msi2[0][0] != 1 or msi2[0][1] <= 0:
            raise RuntimeError(f"expected live MSI-X on cold reboot, got {msi2}")
        verify_host_ext2(disk, {})
        print(
            f"# boot 2 (4-hart AIA cold reboot): PASS (msi_delivered={msi2[0][1]}, SHA-256 exact, e2fsck 0 errors)"
        )

    print("TAP version 13")
    print("ok 1 - RISC-V AIA (APLIC+IMSIC) and PCIe MSI-X verified")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

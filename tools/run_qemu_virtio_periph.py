#!/usr/bin/env -S python3.15 -E -S -B

"""Drive the RISC-V64 QEMU VirtIO-RNG, VirtIO-9p (9P2000.L), and /proc/platform integration gate."""

import argparse
import os
from pathlib import Path
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import qemu_smoke_cli


PASS_BANNER = (
    "MICROS_VIRTIO_PERIPH_TEST_PASS init=production shell=foreground resources=baseline"
)
PROBE_PASS = "MICROS_VIRTIO_PERIPH_PROBE_PASS"


def verify_host_share(share_dir: Path) -> None:
    guest_file = share_dir / "guest_write.txt"
    if not guest_file.is_file():
        raise AssertionError("host share missing guest_write.txt created over 9P2000.L")
    content = guest_file.read_text(encoding="utf-8")
    if content != "guest-wrote-via-9p2000L\n":
        raise AssertionError(f"unexpected guest_write.txt content: {content!r}")
    mode = guest_file.stat().st_mode & 0o777
    if mode != 0o600:
        raise AssertionError(f"expected guest_write.txt mode 0600, observed {oct(mode)}")

    nested = share_dir / "sub" / "nested.txt"
    if not nested.is_file() or nested.read_text(encoding="utf-8") != "nested-ok\n":
        raise AssertionError("host share missing expected sub/nested.txt content")

    link = share_dir / "seed.lnk"
    if not link.is_symlink() or os.readlink(link) != "host_seed.txt":
        raise AssertionError("host share missing expected seed.lnk -> host_seed.txt symlink")

    for removed in ("temp.txt", "temp2.txt", "ro_deny"):
        if (share_dir / removed).exists() or (share_dir / removed).is_symlink():
            raise AssertionError(f"unexpected leftover entry in host share: {removed}")


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--qemu",
        default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"),
    )
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--timeout", type=int, default=120)
    parser.add_argument("--marker", action="append", default=[])
    args = parser.parse_args(argv)

    with tempfile.TemporaryDirectory(prefix="micros-9p-share-") as tmp:
        share_dir = Path(tmp)
        (share_dir / "host_seed.txt").write_text("hello-from-host-9p\n", encoding="utf-8")

        smoke_argv = [
            "--qemu", args.qemu,
            "--kernel", str(args.kernel),
            "--virtio-rng",
            "--virtio-9p", f"hostshare:{share_dir}",
            "--marker", "MICROS_FDT_READY",
            "--marker", "MICROS_TRAP_READY",
            "--marker", PROBE_PASS,
            "--marker", PASS_BANNER,
            "--serial-input-step-trigger", "micros$ ",
            "--serial-input-step-hex", "/sbin/virtioperiphtest\r".encode("ascii").hex(),
            "--serial-input-step-trigger", "micros$ ",
            "--serial-input-step-hex", "exit\r".encode("ascii").hex(),
            "--exact-transcript-line", "MICROS_INIT_TEST_READY pid=1",
            "--exact-transcript-line", "micros shell 0.1.0",
            "--exact-transcript-line", "micros$ /sbin/virtioperiphtest",
            "--exact-transcript-line", PROBE_PASS,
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
            smoke_argv.extend(["--marker", marker])

        rc = qemu_smoke_cli.main(smoke_argv)
        if rc != 0:
            return rc

        try:
            verify_host_share(share_dir)
        except AssertionError as exc:
            print(f"not ok - host 9P verification failed: {exc}", file=sys.stderr)
            return 1

    print("# host 9P share verification: PASS (guest_write.txt 0600, sub/nested.txt, seed.lnk, unlinks)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

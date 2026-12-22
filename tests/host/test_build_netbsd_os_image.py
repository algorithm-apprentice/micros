#!/usr/bin/env -S python3.15 -E -S -B
"""Host unit tests for tools/build_netbsd_os_image.py (standalone NetBSD 10 ext2 OS builder)."""

from __future__ import annotations

import os
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools import build_netbsd_os_image as nb_img


def _make_fake_inputs(base: Path) -> tuple[Path, Path, Path, Path]:
    app_dir = base / "applications"
    app_dir.mkdir(parents=True)
    for name in (
        "init.elf",
        "service.elf",
        "virtio-rngd.elf",
        "goldfish-rtcd.elf",
        "pcid.elf",
        "lspci.elf",
        "mibd.elf",
        "sysctl.elf",
        "xhcid.elf",
        "lsusb.elf",
        "fbd.elf",
        "inputd.elf",
        "fbctl.elf",
        "chvt.elf",
        "iso9660d.elf",
        "memfsd.elf",
        "ext2fsd.elf",
        "vfatd.elf",
        "p9fsd.elf",
        "ldso.elf",
        "ps.elf",
        "nutils.elf",
        "tutils.elf",
        "autils.elf",
        "sshutils.elf",
        "dbgutils.elf",
    ):
        (app_dir / name).write_bytes(b"\x7fELF" + name.encode("ascii"))

    nb_root = base / "nb_rootfs"
    (nb_root / "bin").mkdir(parents=True)
    (nb_root / "lib").mkdir(parents=True)
    (nb_root / "usr" / "bin").mkdir(parents=True)
    for name in ("sh", "bmake", "ls", "cat", "grep", "awk", "pax", "gzip", "hostname"):
        p = nb_root / "bin" / name
        p.write_bytes(b"\x7fELFnb-" + name.encode("ascii"))
        os.chmod(p, 0o755)
    os.symlink("pax", nb_root / "bin" / "tar")
    os.symlink("gzip", nb_root / "bin" / "zcat")
    os.symlink("/bin/bmake", nb_root / "usr" / "bin" / "make")
    for lib in ("libedit.so.0", "libz.so.1", "libterminfo.so.2", "libcurses.so.9", "libbz2.so.1"):
        p = nb_root / "lib" / lib
        p.write_bytes(b"\x7fELF" + lib.encode("ascii"))
        os.chmod(p, 0o755)
    (nb_root / "usr" / "share" / "misc").mkdir(parents=True)
    (nb_root / "usr" / "share" / "misc" / "terminfo.cdb").write_bytes(b"CDB\x00")
    vi_p = nb_root / "usr" / "bin" / "vi"
    vi_p.write_bytes(b"\x7fELFnb-vi")
    os.chmod(vi_p, 0o755)
    os.symlink("vi", nb_root / "usr" / "bin" / "ex")

    fake_mount = base / "mount.elf"
    fake_mount.write_bytes(b"\x7fELFmount")
    os.chmod(fake_mount, 0o755)
    fake_pkg = base / "pkg.elf"
    fake_pkg.write_bytes(b"\x7fELFpkg")
    os.chmod(fake_pkg, 0o755)
    return app_dir, nb_root, fake_mount, fake_pkg


class BuildNetbsdOsImageTest(unittest.TestCase):
    def test_assemble_standalone_tree_layout_modes_and_no_legacy_suites(self) -> None:
        with tempfile.TemporaryDirectory(prefix="micros-nb-img-test-") as tmp:
            base = Path(tmp)
            app_dir, nb_root, fake_mount, fake_pkg = _make_fake_inputs(base)
            extra = base / "demo.mk"
            extra.write_text("all:\n\techo hi\n", encoding="ascii")
            staging = base / "staging"

            nb_img.assemble_netbsd_os_tree(
                repo_root=REPO_ROOT,
                app_dir=app_dir,
                netbsd_rootfs=nb_root,
                staging_dir=staging,
                prebuilt_mount=fake_mount,
                prebuilt_pkg=fake_pkg,
                extra_files=(("/usr/share/demo/Makefile", extra, 0o644),),
            )

            # Core OS, NetBSD userland, and standalone mount/umount are present.
            self.assertEqual((staging / "bin" / "sh").read_bytes(), b"\x7fELFnb-sh")
            self.assertEqual((staging / "bin" / "gzip").read_bytes(), b"\x7fELFnb-gzip")
            self.assertEqual((staging / "bin" / "hostname").read_bytes(), b"\x7fELFnb-hostname")
            self.assertTrue((staging / "bin" / "tar").is_symlink())
            self.assertEqual(os.readlink(staging / "bin" / "tar"), "pax")
            self.assertTrue((staging / "bin" / "umount").is_symlink())
            self.assertEqual(os.readlink(staging / "bin" / "umount"), "mount")
            self.assertTrue((staging / "lib" / "ld.so").is_file())
            self.assertTrue((staging / "lib" / "libedit.so.0").is_file())
            self.assertTrue((staging / "lib" / "libz.so.1").is_file())
            self.assertTrue((staging / "lib" / "libterminfo.so.2").is_file())
            self.assertTrue((staging / "lib" / "libcurses.so.9").is_file())
            self.assertTrue((staging / "lib" / "libbz2.so.1").is_file())
            self.assertTrue((staging / "usr" / "bin" / "vi").is_file())
            self.assertTrue((staging / "usr" / "bin" / "ex").is_symlink())
            self.assertTrue((staging / "usr" / "share" / "misc" / "terminfo.cdb").is_file())
            self.assertTrue((staging / "var" / "tmp" / "vi.recover").is_dir())
            self.assertTrue((staging / "sbin" / "init").is_file())
            self.assertTrue((staging / "sbin" / "pkg").is_file())
            for applet in nb_img.PKG_SBIN_APPLETS:
                self.assertTrue((staging / "sbin" / applet).is_file())
            self.assertTrue((staging / "usr" / "pkg" / "bin").is_dir())
            self.assertTrue((staging / "usr" / "pkg" / "lib").is_dir())
            self.assertTrue((staging / "usr" / "pkg" / "share").is_dir())
            self.assertTrue((staging / "var" / "db" / "pkg").is_dir())
            self.assertTrue((staging / "var" / "db" / "pkgin" / "cache").is_dir())
            self.assertIn(
                "PATH=/bin:/sbin:/usr/bin:/usr/pkg/bin",
                (staging / "etc" / "profile").read_text(encoding="ascii"),
            )
            self.assertTrue((staging / "bin" / "ps").is_file())
            self.assertTrue((staging / "bin" / "ifconfig").is_file())
            self.assertTrue((staging / "bin" / "free").is_file())
            self.assertTrue((staging / "bin" / "strace").is_file())
            self.assertTrue((staging / "usr" / "include" / "unistd.h").is_file())
            self.assertTrue((staging / "usr" / "include" / "vis.h").is_file())
            self.assertTrue((staging / "usr" / "share" / "demo" / "Makefile").is_file())

            # Zero legacy self-authored coreutils suites.
            for legacy in ("putils", "xutils", "butils"):
                self.assertFalse((staging / "bin" / legacy).exists())

            # /etc/fstab uses native ext2 root, not mfs.
            fstab = (staging / "etc" / "fstab").read_text(encoding="ascii")
            self.assertIn("ext2 / ext2 rw 0 0", fstab)
            self.assertNotIn("mfs / mfs", fstab)

            # Security-critical POSIX modes are preserved on Unix filesystems.
            if os.name == "posix":
                self.assertEqual(stat.S_IMODE(staging.stat().st_mode), 0o755)
                self.assertEqual(stat.S_IMODE((staging / "tmp").stat().st_mode), 0o1777)
                self.assertEqual(stat.S_IMODE((staging / "var" / "tmp" / "vi.recover").stat().st_mode), 0o1777)
                self.assertEqual(stat.S_IMODE((staging / "etc" / "shadow").stat().st_mode), 0o600)
                self.assertEqual(stat.S_IMODE((staging / "etc" / "sudoers").stat().st_mode), 0o440)
                self.assertEqual(stat.S_IMODE((staging / "etc" / "wireguard").stat().st_mode), 0o700)
                self.assertEqual(stat.S_IMODE((staging / "bin" / "autils").stat().st_mode), 0o4755)
                self.assertEqual(
                    (staging / "bin" / "su").stat().st_ino,
                    (staging / "bin" / "autils").stat().st_ino,
                )
                for applet in nb_img.PKG_SBIN_APPLETS:
                    self.assertEqual(
                        (staging / "sbin" / applet).stat().st_ino,
                        (staging / "sbin" / "pkg").stat().st_ino,
                    )

    def test_extra_file_replaces_symlink_without_touching_target_and_ignores_host_umask(self) -> None:
        with tempfile.TemporaryDirectory(prefix="micros-nb-img-sym-") as tmp:
            base = Path(tmp)
            app_dir, nb_root, fake_mount, fake_pkg = _make_fake_inputs(base)
            # Install an absolute host-pointing symlink in the fake NetBSD rootfs
            # (mirroring /usr/bin/make -> /bin/bmake) and a host sentinel file.
            sentinel = base / "host-sentinel"
            sentinel.write_text("UNTOUCHED\n", encoding="ascii")
            make_link = nb_root / "usr" / "bin" / "make"
            make_link.parent.mkdir(parents=True, exist_ok=True)
            if make_link.is_symlink() or make_link.exists():
                make_link.unlink()
            os.symlink(str(sentinel), make_link)
            (nb_root / "usr" / "share" / "mk").mkdir(parents=True, exist_ok=True)
            (nb_root / "usr" / "share" / "mk" / "sys.mk").write_text("# mk\n", encoding="ascii")

            override = base / "override"
            override.write_text("OVERRIDE\n", encoding="ascii")
            staging = base / "staging"

            old_umask = os.umask(0o077)
            try:
                nb_img.assemble_netbsd_os_tree(
                    repo_root=REPO_ROOT,
                    app_dir=app_dir,
                    netbsd_rootfs=nb_root,
                    staging_dir=staging,
                    prebuilt_mount=fake_mount,
                    prebuilt_pkg=fake_pkg,
                    extra_files=(
                        ("/usr/bin/make", override, 0o755),
                        ("/usr/share/nbtest/a.txt", override, 0o644),
                    ),
                )
            finally:
                os.umask(old_umask)

            # Replacing a symlink in staging must NOT write through to the host target.
            self.assertEqual(sentinel.read_text(encoding="ascii"), "UNTOUCHED\n")
            make_dst = staging / "usr" / "bin" / "make"
            self.assertFalse(make_dst.is_symlink())
            self.assertEqual(make_dst.read_text(encoding="ascii"), "OVERRIDE\n")

            if os.name == "posix":
                self.assertEqual(stat.S_IMODE(staging.stat().st_mode), 0o755)
                self.assertEqual(stat.S_IMODE((staging / "usr" / "share" / "mk").stat().st_mode), 0o755)
                self.assertEqual(stat.S_IMODE((staging / "usr" / "share" / "nbtest").stat().st_mode), 0o755)
                self.assertEqual(stat.S_IMODE((staging / "usr" / "include" / "sys").stat().st_mode), 0o755)

    def test_rejects_traversal_and_invalid_size(self) -> None:
        with tempfile.TemporaryDirectory(prefix="micros-nb-img-bad-") as tmp:
            base = Path(tmp)
            app_dir, nb_root, fake_mount, fake_pkg = _make_fake_inputs(base)
            extra = base / "x"
            extra.write_text("x", encoding="ascii")

            for idx, bad_guest in enumerate(("/etc/../escape", "/..\\escape", "relative/path")):
                with self.subTest(bad_guest=bad_guest), self.assertRaises(ValueError):
                    nb_img.assemble_netbsd_os_tree(
                        repo_root=REPO_ROOT,
                        app_dir=app_dir,
                        netbsd_rootfs=nb_root,
                        staging_dir=base / f"s_{idx}",
                        prebuilt_mount=fake_mount,
                        prebuilt_pkg=fake_pkg,
                        extra_files=((bad_guest, extra, None),),
                    )
            # Symlink parent traversal must be rejected.
            (nb_root / "usr" / "share").mkdir(parents=True, exist_ok=True)
            os.symlink("/tmp", nb_root / "usr" / "share" / "escape_dir")
            with self.assertRaises(ValueError):
                nb_img.assemble_netbsd_os_tree(
                    repo_root=REPO_ROOT,
                    app_dir=app_dir,
                    netbsd_rootfs=nb_root,
                    staging_dir=base / "s_sym",
                    prebuilt_mount=fake_mount,
                    prebuilt_pkg=fake_pkg,
                    extra_files=(("/usr/share/escape_dir/pwn", extra, None),),
                )
            with self.assertRaises(ValueError):
                nb_img.build_netbsd_os_image(
                    repo_root=REPO_ROOT,
                    sysroot=None,
                    app_dir=app_dir,
                    work_dir=base / "w",
                    output=base / "out.img",
                    size_mb=16,
                    prebuilt_netbsd_rootfs=nb_root,
                    prebuilt_mount=fake_mount,
                    prebuilt_pkg=fake_pkg,
                )

    def test_compile_standalone_mount_cache_tracks_sysroot_libs_and_headers(self) -> None:
        from unittest import mock

        with tempfile.TemporaryDirectory(prefix="micros-nb-mount-cache-") as tmp:
            base = Path(tmp)
            sysroot = base / "sysroot"
            cache = base / "cache"
            out_bin = base / "out" / "mount"
            cc = sysroot / "bin" / "micros-rv64-cc"
            libc_so = sysroot / "usr" / "lib" / "libc.so"
            crt0_o = sysroot / "usr" / "lib" / "crt0.o"
            hdr = sysroot / "usr" / "include" / "unistd.h"

            cc.parent.mkdir(parents=True)
            cc.write_text("#!/bin/sh\n", encoding="ascii")
            # Missing libc.so/crt0.o must fail closed when cache_dir is used.
            with self.assertRaises(FileNotFoundError):
                nb_img._compile_standalone_mount(REPO_ROOT, sysroot, out_bin, cache_dir=cache)

            libc_so.parent.mkdir(parents=True)
            hdr.parent.mkdir(parents=True)
            libc_so.write_bytes(b"LIBC_V1")
            crt0_o.write_bytes(b"CRT0_V1")
            hdr.write_text("/* v1 */\n", encoding="ascii")

            calls = []

            def fake_run(argv, **_kwargs):
                calls.append(argv)
                dst = Path(argv[argv.index("-o") + 1])
                dst.write_bytes(f"MOUNT_BUILD_{len(calls)}".encode("ascii"))

            with (
                mock.patch.object(nb_img.subprocess, "run", side_effect=fake_run),
                mock.patch.object(nb_img.build_upstream_pkgs, "_verify_rv64_softfloat_elf"),
            ):
                nb_img._compile_standalone_mount(REPO_ROOT, sysroot, out_bin, cache_dir=cache)
                self.assertEqual(len(calls), 1)
                # Cache hit on identical inputs.
                nb_img._compile_standalone_mount(REPO_ROOT, sysroot, out_bin, cache_dir=cache)
                self.assertEqual(len(calls), 1)
                # Changing libc.so invalidates cache.
                libc_so.write_bytes(b"LIBC_V2")
                nb_img._compile_standalone_mount(REPO_ROOT, sysroot, out_bin, cache_dir=cache)
                self.assertEqual(len(calls), 2)
                # Changing a sysroot header invalidates cache.
                hdr.write_text("/* v2 */\n", encoding="ascii")
                nb_img._compile_standalone_mount(REPO_ROOT, sysroot, out_bin, cache_dir=cache)
                self.assertEqual(len(calls), 3)

    def test_build_ext2_image_when_e2fsprogs_available(self) -> None:
        mkfs = shutil.which("mkfs.ext2") or "/usr/sbin/mkfs.ext2"
        debugfs = shutil.which("debugfs") or "/usr/sbin/debugfs"
        if not (os.access(mkfs, os.X_OK) and os.access(debugfs, os.X_OK)):
            self.skipTest("mkfs.ext2 / debugfs not available on this host")
        with tempfile.TemporaryDirectory(prefix="micros-nb-ext2-") as tmp:
            base = Path(tmp)
            app_dir, nb_root, fake_mount, fake_pkg = _make_fake_inputs(base)
            out_img = base / "netbsd-os-root.ext2.img"

            nb_img.build_netbsd_os_image(
                repo_root=REPO_ROOT,
                sysroot=None,
                app_dir=app_dir,
                work_dir=base / "w",
                output=out_img,
                size_mb=32,
                inode_count=2048,
                prebuilt_netbsd_rootfs=nb_root,
                prebuilt_mount=fake_mount,
                prebuilt_pkg=fake_pkg,
                include_sdk_headers=False,
            )
            self.assertEqual(out_img.stat().st_size, 32 * 1024 * 1024)
            res = subprocess.run(
                [debugfs, "-R", "stat /bin/autils", str(out_img)],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                check=True,
            )
            self.assertIn("Mode:  04755", res.stdout)
            self.assertIn("Links: 9", res.stdout)
            self.assertIn("User:     0   Group:     0", res.stdout)
            res_pkg = subprocess.run(
                [debugfs, "-R", "stat /sbin/pkg", str(out_img)],
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                check=True,
            )
            self.assertIn("Mode:  0755", res_pkg.stdout)
            self.assertIn("Links: 7", res_pkg.stdout)


if __name__ == "__main__":
    unittest.main()

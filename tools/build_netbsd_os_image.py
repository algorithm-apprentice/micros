#!/usr/bin/env -S python3.15 -E -S -B
"""Build a standalone bootable micros + unmodified NetBSD 10 native ext2 OS root image (M22.2).

Assembles the root filesystem directly from scratch with zero mfs-root.seed.img overlay and
zero legacy self-authored user/posix_{sh,utils,ext_utils,base_utils} binaries:
  - /sbin/init, /sbin/service, /sbin/virtio-rngd, /lib/ld.so
  - Unmodified NetBSD 10 /lib/libedit.so.0, /lib/libz.so.1, full interactive /bin/sh (-ledit),
    78 coreutils, true/false, 13 multi-name symlinks, and bmake-20260912 (95 /bin commands)
  - Standalone micros /bin/mount + /bin/umount (PIE cross-compiled via micros-rv64-cc)
  - Retained micros platform daemons/suites: /bin/ps, /bin/nutils, /bin/tutils (non-overlapping
    OS/admin applets only), 4755 /bin/autils, /bin/sshutils, /bin/dbgutils
  - Full /etc (ext2 /etc/fstab, /etc/rc, /etc/rc.d/*, /etc/shadow 0600, /etc/sudoers 0440, etc.)
  - Full /usr/include SDK (include/posix + include/bsd + micros/load_info.h)
"""

from __future__ import annotations

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import build_netbsd_userland
from tools import build_upstream_pkgs, fetch_upstream
from tools import generate_ext2_root_image as ext2_gen


ROOTFS_DIRECTORIES: tuple[tuple[str, int], ...] = (
    ("bin", 0o755),
    ("sbin", 0o755),
    ("lib", 0o755),
    ("dev", 0o755),
    ("etc", 0o755),
    ("etc/rc.d", 0o755),
    ("etc/ssh", 0o755),
    ("etc/ssl", 0o755),
    ("etc/wireguard", 0o700),
    ("home", 0o755),
    ("mnt", 0o755),
    ("persist", 0o755),
    ("proc", 0o755),
    ("run", 0o755),
    ("tmp", 0o1777),
    ("usr", 0o755),
    ("usr/bin", 0o755),
    ("usr/include", 0o755),
    ("usr/include/micros", 0o755),
    ("usr/lib", 0o755),
    ("usr/pkg", 0o755),
    ("usr/pkg/bin", 0o755),
    ("usr/pkg/lib", 0o755),
    ("usr/pkg/share", 0o755),
    ("usr/share", 0o755),
    ("usr/share/misc", 0o755),
    ("usr/share/man", 0o755),
    ("usr/share/man/man1", 0o755),
    ("var", 0o755),
    ("var/db", 0o755),
    ("var/db/pkg", 0o755),
    ("var/db/pkgin", 0o755),
    ("var/db/pkgin/cache", 0o755),
    ("var/log", 0o755),
    ("var/run", 0o755),
    ("var/tmp", 0o1777),
    ("var/tmp/vi.recover", 0o1777),
    ("var/spool", 0o755),
    ("var/spool/cron", 0o755),
    ("var/spool/cron/crontabs", 0o1777),
)

# Retained micros OS-specific suites & their non-overlapping /bin hardlinks.
# NetBSD 10 supplies gzip/gunzip/zcat/tar/hostname and all 78 coreutils + /bin/sh.
RETAINED_SUITE_APPLETS: tuple[tuple[str, str, int, tuple[str, ...]], ...] = (
    (
        "nutils.elf",
        "nutils",
        0o755,
        (
            "ping", "host", "nc", "httpget", "httpd", "rlogind", "ifconfig",
            "netstat", "certgen", "arp", "route", "dig", "ntpdate", "fwctl",
            "wg", "ip",
        ),
    ),
    (
        "tutils.elf",
        "tutils",
        0o755,
        (
            "ar", "nm", "strings", "strip", "sha256sum", "base64", "free",
            "reboot", "poweroff", "halt", "top", "syslogd", "crond", "crontab",
            "chroot", "mkfs.mfs", "fsck.mfs", "mkfs.vfat", "mkfs.ext2",
            "shutdown", "mkswap", "swapon", "swapoff", "unshare", "nsenter",
            "cgctl", "taskset", "losetup", "cryptsetup",
        ),
    ),
    (
        "autils.elf",
        "autils",
        0o4755,
        ("login", "passwd", "su", "sudo", "visudo", "useradd", "userdel", "groupadd"),
    ),
    (
        "sshutils.elf",
        "sshutils",
        0o755,
        ("ssh", "sshd", "ssh-keygen", "sftp", "scp"),
    ),
    (
        "dbgutils.elf",
        "dbgutils",
        0o755,
        ("strace", "readelf", "objdump", "mdb", "perf", "vmstat", "ldd", "sandbox"),
    ),
)

ETC_TEXT_FILES: tuple[tuple[str, str, int], ...] = (
    ("etc/resolv.conf", "nameserver 10.0.2.3\n", 0o644),
    ("etc/passwd", "root:x:0:0:root:/:/bin/sh\n", 0o644),
    ("etc/shadow", "root:!:0:0:99999:7:::\n", 0o600),
    ("etc/group", "root:x:0:root\n", 0o644),
    (
        "etc/sudoers",
        "# micros /etc/sudoers\n"
        "Defaults secure_path=/sbin:/bin\n"
        "root ALL=(ALL:ALL) ALL\n"
        "%wheel ALL=(ALL:ALL) ALL\n",
        0o440,
    ),
    ("etc/hostname", "micros\n", 0o644),
    (
        "etc/fstab",
        "# device mountpoint fstype options dump pass\n"
        "ext2 / ext2 rw 0 0\n"
        "proc /proc proc ro 0 0\n"
        "devfs /dev devfs rw 0 0\n"
        "tmpfs /run tmpfs size=64k,nosuid,nodev,noexec 0 0\n",
        0o644,
    ),
    (
        "etc/syslog.conf",
        "auth,authpriv.* /var/log/auth.log\n"
        "cron.* /var/log/cron.log\n"
        "*.* /var/log/messages\n",
        0o644,
    ),
    (
        "etc/profile",
        "export PATH=/bin:/sbin:/usr/bin:/usr/pkg/bin\n"
        "export HOME=/\n"
        "export TERM=vt100\n",
        0o644,
    ),
)

PKG_SBIN_APPLETS: tuple[str, ...] = (
    "pkg_create",
    "pkg_add",
    "pkg_info",
    "pkg_delete",
    "pkg_admin",
    "pkgin",
)

RC_FILES: tuple[tuple[str, str, int], ...] = (
    ("etc/rc", "user/rc/rc", 0o755),
    ("etc/rc.conf", "user/rc/rc.conf", 0o644),
    ("etc/rc.shutdown", "user/rc/rc.shutdown", 0o755),
    ("etc/rc.d/syslogd", "user/rc/rc.d/syslogd", 0o755),
    ("etc/rc.d/crond", "user/rc/rc.d/crond", 0o755),
    ("etc/rc.d/sshd", "user/rc/rc.d/sshd", 0o755),
    ("etc/rc.d/httpd", "user/rc/rc.d/httpd", 0o755),
)


def _safe_rel_target(root: Path, guest_path: str) -> Path:
    """Resolve an absolute guest path safely under root, rejecting traversal and symlink hops."""
    if not guest_path.startswith("/") or "\x00" in guest_path or "\\" in guest_path:
        raise ValueError(f"guest path must be absolute POSIX path: {guest_path!r}")
    parts = [p for p in guest_path.split("/") if p]
    if not parts or any(p in (".", "..") for p in parts):
        raise ValueError(f"invalid guest path: {guest_path!r}")
    cur = root
    for part in parts[:-1]:
        cur = cur / part
        if cur.is_symlink():
            raise ValueError(f"guest path traverses symlink component: {guest_path!r}")
    resolved = cur / parts[-1]
    if root not in resolved.parents:
        raise ValueError(f"guest path escapes root: {guest_path!r}")
    return resolved


def _ensure_dir_mode(root: Path, target_dir: Path, mode: int = 0o755) -> None:
    """Create missing directories under root with an explicit mode independent of host umask."""
    if target_dir == root:
        root.mkdir(parents=True, exist_ok=True)
        os.chmod(root, mode)
        return
    rel = target_dir.relative_to(root)
    cur = root
    for part in rel.parts:
        cur = cur / part
        if cur.is_symlink():
            raise ValueError(f"directory creation traverses symlink: {cur}")
        if not cur.exists():
            cur.mkdir()
            os.chmod(cur, mode)
        elif not cur.is_dir():
            raise NotADirectoryError(f"expected directory, found file: {cur}")


def _prepare_regular_file_target(dst: Path) -> None:
    """Remove any existing file or symlink at dst so writes never follow guest symlinks."""
    if dst.is_dir() and not dst.is_symlink():
        raise IsADirectoryError(f"cannot overwrite directory with regular file: {dst}")
    if dst.is_symlink() or dst.exists():
        dst.unlink()


def _copy_tree_preserving_symlinks(src_dir: Path, dst_dir: Path, *, mode: int | None = None) -> None:
    dst_dir.mkdir(parents=True, exist_ok=True)
    os.chmod(dst_dir, 0o755)
    for item in sorted(src_dir.iterdir()):
        dst = dst_dir / item.name
        if dst.is_dir() and not dst.is_symlink():
            if item.is_dir() and not item.is_symlink():
                _copy_tree_preserving_symlinks(item, dst, mode=mode)
                continue
            shutil.rmtree(dst)
        elif dst.exists() or dst.is_symlink():
            dst.unlink()
        if item.is_symlink():
            os.symlink(os.readlink(item), dst)
        elif item.is_dir():
            _copy_tree_preserving_symlinks(item, dst, mode=mode)
        else:
            shutil.copy2(item, dst)
            if mode is not None:
                os.chmod(dst, mode)


def _copy_headers(src_dir: Path, dst_dir: Path) -> None:
    for item in sorted(src_dir.rglob("*.h")):
        rel = item.relative_to(src_dir)
        dst = dst_dir / rel
        _ensure_dir_mode(dst_dir, dst.parent, 0o755)
        _prepare_regular_file_target(dst)
        shutil.copy2(item, dst)
        os.chmod(dst, 0o644)


def _compile_standalone_mount(
    repo_root: Path, sysroot: Path, out_bin: Path, *, cache_dir: Path | None = None
) -> None:
    cc = sysroot / "bin" / "micros-rv64-cc"
    src = repo_root / "user" / "mount" / "mount.c"
    if not cc.is_file():
        raise FileNotFoundError(f"missing sysroot compiler driver: {cc}")
    if not src.is_file():
        raise FileNotFoundError(f"missing mount source: {src}")
    out_bin.parent.mkdir(parents=True, exist_ok=True)
    cached_bin: Path | None = None
    cached_stamp: Path | None = None
    fingerprint = ""
    if cache_dir is not None:
        h = hashlib.sha256()
        libc_so = sysroot / "usr" / "lib" / "libc.so"
        crt0_o = sysroot / "usr" / "lib" / "crt0.o"
        inc_dir = sysroot / "usr" / "include"
        for dep in (src, cc, libc_so, crt0_o):
            if not dep.is_file():
                raise FileNotFoundError(f"missing mount build input: {dep}")
            h.update(dep.name.encode("ascii"))
            h.update(b"\0")
            h.update(dep.read_bytes())
        if not inc_dir.is_dir():
            raise FileNotFoundError(f"missing sysroot include directory: {inc_dir}")
        for hdr in sorted(inc_dir.rglob("*.h")):
            if hdr.is_file():
                h.update(hdr.relative_to(inc_dir).as_posix().encode("ascii"))
                h.update(b"\0")
                h.update(hdr.read_bytes())
        fingerprint = h.hexdigest()
        cached_bin = cache_dir / "bin-mount"
        cached_stamp = cache_dir / "bin-mount.stamp"
        if (
            cached_bin.is_file()
            and cached_stamp.is_file()
            and cached_stamp.read_text(encoding="ascii").strip() == fingerprint
        ):
            shutil.copy2(cached_bin, out_bin)
            os.chmod(out_bin, 0o755)
            return
    subprocess.run(
        [
            str(cc),
            "-std=c17",
            "-Os",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wpedantic",
            "-Wmissing-prototypes",
            "-Wstrict-prototypes",
            str(src),
            "-o",
            str(out_bin),
        ],
        check=True,
    )
    build_upstream_pkgs._verify_rv64_softfloat_elf(out_bin, expect_pie=True)
    os.chmod(out_bin, 0o755)
    if cached_bin is not None and cached_stamp is not None:
        cache_dir.mkdir(parents=True, exist_ok=True)
        shutil.copy2(out_bin, cached_bin)
        os.chmod(cached_bin, 0o755)
        cached_stamp.write_text(fingerprint + "\n", encoding="ascii")


def _compile_standalone_pkg(
    repo_root: Path,
    sysroot: Path,
    libz_so: Path,
    zlib_src: Path,
    out_bin: Path,
    *,
    cache_dir: Path | None = None,
) -> None:
    cc = sysroot / "bin" / "micros-rv64-cc"
    srcs = (
        repo_root / "lib" / "pkg" / "pkg_archive.c",
        repo_root / "lib" / "pkg" / "pkg_db.c",
        repo_root / "user" / "pkg" / "pkg_main.c",
    )
    extra_hdrs = (
        repo_root / "lib" / "pkg" / "pkg_core.h",
        repo_root / "lib" / "pkg" / "pkg_internal.h",
        zlib_src / "zlib.h",
        zlib_src / "zconf.h",
    )
    if not cc.is_file():
        raise FileNotFoundError(f"missing sysroot compiler driver: {cc}")
    for p in (*srcs, *extra_hdrs, libz_so):
        if not p.is_file():
            raise FileNotFoundError(f"missing pkg build input: {p}")
    out_bin.parent.mkdir(parents=True, exist_ok=True)
    cached_bin: Path | None = None
    cached_stamp: Path | None = None
    fingerprint = ""
    if cache_dir is not None:
        h = hashlib.sha256()
        libc_so = sysroot / "usr" / "lib" / "libc.so"
        crt0_o = sysroot / "usr" / "lib" / "crt0.o"
        inc_dir = sysroot / "usr" / "include"
        for dep in (*srcs, *extra_hdrs, libz_so, cc, libc_so, crt0_o):
            if not dep.is_file():
                raise FileNotFoundError(f"missing pkg build input: {dep}")
            h.update(dep.name.encode("ascii"))
            h.update(b"\0")
            h.update(dep.read_bytes())
        if not inc_dir.is_dir():
            raise FileNotFoundError(f"missing sysroot include directory: {inc_dir}")
        for hdr in sorted(inc_dir.rglob("*.h")):
            if hdr.is_file():
                h.update(hdr.relative_to(inc_dir).as_posix().encode("ascii"))
                h.update(b"\0")
                h.update(hdr.read_bytes())
        fingerprint = h.hexdigest()
        cached_bin = cache_dir / "sbin-pkg"
        cached_stamp = cache_dir / "sbin-pkg.stamp"
        if (
            cached_bin.is_file()
            and cached_stamp.is_file()
            and cached_stamp.read_text(encoding="ascii").strip() == fingerprint
        ):
            shutil.copy2(cached_bin, out_bin)
            os.chmod(out_bin, 0o755)
            return
    subprocess.run(
        [
            str(cc),
            "-std=c17",
            "-Os",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wpedantic",
            "-Wmissing-prototypes",
            "-Wstrict-prototypes",
            f"-I{repo_root}",
            f"-I{zlib_src}",
            *(str(s) for s in srcs),
            str(libz_so),
            "-o",
            str(out_bin),
        ],
        check=True,
    )
    build_upstream_pkgs._verify_rv64_softfloat_elf(out_bin, expect_pie=True)
    os.chmod(out_bin, 0o755)
    if cached_bin is not None and cached_stamp is not None:
        cache_dir.mkdir(parents=True, exist_ok=True)
        shutil.copy2(out_bin, cached_bin)
        os.chmod(cached_bin, 0o755)
        cached_stamp.write_text(fingerprint + "\n", encoding="ascii")


def parse_extra_file_spec(spec: str) -> tuple[str, Path, int | None]:
    """Parse DST=SRC[:OCTAL_MODE] into (guest_dst, host_src, mode_or_none)."""
    if "=" not in spec:
        raise ValueError(f"--extra-file expects DST=SRC[:MODE], got {spec!r}")
    dst, rhs = spec.split("=", 1)
    mode: int | None = None
    src_str = rhs
    if ":" in rhs:
        cand_src, cand_mode = rhs.rsplit(":", 1)
        if cand_mode and all(ch in "01234567" for ch in cand_mode) and len(cand_mode) in (3, 4):
            src_str = cand_src
            mode = int(cand_mode, 8)
    return dst, Path(src_str), mode


def assemble_netbsd_os_tree(
    *,
    repo_root: Path,
    app_dir: Path,
    netbsd_rootfs: Path,
    staging_dir: Path,
    sysroot: Path | None = None,
    prebuilt_mount: Path | None = None,
    prebuilt_pkg: Path | None = None,
    mount_cache_dir: Path | None = None,
    zlib_src: Path | None = None,
    motd: str = "micros NetBSD 10\n",
    extra_files: tuple[tuple[str, Path, int | None], ...] = (),
    include_sdk_headers: bool = True,
) -> None:
    """Populate staging_dir with a complete standalone micros + NetBSD 10 OS root tree."""
    staging_dir.mkdir(parents=True, exist_ok=True)
    deferred_dir_modes: list[tuple[Path, int]] = [(staging_dir, 0o755)]
    for rel, mode in ROOTFS_DIRECTORIES:
        d = staging_dir / rel
        d.mkdir(parents=True, exist_ok=True)
        deferred_dir_modes.append((d, mode))

    # 1. Core micros boot / service / dynamic-linker binaries.
    core_bins = (
        ("init.elf", "sbin/init", 0o755),
        ("service.elf", "sbin/service", 0o755),
        ("virtio-rngd.elf", "sbin/virtio-rngd", 0o755),
        ("goldfish-rtcd.elf", "sbin/goldfish-rtcd", 0o755),
        ("pcid.elf", "sbin/pcid", 0o755),
        ("lspci.elf", "sbin/lspci", 0o755),
        ("mibd.elf", "sbin/mibd", 0o755),
        ("sysctl.elf", "sbin/sysctl", 0o755),
        ("xhcid.elf", "sbin/xhcid", 0o755),
        ("lsusb.elf", "sbin/lsusb", 0o755),
        ("fbd.elf", "sbin/fbd", 0o755),
        ("inputd.elf", "sbin/inputd", 0o755),
        ("fbctl.elf", "sbin/fbctl", 0o755),
        ("chvt.elf", "sbin/chvt", 0o755),
        ("iso9660d.elf", "sbin/iso9660d", 0o755),
        ("memfsd.elf", "sbin/memfsd", 0o755),
        ("ext2fsd.elf", "sbin/ext2fsd", 0o755),
        ("vfatd.elf", "sbin/vfatd", 0o755),
        ("p9fsd.elf", "sbin/p9fsd", 0o755),
        ("ldso.elf", "lib/ld.so", 0o755),
        ("ps.elf", "bin/ps", 0o755),
    )
    for elf_name, guest_rel, mode in core_bins:
        src = app_dir / elf_name
        if not src.is_file():
            raise FileNotFoundError(f"missing core OS binary: {src}")
        dst = staging_dir / guest_rel
        shutil.copy2(src, dst)
        os.chmod(dst, mode)

    # 2. Retained micros platform suites (non-overlapping hardlinks only).
    for elf_name, bin_name, mode, applets in RETAINED_SUITE_APPLETS:
        src = app_dir / elf_name
        if not src.is_file():
            raise FileNotFoundError(f"missing OS utility suite binary: {src}")
        base_dst = staging_dir / "bin" / bin_name
        shutil.copy2(src, base_dst)
        os.chmod(base_dst, mode)
        for applet in applets:
            link_dst = staging_dir / "bin" / applet
            if link_dst.exists() or link_dst.is_symlink():
                link_dst.unlink()
            os.link(base_dst, link_dst)

    # 3. Unmodified NetBSD 10 userland (/lib/libedit.so.0, /lib/libz.so.1, /bin/sh,
    #    78 coreutils, true/false, 13 symlinks, /bin/bmake, /usr/bin/{bmake,make}, /usr/share/mk).
    for sub in ("lib", "bin", "usr/bin", "usr/share"):
        src_sub = netbsd_rootfs / sub
        if src_sub.is_dir():
            file_mode = 0o644 if sub == "usr/share" else 0o755
            _copy_tree_preserving_symlinks(src_sub, staging_dir / sub, mode=file_mode)
    nb_sh = staging_dir / "bin" / "sh"
    if not nb_sh.is_file():
        raise FileNotFoundError(f"NetBSD rootfs missing /bin/sh: {nb_sh}")

    # 4. Standalone micros /bin/mount + /bin/umount.
    mount_dst = staging_dir / "bin" / "mount"
    _prepare_regular_file_target(mount_dst)
    if prebuilt_mount is not None:
        shutil.copy2(prebuilt_mount, mount_dst)
        os.chmod(mount_dst, 0o755)
    else:
        if sysroot is None:
            raise ValueError("sysroot is required to compile /bin/mount when prebuilt_mount is unset")
        _compile_standalone_mount(repo_root, sysroot, mount_dst, cache_dir=mount_cache_dir)
    umount_dst = staging_dir / "bin" / "umount"
    if umount_dst.exists() or umount_dst.is_symlink():
        umount_dst.unlink()
    os.symlink("mount", umount_dst)

    # 4b. Standalone micros /sbin/pkg + NetBSD/MINIX 3 pkg_* and pkgin hardlinks (ADR-0274).
    pkg_dst = staging_dir / "sbin" / "pkg"
    _prepare_regular_file_target(pkg_dst)
    if prebuilt_pkg is not None:
        shutil.copy2(prebuilt_pkg, pkg_dst)
        os.chmod(pkg_dst, 0o755)
    else:
        if sysroot is None:
            raise ValueError("sysroot is required to compile /sbin/pkg when prebuilt_pkg is unset")
        if zlib_src is None:
            raise ValueError("zlib_src is required to compile /sbin/pkg when prebuilt_pkg is unset")
        libz_so = staging_dir / "lib" / "libz.so.1"
        _compile_standalone_pkg(
            repo_root, sysroot, libz_so, zlib_src, pkg_dst, cache_dir=mount_cache_dir
        )
    for applet in PKG_SBIN_APPLETS:
        link_dst = staging_dir / "sbin" / applet
        if link_dst.exists() or link_dst.is_symlink():
            link_dst.unlink()
        os.link(pkg_dst, link_dst)

    # 5. /etc configuration, /etc/rc*, and /etc/motd.
    for rel, text, mode in ETC_TEXT_FILES:
        dst = staging_dir / rel
        _prepare_regular_file_target(dst)
        dst.write_text(text, encoding="ascii", newline="\n")
        os.chmod(dst, mode)
    motd_dst = staging_dir / "etc" / "motd"
    _prepare_regular_file_target(motd_dst)
    motd_dst.write_text(motd, encoding="ascii", newline="\n")
    os.chmod(motd_dst, 0o444)

    for rel, repo_rel, mode in RC_FILES:
        src = repo_root / repo_rel
        if not src.is_file():
            raise FileNotFoundError(f"missing rc file: {src}")
        dst = staging_dir / rel
        shutil.copy2(src, dst)
        os.chmod(dst, mode)

    # 6. /usr/include SDK headers (POSIX + BSD + micros/load_info.h).
    if include_sdk_headers:
        _copy_headers(repo_root / "include" / "posix", staging_dir / "usr" / "include")
        _copy_headers(repo_root / "include" / "bsd", staging_dir / "usr" / "include")
        load_info = repo_root / "include" / "micros" / "load_info.h"
        if load_info.is_file():
            shutil.copy2(load_info, staging_dir / "usr" / "include" / "micros" / "load_info.h")
            os.chmod(staging_dir / "usr" / "include" / "micros" / "load_info.h", 0o644)

    # 7. Optional caller-supplied extra files (e.g., test fixtures).
    for guest_dst, host_src, mode in extra_files:
        dst = _safe_rel_target(staging_dir, guest_dst)
        _ensure_dir_mode(staging_dir, dst.parent, 0o755)
        _prepare_regular_file_target(dst)
        shutil.copy2(host_src, dst)
        if mode is not None:
            os.chmod(dst, mode)

    # 8. Assert zero legacy self-authored coreutils/shell suites leaked into the image.
    for forbidden in ("putils", "xutils", "butils"):
        p = staging_dir / "bin" / forbidden
        if p.exists() or p.is_symlink():
            raise RuntimeError(f"legacy self-authored suite must not exist in NetBSD OS image: /bin/{forbidden}")

    # Apply directory modes (including sticky 01777 and restricted 0700) last.
    for d, mode in reversed(deferred_dir_modes):
        os.chmod(d, mode)


def build_netbsd_os_image(
    *,
    repo_root: Path,
    sysroot: Path | None,
    app_dir: Path,
    work_dir: Path,
    output: Path,
    cache_dir: Path | None = None,
    size_mb: int = 64,
    inode_count: int = 8192,
    jobs: int = 4,
    prebuilt_netbsd_rootfs: Path | None = None,
    prebuilt_mount: Path | None = None,
    prebuilt_pkg: Path | None = None,
    motd: str = "micros NetBSD 10\n",
    extra_files: tuple[tuple[str, Path, int | None], ...] = (),
    include_sdk_headers: bool = True,
) -> Path:
    if size_mb < 32:
        raise ValueError(f"--size-mb must be >= 32, got {size_mb}")
    eff_cache = cache_dir if cache_dir is not None else (work_dir / "cache")
    if prebuilt_netbsd_rootfs is not None:
        nb_rootfs = prebuilt_netbsd_rootfs.resolve()
    else:
        if sysroot is None:
            raise ValueError("--sysroot is required when building NetBSD userland")
        nb_rootfs = build_netbsd_userland.build_all(
            repo_root=repo_root.resolve(),
            sysroot=sysroot.resolve(),
            work_dir=work_dir.resolve(),
            cache_dir=eff_cache.resolve(),
            jobs=jobs,
        )
    zlib_src: Path | None = None
    if prebuilt_pkg is None and sysroot is not None:
        zlib_src = fetch_upstream.ensure_package(
            repo_root.resolve(),
            repo_root.resolve() / "ports" / "upstream.json",
            "zlib",
            eff_cache.resolve(),
            work_dir.resolve() / "src",
        )

    with tempfile.TemporaryDirectory(prefix="micros-netbsd-os-") as tmp:
        staging = Path(tmp) / "rootfs"
        assemble_netbsd_os_tree(
            repo_root=repo_root.resolve(),
            app_dir=app_dir.resolve(),
            netbsd_rootfs=nb_rootfs,
            staging_dir=staging,
            sysroot=sysroot.resolve() if sysroot is not None else None,
            prebuilt_mount=prebuilt_mount.resolve() if prebuilt_mount is not None else None,
            prebuilt_pkg=prebuilt_pkg.resolve() if prebuilt_pkg is not None else None,
            mount_cache_dir=work_dir.resolve(),
            zlib_src=zlib_src,
            motd=motd,
            extra_files=extra_files,
            include_sdk_headers=include_sdk_headers,
        )
        disk_blocks = (size_mb * 1024 * 1024) // 4096
        ext2_gen.build_ext2_image_from_dir(
            staging,
            output.resolve(),
            disk_blocks=disk_blocks,
            block_size=4096,
            inode_count=inode_count,
            label="micros-netbsd",
        )
    return output.resolve()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--sysroot", type=Path, default=None)
    parser.add_argument("--build-dir", type=Path, required=True, help="CMake build dir containing applications/*.elf")
    parser.add_argument("--work-dir", type=Path, required=True, help="Working directory for NetBSD userland build")
    parser.add_argument("--cache-dir", type=Path, default=None)
    parser.add_argument("--output", type=Path, required=True, help="Output native ext2 root image path")
    parser.add_argument("--size-mb", type=int, default=64)
    parser.add_argument("--inodes", type=int, default=8192)
    parser.add_argument("--jobs", type=int, default=max(1, min(4, os.cpu_count() or 2)))
    parser.add_argument("--motd", default="micros NetBSD 10\n")
    parser.add_argument("--prebuilt-netbsd-rootfs", type=Path, default=None)
    parser.add_argument("--prebuilt-mount", type=Path, default=None)
    parser.add_argument("--prebuilt-pkg", type=Path, default=None)
    parser.add_argument("--extra-file", action="append", default=[], help="Extra file DST=SRC[:OCTAL_MODE]")
    args = parser.parse_args(argv)

    cache_override = os.environ.get("MICROS_UPSTREAM_CACHE")
    cache_dir = Path(cache_override) if cache_override else args.cache_dir
    extras = tuple(parse_extra_file_spec(spec) for spec in args.extra_file)

    out = build_netbsd_os_image(
        repo_root=args.repo_root,
        sysroot=args.sysroot,
        app_dir=args.build_dir / "applications",
        work_dir=args.work_dir,
        output=args.output,
        cache_dir=cache_dir,
        size_mb=args.size_mb,
        inode_count=args.inodes,
        jobs=args.jobs,
        prebuilt_netbsd_rootfs=args.prebuilt_netbsd_rootfs,
        prebuilt_mount=args.prebuilt_mount,
        prebuilt_pkg=args.prebuilt_pkg,
        motd=args.motd,
        extra_files=extras,
    )
    print(f"built standalone micros + NetBSD 10 ext2 OS image: {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

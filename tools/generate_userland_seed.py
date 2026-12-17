#!/usr/bin/env -S python3.15 -E -S -B

from __future__ import annotations

import argparse
import json
from pathlib import Path
import struct
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import check_application_elf
from tools import generate_ramfs_seed
from tools.user_elf_format import ElfFormatError


APPLICATION_PATHS = (
    ("init", "/sbin/init"),
    ("shell", "/bin/sh"),
    ("echo", "/bin/echo"),
    ("cat", "/bin/cat"),
    ("ls", "/bin/ls"),
    ("ps", "/bin/ps"),
)


def _checked_snapshot(image, role):
    snapshot = bytes(image.data)
    errors = check_application_elf.validate_seeded_elf(image, snapshot)
    if errors:
        raise ElfFormatError(f"{role} application: " + "; ".join(errors))
    return snapshot


def _validate_shared_library_bytes(data, target_path):
    if len(data) < 64 or data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise ElfFormatError(f"{target_path}: not a little-endian ELF64 shared object")
    e_type, e_machine = struct.unpack_from("<HH", data, 16)
    if e_type != 3 or e_machine != 243:
        raise ElfFormatError(f"{target_path}: expected RISC-V64 ET_DYN shared object")
    return bytes(data)


def build_userland_seed(images, *, mfs_root=False, full_os=False, shared_libs=None):
    if full_os and not any(k in images for k in ("echo", "cat", "ls")):
        paths = (
            ("init", "/sbin/init"),
            ("shell", "/bin/sh"),
            ("ps", "/bin/ps"),
        )
    elif "posix_utils" in images and not any(k in images for k in ("echo", "cat", "ls", "ps")):
        paths = (
            ("init", "/sbin/init"),
            ("shell", "/bin/sh"),
            ("posix_utils", "/bin/putils"),
        )
    elif "posix_ext_utils" in images and not any(k in images for k in ("echo", "cat", "ls", "ps")):
        paths = (
            ("init", "/sbin/init"),
            ("shell", "/bin/sh"),
            ("posix_ext_utils", "/bin/xutils"),
        )
    elif "posix_lang_utils" in images and not any(k in images for k in ("echo", "cat", "ls", "ps")):
        paths = (
            ("init", "/sbin/init"),
            ("shell", "/bin/sh"),
            ("posix_lang_utils", "/bin/lutils"),
        )
    elif "posix_base_utils" in images and not any(k in images for k in ("echo", "cat", "ls", "ps")):
        paths = (
            ("init", "/sbin/init"),
            ("shell", "/bin/sh"),
            ("posix_base_utils", "/bin/butils"),
        )
    elif "posix_dev_utils" in images and not any(k in images for k in ("echo", "cat", "ls", "ps")):
        paths = (
            ("init", "/sbin/init"),
            ("shell", "/bin/sh"),
            ("posix_dev_utils", "/bin/dutils"),
        )
    elif ({"posix_libc_probe", "posix_sysdb_probe"} <= images.keys() or "pthread" in images or "sockets" in images or "ptrace_coredump" in images or "shutdown" in images or "smp" in images or "net" in images or "virtio_periph" in images or "storage" in images or "posix_conformance" in images or "dlfcn" in images or "math" in images or "rt_signals" in images or "aio" in images) and not any(
        k in images for k in ("echo", "cat", "ls", "ps")
    ):
        paths = (
            ("init", "/sbin/init"),
            ("shell", "/bin/sh"),
        )
    elif "sysinfo" in images and not any(k in images for k in ("echo", "cat", "ls")):
        paths = (
            ("init", "/sbin/init"),
            ("shell", "/bin/sh"),
            ("ps", "/bin/ps"),
        )
    elif ({"posix_libc_probe", "posix_sysdb_probe"} <= images.keys() or "posix_shell_unlink" in images) and not (
        {"echo", "ls", "ps"} & images.keys()
    ):
        paths = tuple(entry for entry in APPLICATION_PATHS if entry[0] in {"init", "shell", "cat"})
    else:
        paths = APPLICATION_PATHS
        if "posix_utils" in images:
            paths += (("posix_utils", "/bin/putils"),)
        if "posix_ext_utils" in images:
            paths += (("posix_ext_utils", "/bin/xutils"),)
        if "posix_lang_utils" in images:
            paths += (("posix_lang_utils", "/bin/lutils"),)
        if "posix_base_utils" in images:
            paths += (("posix_base_utils", "/bin/butils"),)
        if "posix_dev_utils" in images:
            paths += (("posix_dev_utils", "/bin/dutils"),)
    if mfs_root and "mfs_probe" in images:
        paths += (("mfs_probe", "/sbin/persist"),)
    if "vm_fault_probe" in images:
        paths += (("vm_fault_probe", "/sbin/vmfault"),)
    if "vfs_posix_probe" in images:
        paths += (("vfs_posix_probe", "/sbin/vfsposix"),)
    if "exec_probe" in images:
        paths += (("exec_probe", "/sbin/exectest"),)
    if "fork_probe" in images:
        paths += (("fork_probe", "/sbin/forktest"),)
    if "signals_probe" in images:
        paths += (("signals_probe", "/sbin/signals"),)
    if "job_control_probe" in images:
        paths += (("job_control_probe", "/sbin/jobtest"),)
    if "credentials_probe" in images:
        paths += (("credentials_probe", "/sbin/credtest"),)
    if "timers_probe" in images:
        paths += (("timers_probe", "/sbin/timertest"),)
    if "termios" in images:
        paths += (("termios", "/sbin/termiostest"),)
    if "pthread" in images:
        paths += (("pthread", "/sbin/pthreadtest"),)
    if "sockets" in images:
        paths += (("sockets", "/sbin/socktest"),)
    if "ptrace_coredump" in images:
        paths += (("ptrace_coredump", "/sbin/ptracetest"),)
    if "shutdown" in images:
        paths += (("shutdown", "/sbin/shutdowntest"),)
    if "sysinfo" in images:
        paths += (("sysinfo", "/sbin/sysinfotest"),)
    if "smp" in images:
        paths += (("smp", "/sbin/smptest"),)
    if "net" in images:
        paths += (("net", "/sbin/nettest"),)
    if "virtio_periph" in images:
        paths += (("virtio_periph", "/sbin/virtioperiphtest"),)
    if "storage" in images:
        paths += (("storage", "/sbin/storagetest"),)
    if "posix_libc_probe" in images:
        paths += (("posix_libc_probe", "/sbin/posixtest"),)
    if "posix_sysdb_probe" in images:
        paths += (("posix_sysdb_probe", "/sbin/sysdbtest"),)
    if "posix_shell_unlink" in images:
        paths += (("posix_shell_unlink", "/sbin/rmtmp"),)
    if "posix_ext_utils_probe" in images:
        paths += (("posix_ext_utils_probe", "/sbin/xutilstest"),)
    if "posix_lang_utils_probe" in images:
        paths += (("posix_lang_utils_probe", "/sbin/lutilstest"),)
    if "posix_base_utils_probe" in images:
        paths += (("posix_base_utils_probe", "/sbin/butilstest"),)
    if "posix_conformance" in images:
        paths += (("posix_conformance", "/sbin/conftest"),)
    if "dlfcn" in images:
        paths += (("dlfcn", "/sbin/dltest"),)
    if "math" in images:
        paths += (("math", "/sbin/mathtest"),)
    if "rt_signals" in images:
        paths += (("rt_signals", "/sbin/rttest"),)
    if "aio" in images:
        paths += (("aio", "/sbin/aiotest"),)
    if set(images) != {role for role, _ in paths}:
        raise ElfFormatError("userland application set is incomplete")
    snapshots = {
        role: _checked_snapshot(images[role], role)
        for role, _ in paths
    }
    entries = [
        {"path": "/", "type": "directory", "mode": "0755"},
        {"path": "/bin", "type": "directory", "mode": "0755"},
        {"path": "/etc", "type": "directory", "mode": "0755"},
        {"path": "/sbin", "type": "directory", "mode": "0755"},
    ]
    shared_items = list(shared_libs.items()) if shared_libs else []
    if shared_items:
        entries.append({"path": "/lib", "type": "directory", "mode": "0755"})
    with tempfile.TemporaryDirectory(prefix="micros-userland-seed-") as temporary:
        root = Path(temporary)
        for role, path in paths:
            source = f"{role}.elf"
            (root / source).write_bytes(snapshots[role])
            entries.append({
                "path": path,
                "type": "file",
                "mode": "0555",
                "source": source,
            })
        for idx, (target_path, raw_bytes) in enumerate(shared_items):
            if not target_path.startswith("/lib/") or not target_path[5:] or "/" in target_path[5:]:
                raise ElfFormatError(f"shared library path must be under /lib/: {target_path}")
            validated = _validate_shared_library_bytes(raw_bytes, target_path)
            source = f"shlib_{idx}.so"
            (root / source).write_bytes(validated)
            entries.append({
                "path": target_path,
                "type": "file",
                "mode": "0555",
                "source": source,
            })
        (root / "motd").write_bytes(b"micros mfs\n" if (mfs_root or full_os) else b"micros ramfs\n")
        entries.append({
            "path": "/etc/motd",
            "type": "file",
            "mode": "0444",
            "source": "motd",
        })
        manifest = root / "seed.json"
        manifest.write_text(
            json.dumps(
                {"version": 1, "entries": entries},
                sort_keys=True,
            ),
            encoding="utf-8",
        )
        return generate_ramfs_seed.build_seed(manifest, root)


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Seed the checked init, shell, and basic commands.",
    )
    for role, _ in APPLICATION_PATHS:
        parser.add_argument(
            f"--{role}-elf",
            required=(role not in ("echo", "cat", "ls", "ps")),
            type=Path,
        )
    parser.add_argument("--mfs-root", action="store_true")
    parser.add_argument("--full-os", action="store_true")
    parser.add_argument("--mfs-probe-elf", type=Path)
    parser.add_argument("--vm-fault-probe-elf", type=Path)
    parser.add_argument("--vfs-posix-probe-elf", type=Path)
    parser.add_argument("--exec-probe-elf", type=Path)
    parser.add_argument("--fork-probe-elf", type=Path)
    parser.add_argument("--signals-probe-elf", type=Path)
    parser.add_argument("--job-control-probe-elf", type=Path)
    parser.add_argument("--credentials-probe-elf", type=Path)
    parser.add_argument("--timers-probe-elf", type=Path)
    parser.add_argument("--termios-elf", type=Path)
    parser.add_argument("--pthread-elf", type=Path)
    parser.add_argument("--sockets-elf", type=Path)
    parser.add_argument("--ptrace-coredump-elf", type=Path)
    parser.add_argument("--shutdown-elf", type=Path)
    parser.add_argument("--sysinfo-elf", type=Path)
    parser.add_argument("--smp-elf", type=Path)
    parser.add_argument("--net-elf", type=Path)
    parser.add_argument("--virtio-periph-elf", type=Path)
    parser.add_argument("--storage-elf", type=Path)
    parser.add_argument("--posix-libc-probe-elf", type=Path)
    parser.add_argument("--posix-sysdb-probe-elf", type=Path)
    parser.add_argument("--posix-shell-unlink-elf", type=Path)
    parser.add_argument("--posix-utils-elf", type=Path)
    parser.add_argument("--posix-ext-utils-elf", type=Path)
    parser.add_argument("--posix-ext-utils-probe-elf", type=Path)
    parser.add_argument("--posix-lang-utils-elf", type=Path)
    parser.add_argument("--posix-lang-utils-probe-elf", type=Path)
    parser.add_argument("--posix-base-utils-elf", type=Path)
    parser.add_argument("--posix-base-utils-probe-elf", type=Path)
    parser.add_argument("--posix-dev-utils-elf", type=Path)
    parser.add_argument("--posix-conformance-elf", type=Path)
    parser.add_argument("--dlfcn-elf", type=Path)
    parser.add_argument("--math-elf", type=Path)
    parser.add_argument("--rt-signals-elf", type=Path)
    parser.add_argument("--aio-elf", type=Path)
    parser.add_argument("--shared-lib", action="append", default=[])
    parser.add_argument("--output", required=True, type=Path)
    arguments = parser.parse_args(argv)
    try:
        images = {}
        for role, _ in APPLICATION_PATHS:
            path = getattr(arguments, f"{role}_elf")
            if path is not None:
                images[role] = check_application_elf.load_validated_elf(path)
        if arguments.mfs_probe_elf is not None:
            images["mfs_probe"] = check_application_elf.load_validated_elf(arguments.mfs_probe_elf)
        if arguments.vm_fault_probe_elf is not None:
            images["vm_fault_probe"] = check_application_elf.load_validated_elf(arguments.vm_fault_probe_elf)
        if arguments.vfs_posix_probe_elf is not None:
            images["vfs_posix_probe"] = check_application_elf.load_validated_elf(arguments.vfs_posix_probe_elf)
        if arguments.exec_probe_elf is not None:
            images["exec_probe"] = check_application_elf.load_validated_elf(arguments.exec_probe_elf)
        if arguments.fork_probe_elf is not None:
            images["fork_probe"] = check_application_elf.load_validated_elf(arguments.fork_probe_elf)
        if arguments.signals_probe_elf is not None:
            images["signals_probe"] = check_application_elf.load_validated_elf(arguments.signals_probe_elf)
        if arguments.job_control_probe_elf is not None:
            images["job_control_probe"] = check_application_elf.load_validated_elf(arguments.job_control_probe_elf)
        if arguments.credentials_probe_elf is not None:
            images["credentials_probe"] = check_application_elf.load_validated_elf(arguments.credentials_probe_elf)
        if arguments.timers_probe_elf is not None:
            images["timers_probe"] = check_application_elf.load_validated_elf(arguments.timers_probe_elf)
        if arguments.termios_elf is not None:
            images["termios"] = check_application_elf.load_validated_elf(arguments.termios_elf)
        if arguments.pthread_elf is not None:
            images["pthread"] = check_application_elf.load_validated_elf(arguments.pthread_elf)
        if arguments.sockets_elf is not None:
            images["sockets"] = check_application_elf.load_validated_elf(arguments.sockets_elf)
        if arguments.ptrace_coredump_elf is not None:
            images["ptrace_coredump"] = check_application_elf.load_validated_elf(arguments.ptrace_coredump_elf)
        if arguments.shutdown_elf is not None:
            images["shutdown"] = check_application_elf.load_validated_elf(arguments.shutdown_elf)
        if arguments.sysinfo_elf is not None:
            images["sysinfo"] = check_application_elf.load_validated_elf(arguments.sysinfo_elf)
        if arguments.smp_elf is not None:
            images["smp"] = check_application_elf.load_validated_elf(arguments.smp_elf)
        if arguments.net_elf is not None:
            images["net"] = check_application_elf.load_validated_elf(arguments.net_elf)
        if arguments.virtio_periph_elf is not None:
            images["virtio_periph"] = check_application_elf.load_validated_elf(arguments.virtio_periph_elf)
        if arguments.storage_elf is not None:
            images["storage"] = check_application_elf.load_validated_elf(arguments.storage_elf)
        if arguments.posix_libc_probe_elf is not None:
            images["posix_libc_probe"] = check_application_elf.load_validated_elf(arguments.posix_libc_probe_elf)
        if arguments.posix_sysdb_probe_elf is not None:
            images["posix_sysdb_probe"] = check_application_elf.load_validated_elf(arguments.posix_sysdb_probe_elf)
        if arguments.posix_shell_unlink_elf is not None:
            images["posix_shell_unlink"] = check_application_elf.load_validated_elf(arguments.posix_shell_unlink_elf)
        if arguments.posix_utils_elf is not None:
            images["posix_utils"] = check_application_elf.load_validated_elf(arguments.posix_utils_elf)
        if arguments.posix_ext_utils_elf is not None:
            images["posix_ext_utils"] = check_application_elf.load_validated_elf(arguments.posix_ext_utils_elf)
        if arguments.posix_ext_utils_probe_elf is not None:
            images["posix_ext_utils_probe"] = check_application_elf.load_validated_elf(arguments.posix_ext_utils_probe_elf)
        if arguments.posix_lang_utils_elf is not None:
            images["posix_lang_utils"] = check_application_elf.load_validated_elf(arguments.posix_lang_utils_elf)
        if arguments.posix_lang_utils_probe_elf is not None:
            images["posix_lang_utils_probe"] = check_application_elf.load_validated_elf(arguments.posix_lang_utils_probe_elf)
        if arguments.posix_base_utils_elf is not None:
            images["posix_base_utils"] = check_application_elf.load_validated_elf(arguments.posix_base_utils_elf)
        if arguments.posix_base_utils_probe_elf is not None:
            images["posix_base_utils_probe"] = check_application_elf.load_validated_elf(arguments.posix_base_utils_probe_elf)
        if arguments.posix_dev_utils_elf is not None:
            images["posix_dev_utils"] = check_application_elf.load_validated_elf(arguments.posix_dev_utils_elf)
        if arguments.posix_conformance_elf is not None:
            images["posix_conformance"] = check_application_elf.load_validated_elf(arguments.posix_conformance_elf)
        if arguments.dlfcn_elf is not None:
            images["dlfcn"] = check_application_elf.load_validated_elf(arguments.dlfcn_elf)
        if arguments.math_elf is not None:
            images["math"] = check_application_elf.load_validated_elf(arguments.math_elf)
        if arguments.rt_signals_elf is not None:
            images["rt_signals"] = check_application_elf.load_validated_elf(arguments.rt_signals_elf)
        if arguments.aio_elf is not None:
            images["aio"] = check_application_elf.load_validated_elf(arguments.aio_elf)
        shared_libs = {}
        for spec in arguments.shared_lib:
            if "=" not in spec:
                raise ElfFormatError(f"invalid --shared-lib specification: {spec}")
            target_path, src_path = spec.split("=", 1)
            shared_libs[target_path] = Path(src_path).read_bytes()
        seed = build_userland_seed(
            images,
            mfs_root=arguments.mfs_root,
            full_os=arguments.full_os,
            shared_libs=shared_libs,
        )
        arguments.output.parent.mkdir(parents=True, exist_ok=True)
        arguments.output.write_bytes(seed)
    except (
        OSError,
        ElfFormatError,
        generate_ramfs_seed.SeedError,
        struct.error,
    ) as error:
        print(
            f"userland seed generation failed: {error}",
            file=sys.stderr,
        )
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

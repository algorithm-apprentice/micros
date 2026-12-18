#!/usr/bin/env -S python3.15 -E -S -B

from __future__ import annotations

import argparse
from pathlib import Path
import struct
import sys

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import check_application_elf
from tools import check_user_elf
from tools import generate_bootstrap_fixture
from tools.user_elf_format import ElfFormatError
from tools.user_elf_parse import load_elf


CORE_SERVICES = (
    ("launcher", 1, "BOOTSTRAP_LAUNCHER", 0, "CONTROLLER", 1),
    ("vm", 2, "VM", 1, "VM", 1),
    ("pm", 3, "PM", 2, "PM", 1),
    ("tty", 4, "TTY", 4, "CONSOLE_OWNER", 1),
)
RAMFS_SERVICES = CORE_SERVICES + (
    ("ramfs", 5, "RAMFS", 8, None, 1),
    ("vfs", 6, "VFS", 16, None, 1),
)
NET_SERVICES = RAMFS_SERVICES + (
    ("net", 7, "NET", 32, None, 1),
)
MFS_SERVICES = CORE_SERVICES + (
    ("blk", 5, "BLK", 8, None, 1),
    ("vfs", 6, "VFS", 64, None, 1),
    ("mfs", 7, "MFS", 16, None, 1),
)
FULL_OS_SERVICES = MFS_SERVICES + (
    ("net", 8, "NET", 32, None, 1),
    ("ds", 9, "DS", 128, None, 1),
    ("sched", 10, "SCHED", 256, None, 1),
    ("rs", 11, "RS", 768, None, 1),
)
FIXED_LIMITS = {
    "vm": 896, "pm": 64, "ramfs": 192, "vfs": 512, "blk": 96, "mfs": 192, "net": 160,
    "ds": 64, "sched": 32, "rs": 48,
}
OBJECTS = (
    ("vm", "service_context", "VM_CONTEXT"),
    ("pm", "service_context", "PM_CONTEXT"),
    ("tty", "tty_service", "TTY_STATE"),
    ("tty", "tty_uart", "TTY_UART"),
    ("vfs", "vfs_state", "VFS_STATE"),
)
REPORT_SYMBOL = "micros_init_shell_report"
REPORT_BYTES = struct.pack("<II", 0x00100073, 0x00008067)


def _service_descriptors(images, services):
    descriptors = {}
    limits = {}
    for role, _, _, _, _, stack in services:
        descriptor = generate_bootstrap_fixture._validated_descriptor(
            images[role],
            "init_shell_" + role,
        )
        if (descriptor["vm_boot_info_address"] != 0) != (role == "vm"):
            raise ElfFormatError(f"wrong VM boot metadata for {role}")
        required = descriptor["page_count"] + stack + int(role == "launcher")
        limit = FIXED_LIMITS.get(role, required)
        if required > limit:
            raise ElfFormatError(f"{role} resident page limit exceeded")
        if role == "tty" and descriptor["image_end"] > 0x7FFFE000:
            raise ElfFormatError("TTY image overlaps its fixed UART mapping")
        descriptors[role] = descriptor
        limits[role] = limit
    if sum(limits.values()) > 4096:
        raise ElfFormatError("aggregate user page limit exceeds 4096 pages")
    return descriptors, limits


def _writable_object(descriptor, role, name):
    symbol = descriptor["symbols"].get(name)
    if (
        symbol is None
        or symbol.symbol_type != 1
        or symbol.size == 0
        or symbol.value % 8 != 0
    ):
        raise ElfFormatError(f"missing or invalid {role} state object: {name}")
    if not any(
        program.flags
        == check_user_elf.PROGRAM_READ | check_user_elf.PROGRAM_WRITE
        and symbol.value >= program.virtual_address
        and symbol.size
        <= program.virtual_address + program.memory_size - symbol.value
        for program in descriptor["loads"]
    ):
        raise ElfFormatError(f"{role} state object is not wholly writable: {name}")
    return symbol


def _application_report(image, role):
    errors = check_application_elf.validate_elf(image)
    if errors:
        raise ElfFormatError(f"{role} application: " + "; ".join(errors))
    symbol = check_user_elf.defined_symbols(image).get(REPORT_SYMBOL)
    if (
        symbol is None
        or symbol.symbol_type != 2
        or symbol.size != len(REPORT_BYTES)
        or symbol.value % 4 != 0
    ):
        raise ElfFormatError("missing or invalid init shell report symbol")
    if not any(
        program.flags
        == check_user_elf.PROGRAM_READ | check_user_elf.PROGRAM_EXECUTE
        and symbol.value >= program.virtual_address
        and symbol.size
        <= program.virtual_address + program.file_size - symbol.value
        for program in image.programs
    ):
        raise ElfFormatError("init shell report is outside file-backed RX bytes")
    if (
        check_user_elf._program_file_bytes(
            image,
            symbol.value,
            symbol.size,
        )
        != REPORT_BYTES
    ):
        raise ElfFormatError("init shell report instructions are not exact")
    return symbol.value


def _render_images(descriptors, services):
    output = []
    for role, _, _, _, _, _ in services:
        output.extend(
            generate_bootstrap_fixture._render_segment_bytes(
                descriptors[role],
            ),
        )
    output.extend((
        "const struct micros_bootstrap_image",
        "    micros_init_shell_boot_images"
        "[MICROS_INIT_SHELL_SERVICE_COUNT] = {",
    ))
    for role, service_id, _, _, _, _ in services:
        output.extend(
            generate_bootstrap_fixture._render_image(
                descriptors[role],
                100 + service_id,
            ),
        )
    return [*output, "};", ""]


def _render_manifest_entry(service, limit):
    role, service_id, profile, prerequisites, flag, stack = service
    name = "bootstrap-launcher" if role == "launcher" else role
    output = [
        "        {",
        f"            .service_id = {service_id},",
        f"            .image_id = {100 + service_id},",
        f"            .process_slot = {service_id - 1},",
        f"            .stack_page_count = {stack},",
        f"            .profile_id = MICROS_PRIVILEGE_PROFILE_{profile},",
        f'            .service_name = "{name}",',
        f'            .profile_name = "{profile}",',
        f"            .user_page_limit = {limit},",
        f"            .prerequisites = UINT64_C({prerequisites}),",
    ]
    if flag is not None:
        output.append(
            f"            .role_flags = MICROS_BOOTSTRAP_ROLE_{flag},",
        )
    if role != "launcher":
        output.append(
            "            .ready_timeout_counter_ticks = "
            "MICROS_INIT_SHELL_READY_TIMEOUT,",
        )
    if role == "tty":
        output.extend((
            "            .irq_source = MICROS_TTY_UART_IRQ_SOURCE,",
            "            .device_base = MICROS_TTY_UART_PHYSICAL_BASE,",
            "            .device_length = MICROS_TTY_UART_MAPPED_LENGTH,",
        ))
    return [*output, "        },"]


def _render_manifest(limits, services):
    output = [
        "const struct micros_bootstrap_manifest "
        "micros_init_shell_boot_manifest = {",
        "    .header = {",
        "        .magic = MICROS_BOOTSTRAP_MANIFEST_MAGIC,",
        "        .version = MICROS_BOOTSTRAP_MANIFEST_VERSION,",
        "        .header_size = MICROS_BOOTSTRAP_MANIFEST_HEADER_SIZE,",
        "        .entry_size = MICROS_BOOTSTRAP_MANIFEST_ENTRY_SIZE,",
        "        .entry_capacity = MICROS_BOOTSTRAP_SERVICE_CAPACITY,",
        f"        .entry_count = {len(services)},",
        f"        .total_user_page_limit = {sum(limits.values())},",
        "        .manifest_size = MICROS_BOOTSTRAP_MANIFEST_SIZE,",
        "    },",
        "    .entries = {",
    ]
    for service in services:
        output.extend(_render_manifest_entry(service, limits[service[0]]))
    return [*output, "    },", "};", ""]


def _render_objects(descriptors, services):
    ids = {role: service_id for role, service_id, *_ in services}
    root_object = (
        ("mfs", "service_state", "MFS_STATE") if "mfs" in ids
        else ("ramfs", "ramfs_state", "RAMFS_STATE")
    )
    output = [
        "const struct micros_init_shell_service_object",
        "    micros_init_shell_test_objects"
        "[MICROS_INIT_SHELL_OBJECT_COUNT] = {",
    ]
    for role, name, index in (*OBJECTS, root_object):
        symbol = _writable_object(descriptors[role], role, name)
        output.extend((
            f"    [MICROS_INIT_SHELL_OBJECT_{index}] = {{",
            f"        .service_id = {ids[role]},",
            f"        .address = UINT64_C(0x{symbol.value:016x}),",
            f"        .size = UINT64_C(0x{symbol.size:016x}),",
            "    },",
        ))
    return [*output, "};", ""]


def render_fixture(images):
    if "mfs" in images and "net" in images:
        services = FULL_OS_SERVICES
    elif "mfs" in images:
        services = MFS_SERVICES
    elif "net" in images:
        services = NET_SERVICES
    else:
        services = RAMFS_SERVICES
    roles = {service[0] for service in services}
    if set(images) - {"init", "mfs_probe"} != roles:
        raise ElfFormatError(
            "expected exactly one RAMFS, NET, MFS, or FULL_OS root topology"
        )
    if "mfs_probe" in images and ("init" not in images or "mfs" not in images):
        raise ElfFormatError("MFS probe reporting needs the MFS shell test image")
    descriptors, limits = _service_descriptors(images, services)
    output = [
        '#include "kernel/boot/init_shell_bootstrap.h"',
        '#include "micros/tty.h"',
        "",
    ]
    output.extend(_render_images(descriptors, services))
    output.extend(_render_manifest(limits, services))
    if "init" in images:
        report = _application_report(images["init"], "init")
        output.extend(('#include "kernel/tests/shell/shell_test_fixture.h"', ""))
        output.extend(_render_objects(descriptors, services))
        output.extend((
            "const uint64_t micros_init_shell_report_address =",
            f"    UINT64_C(0x{report:016x});",
            "",
        ))
    if "mfs_probe" in images:
        report = _application_report(images["mfs_probe"], "mfs probe")
        output.extend((
            "const uint64_t micros_mfs_probe_report_address =",
            f"    UINT64_C(0x{report:016x});",
            "",
        ))
    return "\n".join(output)


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Generate the checked init and shell boot images and manifest.",
    )
    common = (*[service[0] for service in CORE_SERVICES], "vfs")
    optional = ("ramfs", "blk", "mfs", "net", "ds", "sched", "rs", "init", "mfs_probe")
    for role in (*common, *optional):
        parser.add_argument(f"--{role.replace('_', '-')}-elf", required=role in common, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    arguments = parser.parse_args(argv)
    try:
        images = {
            role: load_elf(getattr(arguments, role + "_elf"))
            for role in (*common, *optional)
            if getattr(arguments, role + "_elf") is not None
        }
        content = render_fixture(images)
        arguments.output.parent.mkdir(parents=True, exist_ok=True)
        arguments.output.write_text(content, encoding="utf-8")
    except (OSError, ElfFormatError, struct.error) as error:
        print(
            f"init shell fixture generation failed: {error}",
            file=sys.stderr,
        )
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

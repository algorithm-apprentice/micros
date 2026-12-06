#!/usr/bin/env -S python3.15 -E -S -B

from __future__ import annotations

import argparse
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import check_user_elf
from tools import generate_bootstrap_fixture


REPORT_SYMBOL = "micros_rs_service_test_report"
DS_RESIDENT_PAGE_LIMIT = 64
SCHED_RESIDENT_PAGE_LIMIT = 32
RS_RESIDENT_PAGE_LIMIT = 48
CONTROLLER_RESIDENT_PAGE_LIMIT = 24
DEPENDENCY_RESIDENT_PAGE_LIMIT = 32
BOOTSTRAP_TOTAL_USER_PAGE_LIMIT = 4096
BYTES_PER_LINE = 12

ROLES = (
    "launcher",
    "vm",
    "controller",
    "ds",
    "sched",
    "dependency",
    "rs",
)


def render_embedded_worker(elf_bytes: bytes) -> str:
    if not elf_bytes:
        raise ValueError("RS test worker ELF must not be empty")
    lines = [
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "_Alignas(8) const uint8_t micros_rs_test_worker_elf[] = {",
    ]
    for offset in range(0, len(elf_bytes), BYTES_PER_LINE):
        chunk = elf_bytes[offset : offset + BYTES_PER_LINE]
        lines.append("    " + " ".join(f"0x{b:02x}," for b in chunk))
    lines.extend(
        [
            "};",
            "",
            f"const size_t micros_rs_test_worker_elf_size = {len(elf_bytes)};",
            "",
        ]
    )
    return "\n".join(lines)


def _build_descriptors(images):
    return {
        role: generate_bootstrap_fixture._validated_descriptor(
            images[role],
            "rs_test_" + role,
        )
        for role in ROLES
    }


def _validate_topology(descriptors):
    if descriptors["vm"]["vm_boot_info_address"] == 0:
        raise check_user_elf.ElfFormatError(
            "VM image has no boot-information object"
        )
    for role in ("launcher", "controller", "ds", "sched", "dependency", "rs"):
        if descriptors[role]["vm_boot_info_address"] != 0:
            raise check_user_elf.ElfFormatError(
                f"non-VM image has VM boot-information metadata: {role}"
            )
    if REPORT_SYMBOL not in descriptors["controller"]["symbols"]:
        raise check_user_elf.ElfFormatError(
            "missing RS service report symbol"
        )
    if descriptors["ds"]["page_count"] + 1 > DS_RESIDENT_PAGE_LIMIT:
        raise check_user_elf.ElfFormatError("DS resident page limit exceeded")
    if descriptors["sched"]["page_count"] + 1 > SCHED_RESIDENT_PAGE_LIMIT:
        raise check_user_elf.ElfFormatError("SCHED resident page limit exceeded")
    if descriptors["rs"]["page_count"] + 1 > RS_RESIDENT_PAGE_LIMIT:
        raise check_user_elf.ElfFormatError("RS resident page limit exceeded")
    if descriptors["controller"]["page_count"] + 1 > CONTROLLER_RESIDENT_PAGE_LIMIT:
        raise check_user_elf.ElfFormatError(
            "controller resident page limit exceeded"
        )
    if descriptors["dependency"]["page_count"] + 1 > DEPENDENCY_RESIDENT_PAGE_LIMIT:
        raise check_user_elf.ElfFormatError(
            "dependency resident page limit exceeded"
        )


def _page_limits(descriptors):
    limits = {
        "launcher": descriptors["launcher"]["page_count"] + 2,
        "vm": descriptors["vm"]["page_count"] + 1,
        "controller": CONTROLLER_RESIDENT_PAGE_LIMIT,
        "ds": DS_RESIDENT_PAGE_LIMIT,
        "sched": SCHED_RESIDENT_PAGE_LIMIT,
        "dependency": DEPENDENCY_RESIDENT_PAGE_LIMIT,
        "rs": RS_RESIDENT_PAGE_LIMIT,
    }
    total = sum(limits.values())
    if total > BOOTSTRAP_TOTAL_USER_PAGE_LIMIT:
        raise check_user_elf.ElfFormatError(
            "aggregate user page limit exceeds 4096 pages"
        )
    return limits, total


def render_fixture(images) -> str:
    descriptors = _build_descriptors(images)
    _validate_topology(descriptors)
    limits, total_limit = _page_limits(descriptors)

    output = [
        '#include "kernel/tests/rs/rs_service_test_fixture.h"',
        "",
        '#include "micros/bootstrap.h"',
        '#include "micros/endpoint.h"',
        "",
    ]
    for role in ROLES:
        output.extend(
            generate_bootstrap_fixture._render_segment_bytes(descriptors[role])
        )
    output.extend(
        (
            "const struct micros_bootstrap_image",
            "    micros_rs_service_test_images[",
            "        MICROS_RS_TEST_SERVICE_COUNT",
            "    ] = {",
        )
    )
    for index, role in enumerate(ROLES, start=101):
        output.extend(
            generate_bootstrap_fixture._render_image(descriptors[role], index)
        )
    output.extend(
        (
            "};",
            "",
            "const struct micros_bootstrap_manifest",
            "    micros_rs_service_test_manifest = {",
            "        .header = {",
            "            .magic = MICROS_BOOTSTRAP_MANIFEST_MAGIC,",
            "            .version = MICROS_BOOTSTRAP_MANIFEST_VERSION,",
            "            .header_size = MICROS_BOOTSTRAP_MANIFEST_HEADER_SIZE,",
            "            .entry_size = MICROS_BOOTSTRAP_MANIFEST_ENTRY_SIZE,",
            "            .entry_capacity = MICROS_BOOTSTRAP_SERVICE_CAPACITY,",
            "            .entry_count = MICROS_RS_TEST_SERVICE_COUNT,",
            f"            .total_user_page_limit = {total_limit},",
            "            .manifest_size = MICROS_BOOTSTRAP_MANIFEST_SIZE,",
            "        },",
            "        .entries = {",
            "            {",
            "                .service_id = MICROS_RS_TEST_LAUNCHER_SERVICE_ID,",
            "                .image_id = 101,",
            "                .process_slot = 0,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_BOOTSTRAP_LAUNCHER,",
            '                .service_name = "bootstrap-launcher",',
            '                .profile_name = "BOOTSTRAP_LAUNCHER",',
            f"                .user_page_limit = {limits['launcher']},",
            "                .role_flags = MICROS_BOOTSTRAP_ROLE_CONTROLLER,",
            "            },",
            "            {",
            "                .service_id = MICROS_RS_TEST_VM_SERVICE_ID,",
            "                .image_id = 102,",
            "                .process_slot = 1,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_VM,",
            '                .service_name = "vm",',
            '                .profile_name = "VM",',
            "                .prerequisites = UINT64_C(1),",
            "                .ready_timeout_counter_ticks = MICROS_RS_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['vm']},",
            "                .role_flags = MICROS_BOOTSTRAP_ROLE_VM,",
            "            },",
            "            {",
            "                .service_id = MICROS_RS_TEST_CONTROLLER_SERVICE_ID,",
            "                .image_id = 103,",
            "                .process_slot = 2,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_PM,",
            '                .service_name = "pm",',
            '                .profile_name = "PM",',
            "                .prerequisites = UINT64_C(1) << (MICROS_RS_TEST_VM_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_RS_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['controller']},",
            "                .role_flags = MICROS_BOOTSTRAP_ROLE_PM,",
            "            },",
            "            {",
            "                .service_id = MICROS_RS_TEST_DS_SERVICE_ID,",
            "                .image_id = 104,",
            "                .process_slot = 3,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_DS,",
            '                .service_name = "ds",',
            '                .profile_name = "DS",',
            "                .prerequisites = UINT64_C(1) << (MICROS_RS_TEST_CONTROLLER_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_RS_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['ds']},",
            "            },",
            "            {",
            "                .service_id = MICROS_RS_TEST_SCHED_SERVICE_ID,",
            "                .image_id = 105,",
            "                .process_slot = 4,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_SCHED,",
            '                .service_name = "sched",',
            '                .profile_name = "SCHED",',
            "                .prerequisites = UINT64_C(1) << (MICROS_RS_TEST_DS_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_RS_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['sched']},",
            "            },",
            "            {",
            "                .service_id = MICROS_RS_TEST_DEPENDENCY_SERVICE_ID,",
            "                .image_id = 106,",
            "                .process_slot = 5,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_VFS,",
            '                .service_name = "rs-test-dependency",',
            '                .profile_name = "VFS",',
            "                .prerequisites = UINT64_C(1) << (MICROS_RS_TEST_RS_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_RS_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['dependency']},",
            "            },",
            "            {",
            "                .service_id = MICROS_RS_TEST_RS_SERVICE_ID,",
            "                .image_id = 107,",
            "                .process_slot = 6,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_RS,",
            '                .service_name = "rs",',
            '                .profile_name = "RS",',
            "                .prerequisites = UINT64_C(1) << (MICROS_RS_TEST_SCHED_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_RS_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['rs']},",
            "            },",
            "        },",
            "    };",
            "",
            "const uint64_t micros_rs_service_test_report_address =",
            "    UINT64_C("
            f"0x{descriptors['controller']['symbols'][REPORT_SYMBOL].value:016x}"
            ");",
            "",
        )
    )
    return "\n".join(output)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        description="Generate the embedded seven-service RS QEMU test fixture or worker C array."
    )
    parser.add_argument("--embed-worker-elf", type=Path)
    parser.add_argument("--launcher-elf")
    parser.add_argument("--vm-elf")
    parser.add_argument("--controller-elf")
    parser.add_argument("--ds-elf")
    parser.add_argument("--sched-elf")
    parser.add_argument("--dependency-elf")
    parser.add_argument("--rs-elf")
    parser.add_argument("--output", required=True)
    arguments = parser.parse_args(argv)

    output_path = Path(arguments.output)
    output_path.parent.mkdir(parents=True, exist_ok=True)
    if arguments.embed_worker_elf is not None:
        rendered = render_embedded_worker(arguments.embed_worker_elf.read_bytes())
        output_path.write_text(rendered, encoding="ascii")
        return 0

    images = {
        "launcher": check_user_elf.load_elf(Path(arguments.launcher_elf)),
        "vm": check_user_elf.load_elf(Path(arguments.vm_elf)),
        "controller": check_user_elf.load_elf(Path(arguments.controller_elf)),
        "ds": check_user_elf.load_elf(Path(arguments.ds_elf)),
        "sched": check_user_elf.load_elf(Path(arguments.sched_elf)),
        "dependency": check_user_elf.load_elf(Path(arguments.dependency_elf)),
        "rs": check_user_elf.load_elf(Path(arguments.rs_elf)),
    }
    try:
        rendered = render_fixture(images)
    except check_user_elf.ElfFormatError as error:
        print(f"rs fixture error: {error}", file=sys.stderr)
        return 1
    output_path.write_text(rendered, encoding="ascii")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

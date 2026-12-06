#!/usr/bin/env -S python3.15 -E -S -B

from __future__ import annotations

import argparse
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import check_user_elf
from tools import generate_bootstrap_fixture


REPORT_SYMBOL = "micros_blk_service_test_report"
DS_RESIDENT_PAGE_LIMIT = 64
BLK_RESIDENT_PAGE_LIMIT = 48
CLIENT_RESIDENT_PAGE_LIMIT = 24
BOOTSTRAP_TOTAL_USER_PAGE_LIMIT = 4096

ROLES = (
    "launcher",
    "vm",
    "client",
    "ds",
    "blk",
)


def _build_descriptors(images):
    return {
        role: generate_bootstrap_fixture._validated_descriptor(
            images[role],
            "blk_test_" + role,
        )
        for role in ROLES
    }


def _validate_topology(descriptors):
    if descriptors["vm"]["vm_boot_info_address"] == 0:
        raise check_user_elf.ElfFormatError(
            "VM image has no boot-information object"
        )
    for role in ("launcher", "client", "ds", "blk"):
        if descriptors[role]["vm_boot_info_address"] != 0:
            raise check_user_elf.ElfFormatError(
                f"non-VM image has VM boot-information metadata: {role}"
            )
    if REPORT_SYMBOL not in descriptors["client"]["symbols"]:
        raise check_user_elf.ElfFormatError(
            "missing BLK service report symbol"
        )
    if descriptors["ds"]["page_count"] + 1 > DS_RESIDENT_PAGE_LIMIT:
        raise check_user_elf.ElfFormatError("DS resident page limit exceeded")
    if descriptors["blk"]["page_count"] + 1 > BLK_RESIDENT_PAGE_LIMIT:
        raise check_user_elf.ElfFormatError("BLK resident page limit exceeded")
    if descriptors["client"]["page_count"] + 1 > CLIENT_RESIDENT_PAGE_LIMIT:
        raise check_user_elf.ElfFormatError(
            "client resident page limit exceeded"
        )


def _page_limits(descriptors):
    limits = {
        "launcher": descriptors["launcher"]["page_count"] + 2,
        "vm": descriptors["vm"]["page_count"] + 1,
        "client": CLIENT_RESIDENT_PAGE_LIMIT,
        "ds": DS_RESIDENT_PAGE_LIMIT,
        "blk": BLK_RESIDENT_PAGE_LIMIT,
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
        '#include "kernel/tests/blk/blk_service_test_fixture.h"',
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
            "    micros_blk_service_test_images[",
            "        MICROS_BLK_TEST_SERVICE_COUNT",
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
            "    micros_blk_service_test_manifest = {",
            "        .header = {",
            "            .magic = MICROS_BOOTSTRAP_MANIFEST_MAGIC,",
            "            .version = MICROS_BOOTSTRAP_MANIFEST_VERSION,",
            "            .header_size = MICROS_BOOTSTRAP_MANIFEST_HEADER_SIZE,",
            "            .entry_size = MICROS_BOOTSTRAP_MANIFEST_ENTRY_SIZE,",
            "            .entry_capacity = MICROS_BOOTSTRAP_SERVICE_CAPACITY,",
            "            .entry_count = MICROS_BLK_TEST_SERVICE_COUNT,",
            f"            .total_user_page_limit = {total_limit},",
            "            .manifest_size = MICROS_BOOTSTRAP_MANIFEST_SIZE,",
            "        },",
            "        .entries = {",
            "            {",
            "                .service_id = MICROS_BLK_TEST_LAUNCHER_SERVICE_ID,",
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
            "                .service_id = MICROS_BLK_TEST_VM_SERVICE_ID,",
            "                .image_id = 102,",
            "                .process_slot = 1,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_VM,",
            '                .service_name = "vm",',
            '                .profile_name = "VM",',
            "                .prerequisites = UINT64_C(1),",
            "                .ready_timeout_counter_ticks = MICROS_BLK_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['vm']},",
            "                .role_flags = MICROS_BOOTSTRAP_ROLE_VM,",
            "            },",
            "            {",
            "                .service_id = MICROS_BLK_TEST_CLIENT_SERVICE_ID,",
            "                .image_id = 103,",
            "                .process_slot = 2,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_PM,",
            '                .service_name = "pm",',
            '                .profile_name = "PM",',
            "                .prerequisites = UINT64_C(1) << (MICROS_BLK_TEST_VM_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_BLK_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['client']},",
            "                .role_flags = MICROS_BOOTSTRAP_ROLE_PM,",
            "            },",
            "            {",
            "                .service_id = MICROS_BLK_TEST_DS_SERVICE_ID,",
            "                .image_id = 104,",
            "                .process_slot = 3,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_DS,",
            '                .service_name = "ds",',
            '                .profile_name = "DS",',
            "                .prerequisites = UINT64_C(1) << (MICROS_BLK_TEST_CLIENT_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_BLK_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['ds']},",
            "                .role_flags = 0,",
            "            },",
            "            {",
            "                .service_id = MICROS_BLK_TEST_BLK_SERVICE_ID,",
            "                .image_id = 105,",
            "                .process_slot = 4,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_BLK,",
            '                .service_name = "blk",',
            '                .profile_name = "BLK",',
            "                .prerequisites = UINT64_C(1) << (MICROS_BLK_TEST_DS_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_BLK_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['blk']},",
            "                .role_flags = 0,",
            "            },",
            "        },",
            "    };",
            "",
            "const uint64_t micros_blk_service_test_report_address =",
            f"    UINT64_C(0x{descriptors['client']['symbols'][REPORT_SYMBOL].value:016x});",
            "",
        )
    )
    return "\n".join(output)


def parse_args(argv=None):
    parser = argparse.ArgumentParser(
        description="Generate the 5-service VirtIO-blk QEMU integration fixture"
    )
    parser.add_argument("--launcher-elf", required=True, type=Path)
    parser.add_argument("--vm-elf", required=True, type=Path)
    parser.add_argument("--client-elf", required=True, type=Path)
    parser.add_argument("--ds-elf", required=True, type=Path)
    parser.add_argument("--blk-elf", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    return parser.parse_args(argv)


def main(argv=None):
    args = parse_args(argv)
    images = {
        "launcher": check_user_elf.parse_elf(args.launcher_elf.read_bytes()),
        "vm": check_user_elf.parse_elf(args.vm_elf.read_bytes()),
        "client": check_user_elf.parse_elf(args.client_elf.read_bytes()),
        "ds": check_user_elf.parse_elf(args.ds_elf.read_bytes()),
        "blk": check_user_elf.parse_elf(args.blk_elf.read_bytes()),
    }
    rendered = render_fixture(images)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(rendered, encoding="ascii")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

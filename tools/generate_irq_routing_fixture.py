#!/usr/bin/env -S python3.15 -E -S -B

from __future__ import annotations

import argparse
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import check_user_elf
from tools import generate_bootstrap_fixture


REPORT_SYMBOL = "micros_irq_routing_test_report"
PEER_RESIDENT_PAGE_LIMIT = 24
CLIENT_RESIDENT_PAGE_LIMIT = 28
RS_RESIDENT_PAGE_LIMIT = 24
BLK_RESIDENT_PAGE_LIMIT = 28
BOOTSTRAP_TOTAL_USER_PAGE_LIMIT = 4096

ROLES = (
    "launcher",
    "vm",
    "peer",
    "tty",
    "client",
    "rs",
    "blk",
)


def _build_descriptors(images):
    return {
        role: generate_bootstrap_fixture._validated_descriptor(
            images[role],
            "irq_test_" + role,
        )
        for role in ROLES
    }


def _validate_topology(descriptors):
    if descriptors["vm"]["vm_boot_info_address"] == 0:
        raise check_user_elf.ElfFormatError(
            "VM image has no boot-information object"
        )
    for role in ("launcher", "peer", "tty", "client", "rs", "blk"):
        if descriptors[role]["vm_boot_info_address"] != 0:
            raise check_user_elf.ElfFormatError(
                f"non-VM image has VM boot-information metadata: {role}"
            )
    if REPORT_SYMBOL not in descriptors["client"]["symbols"]:
        raise check_user_elf.ElfFormatError(
            "missing IRQ routing test report symbol"
        )


def _page_limits(descriptors):
    limits = {
        "launcher": descriptors["launcher"]["page_count"] + 2,
        "vm": descriptors["vm"]["page_count"] + 1,
        "peer": max(PEER_RESIDENT_PAGE_LIMIT, descriptors["peer"]["page_count"] + 1),
        "tty": descriptors["tty"]["page_count"] + 2,
        "client": max(CLIENT_RESIDENT_PAGE_LIMIT, descriptors["client"]["page_count"] + 1),
        "rs": max(RS_RESIDENT_PAGE_LIMIT, descriptors["rs"]["page_count"] + 1),
        "blk": max(BLK_RESIDENT_PAGE_LIMIT, descriptors["blk"]["page_count"] + 1),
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
        '#include "kernel/tests/irq/irq_routing_test_fixture.h"',
        "",
        '#include "micros/bootstrap.h"',
        '#include "micros/endpoint.h"',
        '#include "micros/tty.h"',
        "",
    ]
    for role in ROLES:
        output.extend(
            generate_bootstrap_fixture._render_segment_bytes(descriptors[role])
        )
    output.extend(
        (
            "const struct micros_bootstrap_image",
            "    micros_irq_routing_test_images[",
            "        MICROS_IRQ_TEST_SERVICE_COUNT",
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
            "    micros_irq_routing_test_manifest = {",
            "        .header = {",
            "            .magic = MICROS_BOOTSTRAP_MANIFEST_MAGIC,",
            "            .version = MICROS_BOOTSTRAP_MANIFEST_VERSION,",
            "            .header_size = MICROS_BOOTSTRAP_MANIFEST_HEADER_SIZE,",
            "            .entry_size = MICROS_BOOTSTRAP_MANIFEST_ENTRY_SIZE,",
            "            .entry_capacity = MICROS_BOOTSTRAP_SERVICE_CAPACITY,",
            "            .entry_count = MICROS_IRQ_TEST_SERVICE_COUNT,",
            f"            .total_user_page_limit = {total_limit},",
            "            .manifest_size = MICROS_BOOTSTRAP_MANIFEST_SIZE,",
            "        },",
            "        .entries = {",
            "            {",
            "                .service_id = MICROS_IRQ_TEST_LAUNCHER_SERVICE_ID,",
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
            "                .service_id = MICROS_IRQ_TEST_VM_SERVICE_ID,",
            "                .image_id = 102,",
            "                .process_slot = 1,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_VM,",
            '                .service_name = "vm",',
            '                .profile_name = "VM",',
            "                .prerequisites = UINT64_C(1),",
            "                .ready_timeout_counter_ticks = MICROS_IRQ_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['vm']},",
            "                .role_flags = MICROS_BOOTSTRAP_ROLE_VM,",
            "            },",
            "            {",
            "                .service_id = MICROS_IRQ_TEST_PEER_SERVICE_ID,",
            "                .image_id = 103,",
            "                .process_slot = 2,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_PM,",
            '                .service_name = "pm",',
            '                .profile_name = "PM",',
            "                .prerequisites = UINT64_C(1) << (MICROS_IRQ_TEST_VM_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_IRQ_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['peer']},",
            "                .role_flags = MICROS_BOOTSTRAP_ROLE_PM,",
            "            },",
            "            {",
            "                .service_id = MICROS_IRQ_TEST_TTY_SERVICE_ID,",
            "                .image_id = 104,",
            "                .process_slot = 3,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_TTY,",
            '                .service_name = "tty",',
            '                .profile_name = "TTY",',
            "                .prerequisites = UINT64_C(1) << (MICROS_IRQ_TEST_PEER_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_IRQ_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['tty']},",
            "                .role_flags = MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER,",
            "                .irq_source = MICROS_TTY_UART_IRQ_SOURCE,",
            "                .device_base = MICROS_TTY_UART_PHYSICAL_BASE,",
            "                .device_length = MICROS_TTY_UART_MAPPED_LENGTH,",
            "            },",
            "            {",
            "                .service_id = MICROS_IRQ_TEST_CLIENT_SERVICE_ID,",
            "                .image_id = 105,",
            "                .process_slot = 4,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_VFS,",
            '                .service_name = "vfs",',
            '                .profile_name = "VFS",',
            "                .prerequisites = UINT64_C(1) << (MICROS_IRQ_TEST_TTY_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_IRQ_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['client']},",
            "                .role_flags = 0,",
            "            },",
            "            {",
            "                .service_id = MICROS_IRQ_TEST_RS_SERVICE_ID,",
            "                .image_id = 106,",
            "                .process_slot = 5,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_RS,",
            '                .service_name = "rs",',
            '                .profile_name = "RS",',
            "                .prerequisites = UINT64_C(1) << (MICROS_IRQ_TEST_CLIENT_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_IRQ_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['rs']},",
            "                .role_flags = 0,",
            "            },",
            "            {",
            "                .service_id = MICROS_IRQ_TEST_BLK_SERVICE_ID,",
            "                .image_id = 107,",
            "                .process_slot = 6,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_BLK,",
            '                .service_name = "blk",',
            '                .profile_name = "BLK",',
            "                .prerequisites = UINT64_C(1) << (MICROS_IRQ_TEST_RS_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_IRQ_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['blk']},",
            "                .role_flags = 0,",
            "            },",
            "        },",
            "    };",
            "",
            "const uint64_t micros_irq_routing_test_report_address =",
            f"    UINT64_C(0x{descriptors['client']['symbols'][REPORT_SYMBOL].value:016x});",
            "",
        )
    )
    return "\n".join(output)


def parse_args(argv=None):
    parser = argparse.ArgumentParser(
        description="Generate the 7-service dynamic IRQ routing QEMU fixture"
    )
    parser.add_argument("--launcher-elf", required=True, type=Path)
    parser.add_argument("--vm-elf", required=True, type=Path)
    parser.add_argument("--peer-elf", required=True, type=Path)
    parser.add_argument("--tty-elf", required=True, type=Path)
    parser.add_argument("--client-elf", required=True, type=Path)
    parser.add_argument("--rs-elf", required=True, type=Path)
    parser.add_argument("--blk-elf", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    return parser.parse_args(argv)


def main(argv=None):
    args = parse_args(argv)
    images = {
        "launcher": check_user_elf.parse_elf(args.launcher_elf.read_bytes()),
        "vm": check_user_elf.parse_elf(args.vm_elf.read_bytes()),
        "peer": check_user_elf.parse_elf(args.peer_elf.read_bytes()),
        "tty": check_user_elf.parse_elf(args.tty_elf.read_bytes()),
        "client": check_user_elf.parse_elf(args.client_elf.read_bytes()),
        "rs": check_user_elf.parse_elf(args.rs_elf.read_bytes()),
        "blk": check_user_elf.parse_elf(args.blk_elf.read_bytes()),
    }
    rendered = render_fixture(images)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(rendered, encoding="ascii")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

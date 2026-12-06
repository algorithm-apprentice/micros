#!/usr/bin/env -S python3.15 -E -S -B

from __future__ import annotations

import argparse
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import check_user_elf
from tools import generate_bootstrap_fixture


REPORT_SYMBOL = "micros_sched_service_test_report"
DS_RESIDENT_PAGE_LIMIT = 64
SCHED_RESIDENT_PAGE_LIMIT = 32
PEER_RESIDENT_PAGE_LIMIT = 16
BOOTSTRAP_TOTAL_USER_PAGE_LIMIT = 4096
TTY_UART_VIRTUAL_BASE = 0x000000007FFFE000

ROLES = (
    "launcher",
    "vm",
    "controller",
    "tty",
    "ds",
    "sched",
    "worker",
)


def _build_descriptors(images):
    return {
        role: generate_bootstrap_fixture._validated_descriptor(
            images[role],
            "sched_test_" + role,
        )
        for role in ROLES
    }


def _validate_topology(descriptors):
    if descriptors["vm"]["vm_boot_info_address"] == 0:
        raise check_user_elf.ElfFormatError(
            "VM image has no boot-information object"
        )
    for role in ("launcher", "controller", "tty", "ds", "sched", "worker"):
        if descriptors[role]["vm_boot_info_address"] != 0:
            raise check_user_elf.ElfFormatError(
                f"non-VM image has VM boot-information metadata: {role}"
            )
    if REPORT_SYMBOL not in descriptors["controller"]["symbols"]:
        raise check_user_elf.ElfFormatError(
            "missing SCHED service report symbol"
        )
    if descriptors["tty"]["image_end"] > TTY_UART_VIRTUAL_BASE:
        raise check_user_elf.ElfFormatError(
            "TTY image overlaps its fixed UART mapping"
        )
    if descriptors["ds"]["page_count"] + 1 > DS_RESIDENT_PAGE_LIMIT:
        raise check_user_elf.ElfFormatError(
            "DS resident page limit exceeded"
        )
    if descriptors["sched"]["page_count"] + 1 > SCHED_RESIDENT_PAGE_LIMIT:
        raise check_user_elf.ElfFormatError(
            "SCHED resident page limit exceeded"
        )
    for role in ("controller", "worker"):
        if descriptors[role]["page_count"] + 1 > PEER_RESIDENT_PAGE_LIMIT:
            raise check_user_elf.ElfFormatError(
                f"{role} resident page limit exceeded"
            )


def _page_limits(descriptors):
    limits = {
        "launcher": descriptors["launcher"]["page_count"] + 2,
        "vm": descriptors["vm"]["page_count"] + 1,
        "controller": PEER_RESIDENT_PAGE_LIMIT,
        "tty": descriptors["tty"]["page_count"] + 1,
        "ds": DS_RESIDENT_PAGE_LIMIT,
        "sched": SCHED_RESIDENT_PAGE_LIMIT,
        "worker": PEER_RESIDENT_PAGE_LIMIT,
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
        '#include "kernel/tests/sched/sched_service_test_fixture.h"',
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
            "    micros_sched_service_test_images[",
            "        MICROS_SCHED_TEST_SERVICE_COUNT",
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
            "    micros_sched_service_test_manifest = {",
            "        .header = {",
            "            .magic = MICROS_BOOTSTRAP_MANIFEST_MAGIC,",
            "            .version = MICROS_BOOTSTRAP_MANIFEST_VERSION,",
            "            .header_size = MICROS_BOOTSTRAP_MANIFEST_HEADER_SIZE,",
            "            .entry_size = MICROS_BOOTSTRAP_MANIFEST_ENTRY_SIZE,",
            "            .entry_capacity = MICROS_BOOTSTRAP_SERVICE_CAPACITY,",
            "            .entry_count = MICROS_SCHED_TEST_SERVICE_COUNT,",
            f"            .total_user_page_limit = {total_limit},",
            "            .manifest_size = MICROS_BOOTSTRAP_MANIFEST_SIZE,",
            "        },",
            "        .entries = {",
            "            {",
            "                .service_id = MICROS_SCHED_TEST_LAUNCHER_SERVICE_ID,",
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
            "                .service_id = MICROS_SCHED_TEST_VM_SERVICE_ID,",
            "                .image_id = 102,",
            "                .process_slot = 1,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_VM,",
            '                .service_name = "vm",',
            '                .profile_name = "VM",',
            "                .prerequisites = UINT64_C(1),",
            "                .ready_timeout_counter_ticks = MICROS_SCHED_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['vm']},",
            "                .role_flags = MICROS_BOOTSTRAP_ROLE_VM,",
            "            },",
            "            {",
            "                .service_id = MICROS_SCHED_TEST_CONTROLLER_SERVICE_ID,",
            "                .image_id = 103,",
            "                .process_slot = 2,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_PM,",
            '                .service_name = "pm",',
            '                .profile_name = "PM",',
            "                .prerequisites = UINT64_C(1) << (MICROS_SCHED_TEST_VM_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_SCHED_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['controller']},",
            "                .role_flags = MICROS_BOOTSTRAP_ROLE_PM,",
            "            },",
            "            {",
            "                .service_id = MICROS_SCHED_TEST_TTY_SERVICE_ID,",
            "                .image_id = 104,",
            "                .process_slot = 3,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_TTY,",
            '                .service_name = "tty",',
            '                .profile_name = "TTY",',
            "                .prerequisites = UINT64_C(1) << (MICROS_SCHED_TEST_CONTROLLER_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_SCHED_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['tty']},",
            "                .role_flags = MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER,",
            "                .irq_source = MICROS_TTY_UART_IRQ_SOURCE,",
            "                .device_base = MICROS_TTY_UART_PHYSICAL_BASE,",
            "                .device_length = MICROS_TTY_UART_MAPPED_LENGTH,",
            "            },",
            "            {",
            "                .service_id = MICROS_SCHED_TEST_DS_SERVICE_ID,",
            "                .image_id = 105,",
            "                .process_slot = 4,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_DS,",
            '                .service_name = "ds",',
            '                .profile_name = "DS",',
            "                .prerequisites = UINT64_C(1) << (MICROS_SCHED_TEST_TTY_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_SCHED_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['ds']},",
            "            },",
            "            {",
            "                .service_id = MICROS_SCHED_TEST_SCHED_SERVICE_ID,",
            "                .image_id = 106,",
            "                .process_slot = 5,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_SCHED,",
            '                .service_name = "sched",',
            '                .profile_name = "SCHED",',
            "                .prerequisites = UINT64_C(1) << (MICROS_SCHED_TEST_DS_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_SCHED_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['sched']},",
            "            },",
            "            {",
            "                .service_id = MICROS_SCHED_TEST_WORKER_SERVICE_ID,",
            "                .image_id = 107,",
            "                .process_slot = 6,",
            "                .stack_page_count = 1,",
            "                .profile_id = MICROS_PRIVILEGE_PROFILE_VFS,",
            '                .service_name = "sched-test-worker",',
            '                .profile_name = "VFS",',
            "                .prerequisites = UINT64_C(1) << (MICROS_SCHED_TEST_SCHED_SERVICE_ID - 1),",
            "                .ready_timeout_counter_ticks = MICROS_SCHED_TEST_READY_TIMEOUT,",
            f"                .user_page_limit = {limits['worker']},",
            "            },",
            "        },",
            "    };",
            "",
            "const uint64_t micros_sched_service_test_report_address =",
            "    UINT64_C("
            f"0x{descriptors['controller']['symbols'][REPORT_SYMBOL].value:016x}"
            ");",
            "",
        )
    )
    return "\n".join(output)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        description="Generate the embedded seven-service SCHED QEMU test fixture."
    )
    parser.add_argument("--launcher-elf", required=True)
    parser.add_argument("--vm-elf", required=True)
    parser.add_argument("--controller-elf", required=True)
    parser.add_argument("--tty-elf", required=True)
    parser.add_argument("--ds-elf", required=True)
    parser.add_argument("--sched-elf", required=True)
    parser.add_argument("--worker-elf", required=True)
    parser.add_argument("--output", required=True)
    arguments = parser.parse_args(argv)

    images = {
        "launcher": check_user_elf.load_elf(Path(arguments.launcher_elf)),
        "vm": check_user_elf.load_elf(Path(arguments.vm_elf)),
        "controller": check_user_elf.load_elf(Path(arguments.controller_elf)),
        "tty": check_user_elf.load_elf(Path(arguments.tty_elf)),
        "ds": check_user_elf.load_elf(Path(arguments.ds_elf)),
        "sched": check_user_elf.load_elf(Path(arguments.sched_elf)),
        "worker": check_user_elf.load_elf(Path(arguments.worker_elf)),
    }
    try:
        rendered = render_fixture(images)
    except check_user_elf.ElfFormatError as error:
        print(f"sched fixture error: {error}", file=sys.stderr)
        return 1
    output_path = Path(arguments.output)
    output_path.parent.mkdir(parents=True, exist_ok=True)
    output_path.write_text(rendered, encoding="ascii")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

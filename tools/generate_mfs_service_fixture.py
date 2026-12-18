#!/usr/bin/env -S python3.15 -E -S -B

import argparse
from pathlib import Path
import sys

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import check_user_elf, generate_bootstrap_fixture as bootstrap


# Ordered by bootstrap service ID. Extra installed profiles have no processes.
SERVICES = (
    ("launcher", "bootstrap-launcher", "BOOTSTRAP_LAUNCHER", None, "CONTROLLER", (), ""),
    ("vm", "vm", "VM", None, "VM", (1,), "BOOTSTRAP_LAUNCHER"),
    ("client", "pm", "PM", 24, "PM", (2,), "BOOTSTRAP_LAUNCHER VM VFS DS MFS"),
    ("ds", "ds", "DS", 64, None, (3,), "BOOTSTRAP_LAUNCHER"),
    ("blk", "blk", "BLK", 96, None, (4,), "BOOTSTRAP_LAUNCHER DS"),
    ("mfs", "mfs", "MFS", 192, None, (5,), "BOOTSTRAP_LAUNCHER BLK DS"),
)

SERVICE_OPS = "RECEIVE CALL REPLY REPLY_RECEIVE"
PROFILES = (
    ("BOOTSTRAP_LAUNCHER", "RECEIVE REPLY", "", "", "BOOTSTRAP_CONTROL"),
    ("VM", "RECEIVE CALL REPLY", "BOOTSTRAP_LAUNCHER", "", "VM_HANDOFF"),
    ("PM", SERVICE_OPS, SERVICES[2][6], "", "PM_CONTROL"),
    ("TTY", "RECEIVE CALL REPLY NOTIFY", "BOOTSTRAP_LAUNCHER", "VFS", "TTY_CONTROL"),
    ("RAMFS", SERVICE_OPS, "BOOTSTRAP_LAUNCHER", "", None),
    ("VFS", SERVICE_OPS, "BOOTSTRAP_LAUNCHER TTY RAMFS MFS", "", None),
    ("APPLICATION", "CALL", "PM VFS", "", None),
    ("DS", SERVICE_OPS + " NOTIFY", "BOOTSTRAP_LAUNCHER", "PM", None),
    ("BLK", SERVICE_OPS, SERVICES[4][6], "", "DEVICE_CONTROL"),
    ("MFS", SERVICE_OPS, SERVICES[5][6], "", None),
)


def target_mask(names):
    return " | ".join(
        f"(UINT32_C(1) << MICROS_PRIVILEGE_PROFILE_{name})" for name in names.split()
    ) or "0"


def render_fixture(images):
    descriptors = [
        bootstrap._validated_descriptor(images[role], f"mfs_test_{role}")
        for role, *_ in SERVICES
    ]
    report = descriptors[2]["symbols"].get("micros_mfs_service_test_report")
    if report is None:
        raise check_user_elf.ElfFormatError("missing MFS client report symbol")

    output = [
        '#include "kernel/boot/bootstrap_runtime.h"',
        '#include "kernel/boot/bootstrap_image.h"',
        "",
    ]
    entries = []
    expected = []
    policies = []
    limits = []
    for service_id, (spec, descriptor) in enumerate(zip(SERVICES, descriptors), 1):
        role, name, profile, budget, flag, deps, targets = spec
        image_pages = descriptor["page_count"] + (2 if role == "launcher" else 1)
        if (role == "vm") != bool(descriptor["vm_boot_info_address"]):
            raise check_user_elf.ElfFormatError(f"unexpected VM boot information in {role}")
        if budget is not None and image_pages > budget:
            raise check_user_elf.ElfFormatError(f"{role} exceeds its {budget}-page budget")
        limits.append(budget if budget is not None else image_pages)
        common = (
            f'.service_id = {service_id}, .image_id = {100 + service_id}, '
            f'.process_slot = {service_id - 1}, .profile_id = MICROS_PRIVILEGE_PROFILE_{profile},\n'
            f'        .service_name = "{name}", .profile_name = "{profile}",\n'
            f'        .prerequisites = {sum(1 << (dep - 1) for dep in deps)}, '
            f'.role_flags = {"MICROS_BOOTSTRAP_ROLE_" + flag if flag else "0"},'
        )
        entries.append(
            f"      {{ {common}\n        .stack_page_count = 1, .user_page_limit = {limits[-1]},\n"
            f"        .ready_timeout_counter_ticks = {300000000 if deps else 0}, }},"
        )
        expected.append(f"    {{ {common}\n        .call_targets = {target_mask(targets)}, }},")
        policies.append(
            f"    {{ .service_id = {service_id}, .priority = 8, .preemptible = true, "
            ".quantum_counter_ticks = 1000000 },"
        )
        output.extend(bootstrap._render_segment_bytes(descriptor))

    output.append("static const struct micros_bootstrap_image images[] = {")
    for image_id, descriptor in enumerate(descriptors, 101):
        output.extend(bootstrap._render_image(descriptor, image_id))
    output.extend((
        "};", "static const struct micros_bootstrap_manifest manifest = {",
        "    .header = { .magic = MICROS_BOOTSTRAP_MANIFEST_MAGIC,",
        "        .version = MICROS_BOOTSTRAP_MANIFEST_VERSION,",
        "        .header_size = MICROS_BOOTSTRAP_MANIFEST_HEADER_SIZE,",
        "        .entry_size = MICROS_BOOTSTRAP_MANIFEST_ENTRY_SIZE,",
        "        .entry_capacity = MICROS_BOOTSTRAP_SERVICE_CAPACITY,",
        f"        .entry_count = {len(SERVICES)}, .total_user_page_limit = {sum(limits)},",
        "        .manifest_size = MICROS_BOOTSTRAP_MANIFEST_SIZE },",
        "    .entries = {", *entries, "    },", "};",
        "static const struct micros_bootstrap_expected_service expected[] = {", *expected, "};",
        "static const struct micros_bootstrap_scheduler_policy policies[] = {", *policies, "};",
        "static const struct micros_privilege_profile profiles[] = {",
    ))
    for name, ops, calls, notifies, kernel in PROFILES:
        operations = " | ".join(f"MICROS_PRIVILEGE_OPERATION_{op}" for op in ops.split())
        kernel_operations = f"MICROS_KERNEL_OPERATION_{kernel}" if kernel else "0"
        output.extend((
            f'    {{ .id = MICROS_PRIVILEGE_PROFILE_{name}, .name = "{name}",',
            f"        .operations = {operations}, .call_targets = {target_mask(calls)},",
            f"        .notify_targets = {target_mask(notifies)}, .kernel_operations = {kernel_operations} }},",
        ))
    output.extend((
        "};", "const struct micros_bootstrap_runtime_config micros_mfs_test_config = {",
        "    .manifest = &manifest, .expected_services = expected, .images = images,",
        "    .profiles = profiles, .policies = policies,",
        "    .expected_service_count = sizeof(expected) / sizeof(expected[0]),",
        "    .image_count = sizeof(images) / sizeof(images[0]),",
        "    .profile_count = sizeof(profiles) / sizeof(profiles[0]),",
        "    .policy_count = sizeof(policies) / sizeof(policies[0]),",
        "    .scheduler_preemption_interval = 100000,", "};",
        f"const uint64_t micros_mfs_service_test_report_address = UINT64_C(0x{report.value:016x});", "",
    ))
    return "\n".join(output)


def main():
    parser = argparse.ArgumentParser(description="Generate a checked MFS service test image.")
    for role, *_ in SERVICES:
        parser.add_argument(f"--{role}-elf", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    try:
        images = {
            role: check_user_elf.load_validated_elf(getattr(args, f"{role}_elf"))
            for role, *_ in SERVICES
        }
        content = render_fixture(images)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(content, encoding="ascii")
    except (OSError, check_user_elf.ElfFormatError) as error:
        parser.exit(2, f"MFS fixture: {error}\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

"""Independent native PM admission/work bounds and passive product agreement."""

import json
from pathlib import Path
import re
import subprocess

from tests.host.evidence_records import record_fields
from tests.host.object_hart_validation_evidence import observation_symbols
from tests.host.runtime_memory_evidence import json_pairs
from tests.host.selected_address_space_evidence import native_symbols_tool
from tests.host.selected_pm_source import MOVEMENT_HELPERS
from tests.host.work_count_snapshots import compose_snapshots
from tests.host.work_count_types import Capture, Kind, Owner, Snapshot, Status
from tools.stack_artifact_files import read_regular


NATIVE_SOURCES = tuple("servers/pm/pm_" + part + ".c" for part in (
    "common", "core", "protocol", "validation", "spawn", "rollback", "exit", "wait",
    "coordinator", "coordinator_protocol", "coordinator_peers", "coordinator_spawn",
    "coordinator_rollback", "coordinator_requests", "coordinator_frontend",
    "coordinator_exit", "coordinator_wait", "service_requests",
)) + (
    "lib/spawn/spawn_request.c", "lib/spawn/spawn_stack_layout.c",
) + tuple("kernel/pm/pm_control_" + part + ".c" for part in (
    "core", "abi", "validation", "reservation", "execution", "activation", "exit",
    "runtime_core", "syscall_core",
)) + (
    "kernel/objects/kernel_objects.c", "kernel/scheduler/scheduler_core_validate.c",
    "kernel/endpoint/endpoint_object_validation.c", "kernel/vm/vm_handoff_core.c",
    "kernel/grant/grant.c",
    "kernel/pm/pm_control_runtime.c", "servers/pm/pm_service_fixture.c", "lib/runtime/memory.c",
)
PURE_HELPER_SOURCES = ("kernel/pm/pm_control_runtime.c", "servers/pm/pm_service_fixture.c")
NATIVE_SUBSETS = {path: tuple(MOVEMENT_HELPERS[path]) for path in PURE_HELPER_SOURCES}
OBSERVED_HEADERS = ("kernel/boot/bootstrap_control_internal.h",)
HEADER_DIRECTORIES = ("arch", "include", "kernel", "servers/pm")
EXTRA_HEADERS = (
    "lib/spawn/spawn_request.h", "lib/runtime/memory.h", "lib/vm/vm_keys.h", "lib/vm/vm_load_token.h",
    "tests/qemu/vm_validation_work.h", "tests/qemu/pm_service_protocol.h",
    "tests/qemu/vm_scratch_preemption_protocol.h", "tests/work/work_counts.h",
)
TARGETS = ("selected_pm_ordinary", "selected_pm_test")
PRODUCER = 0x504d30314e000001
KERNEL_AUDIT_OWNERS = (
    Owner.KERNEL_OBJECTS, Owner.KERNEL_SCHEDULER, Owner.KERNEL_ENDPOINT,
    Owner.KERNEL_GRANT, Owner.KERNEL_VM, Owner.KERNEL_PM,
)
OWNER_MASK = sum(1 << owner for owner in (
    *KERNEL_AUDIT_OWNERS, Owner.KERNEL_BOOT, Owner.PM_SERVICE, Owner.LIB_SPAWN, Owner.RUNTIME,
))
CASE_FIELDS = ("version", "case", "name", "result", "preserved", "before_state", "after_state")
WORK_FIELDS = ("version", "reserved0", "producer", "case", "owner_mask", "reserved1", "counts")
# Name, result, preserved, admission class. Bounds come from ADR-0141, not a captured run.
CASES = (
    ("caller-sparse", 0, 1, "point"), ("caller-dense", 0, 1, "point"),
    ("handle-dense", 0, 1, "point"), ("caller-stale", 5, 1, "point"),
    ("diagnostic", 0, 1, "diagnostic"),
    ("capacity-full", 4, 1, "search"), ("unrelated-record", 0, 1, "point"),
    ("reserve", 0, 0, "search"), ("reserve-kernel", 0, 0, "point"),
    ("prepare-image", 0, 0, "point"), ("freeze-mappings", 0, 0, "point"),
    ("prepare-descriptors", 0, 0, "point"), ("prepare-execution", 0, 0, "point"),
    ("caller-hidden", 5, 1, "point"), ("commit-hidden", 0, 0, "point"),
    ("activate", 0, 0, "point"), ("wait-begin", 0, 0, "linear"),
    ("exit-begin", 0, 0, "linear"), ("caller-closing", 5, 1, "point"),
    ("exit-detach", 0, 0, "point"), ("exit-release-vm", 0, 0, "point"),
    ("zombie", 0, 0, "linear"), ("wait-ready-lookup", 0, 1, "point"), ("wait-complete", 0, 0, "point"),
    ("coordinator-init", 0, 0, "composed"), ("coordinator-spawn", 0, 0, "composed"),
    ("coordinator-rollback", 0, 0, "composed"),
    ("service-version", 0, 1, "point"), ("service-caller", 0, 1, "point"),
    ("kernel-reserve", 0, 1, "kernel"), ("kernel-repeated-preflight", 0, 1, "kernel"),
    ("kernel-next-slot", 0, 1, "kernel"),
    ("kernel-failure-history", 4, 0, "mixed"), ("rollback-both-histories", 0, 0, "mixed"),
    ("cursor-wrap", 0, 0, "search"), ("exit-dense-reparent", 0, 0, "linear"),
    ("wait-early", 0, 0, "linear"), ("wait-last", 0, 0, "linear"),
    ("kernel-runtime-reserve-busy", 3, 1, "control"),
    ("kernel-runtime-abort-busy", 3, 1, "control"),
    ("kernel-prepare-plan", 0, 1, "control"),
    ("kernel-diagnostic", 0, 1, "kernel-diagnostic"),
    ("kernel-abort-prepared-plan", 0, 1, "control"),
    ("kernel-activate-plan", 0, 1, "control"),
    ("kernel-exit-begin-plan", 0, 1, "control"),
    ("kernel-exit-detach-plan", 0, 1, "control"),
    ("kernel-release-plan", 0, 1, "control"),
    ("kernel-abort-reserved-plan", 0, 1, "control"),
    ("kernel-authority", 0, 1, "authority"),
    ("kernel-output-plan", 0, 1, "output"),
    ("kernel-empty-slot", 0, 1, "control"),
)
SELECTOR_VISITS = {"wait-begin": 64, "wait-early": 2, "wait-last": 64}
KERNEL_SELECTOR_VISITS = {
    "kernel-reserve": 4, "kernel-repeated-preflight": 4, "kernel-next-slot": 1,
    "kernel-failure-history": 64, "rollback-both-histories": 1, "kernel-prepare-plan": 2,
}
MOVEMENT_KINDS = (Kind.COPIED_BYTE, Kind.CLEARED_BYTE, Kind.COPY_UNIT, Kind.CLEAR_UNIT)
MOVEMENT_OWNERS = tuple(Owner)
MOVEMENT_GEOMETRY = {
    **{
        "move-" + name + suffix: (operation, size, 0, 0)
        for name, operation in (
            ("core-copy", "copy"), ("core-clear", "fill"), ("output-copy", "copy"),
            ("runtime-clear", "fill"), ("common-clear", "fill"), ("service-clear", "fill"),
            ("service-copy", "copy"), ("service-fill", "fill"),
        )
        for suffix, size in (("-zero", 0), ("-word", 64))
    },
    "move-core-context": ("copy", 264, 0, 0),
    "move-core-state": ("fill", 216, 0, 0),
    "move-core-page": ("copy", 4096, 0, 0),
    "move-common-table": ("fill", 12976, 0, 0),
    "move-service-table": ("copy", 12976, 0, 0),
    "move-service-page": ("fill", 4096, 0, 0),
    "move-copy-prefix": ("copy", 63, 1, 1),
    "move-copy-tail": ("copy", 65, 0, 0),
    "move-copy-different": ("copy", 63, 1, 2),
    "move-fill-short": ("fill", 11, 1, 0),
    "move-fill-threshold": ("fill", 12, 1, 0),
    "move-fill-tail": ("fill", 14, 1, 0),
}
MOVEMENT_COMPOSED = {
    "move-snapshot-external": (271, 3825, 40, 957),
    "move-snapshot-self": (0, 3825, 0, 957),
    "move-snapshot-malformed": (0, 0, 0, 0),
    "move-snapshot-too-big": (0, 0, 0, 0),
    "move-output-chunks": (32, 0, 4, 0),
}
CASES += tuple((name, 0, int(size == 0), "movement")
               for name, (_, size, _, _) in MOVEMENT_GEOMETRY.items())
CASES += tuple((name, 0, int(name in ("move-snapshot-malformed", "move-snapshot-too-big")), "movement")
               for name in MOVEMENT_COMPOSED)


def expected_movement(name):
    if name in MOVEMENT_COMPOSED:
        return MOVEMENT_COMPOSED[name]
    geometry = MOVEMENT_GEOMETRY.get(name)
    if geometry is None:
        return None
    operation, size, destination, source = geometry
    width = 8 if operation == "copy" else 4
    words = max(0, (destination + size) // width - (destination + width - 1) // width)
    if operation == "copy" and destination % 8 != source % 8 or operation == "fill" and size < 12:
        words = 0
    units = size - (width - 1) * words
    return (size, 0, units, 0) if operation == "copy" else (0, size, 0, units)


def expected_cases():
    return tuple({"version": 1, "case": index, "name": name, "result": result, "preserved": preserved}
                 for index, (name, result, preserved, _) in enumerate(CASES, 1))


def work_totals(row):
    record_fields(row, WORK_FIELDS)
    if (any(type(row[key]) is not int for key in WORK_FIELDS if key != "counts")
        or type(row["counts"]) is not list or any(type(values) is not list for values in row["counts"])):
        raise ValueError("PM01 native work has malformed fields")
    snapshot = Snapshot(
        row["producer"], row["case"], row["owner_mask"], tuple(tuple(values) for values in row["counts"]),
        row["version"], row["reserved0"], row["reserved1"],
    )
    return compose_snapshots((Capture(Status.OK, snapshot),), capture_label=row["case"],
                             expected_producers={PRODUCER: OWNER_MASK})


def parse_native_output(output, channel):
    if channel not in ("ordinary", "work") or type(output) is not str or not output.endswith("\n"):
        raise ValueError("PM01 native transcript is incomplete or has an unknown channel")
    records, work = [], []
    lines = output.splitlines()
    for line in lines[:-1]:
        if line.startswith("MICROS_PM01_CASE "):
            if channel == "work" and len(work) != len(records):
                raise ValueError("PM01 case omitted its work snapshot")
            row = json.loads(line.removeprefix("MICROS_PM01_CASE "), object_pairs_hook=json_pairs)
            record_fields(row, CASE_FIELDS)
            if (any(type(row[key]) is not int or not 0 <= row[key] < 1 << 64
                    for key in CASE_FIELDS if key != "name")
                or type(row["name"]) is not str or re.fullmatch(r"[a-z-]+", row["name"]) is None
                or row["case"] != len(records) + 1):
                raise ValueError("PM01 native case has malformed fields or order")
            records.append(row)
        elif line.startswith("MICROS_PM01_WORK "):
            row = json.loads(line.removeprefix("MICROS_PM01_WORK "), object_pairs_hook=json_pairs)
            work_totals(row)
            if channel != "work" or row["case"] != len(records) or len(work) + 1 != len(records):
                raise ValueError("PM01 work belongs to another or duplicate case")
            work.append(row)
        else:
            raise ValueError("PM01 native transcript contains an unknown record")
    identities = tuple({key: value for key, value in row.items()
                        if key not in ("before_state", "after_state")} for row in records)
    if (identities != expected_cases() or lines[-1:] != ["MICROS_PM01_NATIVE_PASS cases=" + str(len(CASES))]
        or channel == "work" and len(work) != len(records)):
        raise ValueError("PM01 native evidence omits or changes an independent case")
    return tuple(records), tuple(work)


def work_failures(records, work):
    if len(records) != len(CASES) or len(work) != len(CASES):
        raise ValueError("PM01 requires the complete independent case set")
    failures = []
    for row, capture, spec in zip(records, work, CASES, strict=True):
        if row["name"] != spec[0] or row["case"] != capture["case"]:
            raise ValueError("PM01 native work borrowed another case")
        totals = work_totals(capture)
        movement = expected_movement(row["name"])
        if movement is not None:
            actual = tuple(sum(totals.per_owner[owner][kind] for owner in MOVEMENT_OWNERS)
                           for kind in MOVEMENT_KINDS)
            runtime = tuple(totals.per_owner[Owner.RUNTIME][kind] for kind in MOVEMENT_KINDS)
            if actual != movement:
                failures.append((row["name"], "movement-bytes-units", actual, movement))
            if runtime != movement:
                failures.append((row["name"], "runtime-movement-owner", runtime, movement))
        pm = totals.per_owner[Owner.PM_SERVICE]
        expected_visits = SELECTOR_VISITS.get(row["name"], 0)
        if pm[Kind.RANGE_VISIT] != expected_visits:
            failures.append((row["name"], "wait-selector-visits", pm[Kind.RANGE_VISIT], expected_visits))
        expected_audits = int(spec[3] == "diagnostic")
        if pm[Kind.COMPLETE_VALIDATOR_CALL] != expected_audits:
            failures.append((row["name"], "pm-audits", pm[Kind.COMPLETE_VALIDATOR_CALL], expected_audits))
        if spec[3] == "point":
            bounds = ((Kind.RECORD_VISIT, 8), (Kind.INDEX_PROBE, 4))
        elif spec[3] == "search":
            bounds = ((Kind.RECORD_VISIT, 64 + 12),)
        elif spec[3] in ("linear", "composed", "mixed"):
            bounds = ((Kind.RECORD_VISIT, 32 * 64 + 64),)
        else:
            bounds = ()
        for kind, maximum in bounds:
            if pm[kind] > maximum:
                failures.append((row["name"], kind.name.lower(), pm[kind], maximum))
        kernel = totals.per_owner[Owner.KERNEL_PM]
        for owner in KERNEL_AUDIT_OWNERS:
            count = totals.per_owner[owner][Kind.COMPLETE_VALIDATOR_CALL]
            if (count == 0) == (spec[3] == "kernel-diagnostic"):
                failures.append((row["name"], owner.name.lower() + "-audits", count,
                                 "positive" if spec[3] == "kernel-diagnostic" else 0))
        expected_visits = KERNEL_SELECTOR_VISITS.get(row["name"], 0)
        if kernel[Kind.RANGE_VISIT] != expected_visits:
            failures.append((row["name"], "kernel-selector-visits", kernel[Kind.RANGE_VISIT], expected_visits))
        if spec[3] in ("kernel", "mixed", "control") and not kernel[Kind.INDEX_PROBE]:
            failures.append((row["name"], "kernel-metadata", 0, "positive"))
        if spec[3] not in ("kernel", "mixed", "control", "kernel-diagnostic", "authority", "output", "movement"):
            for owner in (*KERNEL_AUDIT_OWNERS, Owner.KERNEL_BOOT):
                if any(totals.per_owner[owner]):
                    failures.append((row["name"], "foreign-kernel-work", owner.name,
                                     tuple(totals.per_owner[owner])))
    return tuple(failures)


def check_native_products(root, executables):
    from tools.generate_selected_pm_fixture import source_bundle

    root = Path(root).resolve()
    build = root / "build/host-debug"
    expected = tuple(str(build / name) for name in TARGETS)
    if tuple(str(Path(path).absolute()) for path in executables) != expected:
        raise ValueError("PM01 native products have foreign ownership")
    product_paths = (*expected, str(build / "libselected_pm_support.a"))
    products = {path: read_regular(path)[1] for path in product_paths}
    nm = native_symbols_tool()
    inputs, measured = {}, {}
    support_symbols = subprocess.check_output((nm["path"], "-a", product_paths[-1]), cwd=root, text=True, timeout=30)
    if observation_symbols(support_symbols):
        raise ValueError("PM01 inherited kernel support must remain uninstrumented")
    for channel, path in zip(("ordinary", "work"), expected, strict=True):
        for relative, raw in source_bundle(root, channel).items():
            generated = build / "selected-pm" / channel / relative
            actual, identity = read_regular(generated)
            if actual != raw or identity["mode"] != 0o644:
                raise ValueError("PM01 compiled input is stale or foreign")
            inputs[str(generated)] = identity
        symbols = subprocess.check_output((nm["path"], "-a", path), cwd=root, text=True, timeout=30)
        wanted = frozenset() if channel == "ordinary" else frozenset((
            "micros_test_work_begin", "micros_test_work_finish", "micros_test_work_record",
        ))
        if observation_symbols(symbols) != wanted:
            raise ValueError("PM01 native product has the wrong collector linkage")
        completed = subprocess.run((path, "--run", channel), cwd=root, stdin=subprocess.DEVNULL,
                                   capture_output=True, text=True, timeout=60)
        if completed.returncode or completed.stderr:
            raise ValueError("PM01 native product failed:\n" + completed.stdout + completed.stderr)
        measured[channel] = parse_native_output(completed.stdout, channel)
        print(f"MICROS_PM01_NATIVE_ACCEPTED channel={channel} cases={len(measured[channel][0])}", flush=True)
    if ({path: read_regular(path)[1] for path in product_paths} != products
        or {path: read_regular(path)[1] for path in inputs} != inputs or native_symbols_tool() != nm):
        raise ValueError("PM01 native products, inputs or tools changed during execution")
    if measured["ordinary"][0] != measured["work"][0] or measured["ordinary"][1]:
        raise ValueError("PM01 passive observations changed semantics")
    failures = work_failures(*measured["work"])
    if failures:
        raise ValueError("PM01 independent work bounds failed: " + repr(failures))
    return measured

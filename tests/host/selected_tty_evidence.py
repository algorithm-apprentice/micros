"""Independent TTY behavior/work expectations and passive native-product agreement."""

import json
from pathlib import Path
import re
import subprocess

from tests.host.evidence_records import record_fields
from tests.host.object_hart_validation_evidence import observation_symbols
from tests.host.runtime_memory_evidence import json_pairs
from tests.host.selected_address_space_evidence import native_symbols_tool
from tests.host.work_count_snapshots import compose_snapshots
from tests.host.work_count_types import Capture, Kind, Owner, Snapshot, Status
from tools.stack_artifact_files import read_regular


NATIVE_SOURCES = (
    "servers/tty/tty_core.c", "servers/tty/tty_uart.c",
    "servers/tty/tty_service_core.c", "servers/tty/tty_service_validate.c",
    "servers/tty/tty_service_read.c", "servers/tty/tty_service_write.c",
    "servers/tty/tty_service_request.c", "servers/tty/tty_diagnostic.c",
    "servers/tty/tty_service.c",
)
SERVICE_SOURCE = "servers/tty/tty_service.c"
NATIVE_SUBSETS = {SERVICE_SOURCE: ("notify_vfs", "handle_irq")}
TARGETS = ("selected_tty_ordinary", "selected_tty_test")
PRODUCER = 0x54545930314e0001
OWNER_MASK = 1 << Owner.TTY_SERVICE
CASE_FIELDS = (
    "version", "case", "name", "result", "preserved", "before_state", "after_state",
    "input_count", "errors", "iir", "rbr", "thr", "copies", "notifies", "acks", "early",
    "raw_before", "raw_after", "raw_head", "raw_tail", "raw_count", "mcr",
    "reply_result", "output_byte", "lsr", "copy_bytes", "output_count", "output_events", "echo_drops",
)
WORK_FIELDS = ("version", "reserved0", "producer", "case", "owner_mask", "reserved1", "counts")
# Name, expected result, canonical-input probes bound, complete-audit count.
CASES = (
    ("receive-empty", 0, 4, 0), ("receive-dense", 0, 4, 0),
    ("output-empty", 0, 0, 0), ("output-full-input", 0, 0, 0),
    ("stage-short", 0, 12, 0), ("commit-short", 0, 12, 0), ("discard-short", 0, 12, 0),
    ("irq-receive", 0, 16, 0), ("irq-read", 0, 32, 0),
    ("irq-read-rejected", 0, 32, 0), ("irq-ack-failure", 1, 0, 0),
    ("irq-reassert", 0, 32, 0), ("irq-line-error", 0, 4, 0),
    ("irq-no-pending", 0, 0, 0), ("irq-transmit", 0, 0, 0),
    ("service-write-empty", 0, 0, 0), ("service-write-full-input", 0, 0, 0),
    ("service-read-empty", 0, 0, 0), ("service-read-ready", 0, 16, 0),
    ("service-collect", 0, 0, 0), ("service-reply-commit", 0, 0, 0),
    ("reply-corrupt-before-release", 3, 0, 0), ("unrelated-output-corruption", 0, 0, 0),
    ("complete-diagnostic", 0, 260, 1), ("diagnostic-no-work", 0, 0, 0),
    ("raw-span-empty", 0, 0, 0), ("raw-span-full-wrapped", 0, 0, 0),
    ("raw-consume-low", 0, 0, 0), ("raw-full-drop", 0, 0, 0), ("raw-high-crossing", 0, 0, 0),
    ("reply-unknown-release", 3, 0, 0),
    ("output-fifo-first", 0, 0, 0), ("write-overlap", 0, 0, 0),
    ("opaque-collected-reuse", 0, 0, 0), ("opaque-lower-id", 0, 0, 0),
    ("opaque-cancel-reuse", 0, 0, 0), ("ordinary-full-capacity", 0, 4, 0),
    ("irq-full-transfer", 0, 272, 0),
    ("output-span-full", 0, 0, 0), ("output-wrap-lf", 0, 0, 0),
    ("output-first-lf", 0, 0, 0), ("lf-copy-short", 0, 0, 0), ("lf-copy-long", 0, 0, 0),
    ("output-kick-unready", 0, 4, 0), ("output-kick-ready", 0, 4, 0),
    ("output-partial-erase", 0, 4, 0),
    ("tx-input-low-water", 0, 0, 0), ("tx-output-low-water", 0, 0, 0), ("tx-empty-event", 0, 0, 0),
    ("output-invalid-span", 1, 0, 0), ("output-invalid-metadata", 3, 0, 0),
    ("output-zero-corrupt", 3, 0, 0),
    ("write-lf-pending", 0, 0, 0), ("write-full-pending", 0, 0, 0),
    ("write-cancel-retains-output", 0, 0, 0), ("write-first-copy-rejected", 0, 0, 0),
    ("write-probe-rejected", 0, 0, 0), ("write-late-copy-rejected", 0, 0, 0),
    ("write-prefix-copy-rejected", 0, 0, 0), ("opaque-maximum-id", 0, 0, 0),
    ("opaque-live-cross-direction", 0, 0, 0),
)
IRQ_RESULTS = {
    "irq-receive": (3, 0, 3, 0, 0, 0),
    "irq-read": (0, 0, 3, 0, 1, 1),
    "irq-read-rejected": (3, 0, 3, 0, 1, 1),
    "irq-ack-failure": (0, 0, 3, 0, 0, 0),
    "irq-reassert": (0, 0, 3, 0, 1, 1),
    "irq-line-error": (1, 1, 1, 0, 0, 0),
    "irq-no-pending": (0, 0, 0, 0, 0, 0),
    "irq-transmit": (0, 0, 0, 1, 0, 0),
    "irq-full-transfer": (193, 0, 3, 0, 1, 1),
}
# Head, tail, count, MCR, indexed-byte bound, loop-iteration bound.
RAW_RESULTS = {
    "raw-span-empty": (0, 0, 0, 3, 0, 0),
    "raw-span-full-wrapped": (7, 7, 40960, 1, 1, 0),
    "raw-consume-low": (30720, 20481, 10239, 3, 0, 0),
    "raw-full-drop": (0, 0, 40960, 1, 0, 1),
    "raw-high-crossing": (30720, 0, 30720, 1, 1, 1),
}
OUTPUT_FIELDS = (
    "output_count", "lsr", "thr", "copies", "copy_bytes", "reply_result",
    "output_events", "errors", "input_count", "echo_drops",
)
# First-LF spans recopy source suffixes: 6+4+1, 4+3+2+1 and 16+...+1.
OUTPUT_RESULTS = {
    "output-span-full": (40960, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    "output-wrap-lf": (3, 2, 0, 2, 2, 0, 0, 0, 0, 0),
    "output-first-lf": (8, 3, 0, 3, 11, 0, 0, 0, 0, 0),
    "lf-copy-short": (8, 4, 0, 4, 10, 0, 0, 0, 0, 0),
    "lf-copy-long": (32, 16, 0, 16, 136, 0, 0, 0, 0, 0),
    "output-kick-unready": (1, 1, 0, 0, 0, 0, 0, 1, 1, 0),
    "output-kick-ready": (0, 1, 1, 0, 0, 0, 0, 1, 1, 0),
    "output-partial-erase": (40960, 2, 0, 0, 0, 0, 0, 0, 0, 1),
    "tx-input-low-water": (40959, 1, 1, 0, 0, 0, 1, 0, 0, 0),
    "tx-output-low-water": (10240, 1, 1, 0, 0, 0, 0, 0, 0, 0),
    "tx-empty-event": (0, 1, 1, 0, 0, 0, 1, 0, 0, 0),
    "output-invalid-span": (40959, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    "output-invalid-metadata": (40959, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    "output-zero-corrupt": (40959, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    "write-lf-pending": (40959, 0, 0, 1, 1, 0, 0, 0, 0, 0),
    "write-full-pending": (40960, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    "write-cancel-retains-output": (40960, 0, 0, 0, 0, 0, 0, 0, 0, 0),
    "write-first-copy-rejected": (0, 0, 0, 1, 0, -8, 0, 0, 0, 0),
    "write-probe-rejected": (0, 0, 0, 0, 0, -8, 0, 0, 0, 0),
    "write-late-copy-rejected": (40959, 0, 0, 1, 0, 0, 0, 0, 0, 0),
    "write-prefix-copy-rejected": (3, 1, 0, 2, 3, 0, 0, 0, 0, 0),
    "opaque-maximum-id": (1, 1, 0, 1, 1, 0, 0, 0, 0, 0),
    "opaque-live-cross-direction": (1, 0, 0, 0, 0, -7, 0, 0, 0, 0),
}


def work_totals(row):
    record_fields(row, WORK_FIELDS)
    if (any(type(row[key]) is not int for key in WORK_FIELDS if key != "counts")
        or type(row["counts"]) is not list or any(type(values) is not list for values in row["counts"])):
        raise ValueError("TTY01 native work has malformed fields")
    snapshot = Snapshot(
        row["producer"], row["case"], row["owner_mask"], tuple(tuple(values) for values in row["counts"]),
        row["version"], row["reserved0"], row["reserved1"],
    )
    return compose_snapshots((Capture(Status.OK, snapshot),), capture_label=row["case"],
                             expected_producers={PRODUCER: OWNER_MASK})


def parse_native_output(output, channel):
    if channel not in ("ordinary", "work") or type(output) is not str or not output.endswith("\n"):
        raise ValueError("TTY01 transcript is incomplete or has an unknown channel")
    records, work = [], []
    lines = output.splitlines()
    for line in lines[:-1]:
        if line.startswith("MICROS_TTY01_CASE "):
            if channel == "work" and len(work) != len(records):
                raise ValueError("TTY01 case omitted its work snapshot")
            row = json.loads(line.removeprefix("MICROS_TTY01_CASE "), object_pairs_hook=json_pairs)
            record_fields(row, CASE_FIELDS)
            if (any(type(row[key]) is not int or not 0 <= row[key] < 1 << 64
                    for key in CASE_FIELDS if key not in ("name", "reply_result"))
                or type(row["reply_result"]) is not int or not -9 <= row["reply_result"] <= 0
                or type(row["name"]) is not str or re.fullmatch(r"[a-z-]+", row["name"]) is None
                or row["version"] != 1 or row["case"] != len(records) + 1 or row["preserved"] not in (0, 1)):
                raise ValueError("TTY01 case has malformed fields or order")
            records.append(row)
        elif line.startswith("MICROS_TTY01_WORK "):
            row = json.loads(line.removeprefix("MICROS_TTY01_WORK "), object_pairs_hook=json_pairs)
            work_totals(row)
            if channel != "work" or row["case"] != len(records) or len(work) + 1 != len(records):
                raise ValueError("TTY01 work belongs to another or duplicate case")
            work.append(row)
        else:
            raise ValueError("TTY01 transcript contains an unknown record")
    if (tuple(row["name"] for row in records) != tuple(case[0] for case in CASES)
        or lines[-1:] != ["MICROS_TTY01_NATIVE_PASS cases=" + str(len(CASES))]
        or channel == "work" and len(work) != len(CASES)):
        raise ValueError("TTY01 evidence omitted an independent case or snapshot")
    return tuple(records), tuple(work)


def work_failures(records, work):
    if len(records) != len(CASES) or len(work) != len(CASES):
        raise ValueError("TTY01 needs its complete case set")
    failures = []
    for row, capture, (name, result, probes, audits) in zip(records, work, CASES, strict=True):
        if row["name"] != name or row["case"] != capture["case"]:
            raise ValueError("TTY01 evidence borrowed another case")
        counts = work_totals(capture).per_owner[Owner.TTY_SERVICE]
        if row["result"] != result:
            failures.append((name, "result", row["result"], result))
        if counts[Kind.COMPLETE_VALIDATOR_CALL] != audits:
            failures.append((name, "complete-audits", counts[Kind.COMPLETE_VALIDATOR_CALL], audits))
        if counts[Kind.RECORD_VISIT] > probes:
            failures.append((name, "canonical-probes", counts[Kind.RECORD_VISIT], probes))
        if name == "complete-diagnostic" and counts[Kind.RECORD_VISIT] < 256:
            failures.append((name, "unobserved-diagnostic", counts[Kind.RECORD_VISIT], 256))
        if name in IRQ_RESULTS:
            actual = tuple(row[key] for key in ("input_count", "errors", "rbr", "thr", "copies", "notifies"))
            if actual != IRQ_RESULTS[name]:
                failures.append((name, "IRQ-effects", actual, IRQ_RESULTS[name]))
            for key, expected in (("iir", 1), ("acks", 1), ("early", 0)):
                if row[key] != expected:
                    failures.append((name, key, row[key], expected))
            received = IRQ_RESULTS[name][2]
            raw_count = received if name == "irq-ack-failure" else 0
            if (row["raw_head"], row["raw_tail"], row["raw_count"], row["mcr"]) != (received, received - raw_count, raw_count, 3):
                failures.append((name, "raw-capture-consumption"))
        if name in RAW_RESULTS:
            head, tail, count, mcr, indexed, ranges = RAW_RESULTS[name]
            if tuple(row[key] for key in ("raw_head", "raw_tail", "raw_count", "mcr")) != (head, tail, count, mcr):
                failures.append((name, "raw-ring-state"))
            if counts[Kind.INDEX_PROBE] > indexed or counts[Kind.RANGE_VISIT] > ranges:
                failures.append((name, "raw-ring-work"))
            if not row["preserved"] or (name in ("raw-span-empty", "raw-span-full-wrapped", "raw-full-drop")
                                        and row["raw_before"] != row["raw_after"]):
                failures.append((name, "raw-ring-preservation"))
        if name in ("reply-corrupt-before-release", "reply-unknown-release") and not row["preserved"]:
            failures.append((name, "mutated-before-rejection", row["preserved"], 1))
        if name in ("write-overlap", "opaque-collected-reuse", "opaque-lower-id", "opaque-cancel-reuse") and row["reply_result"] != 0:
            failures.append((name, "protocol-result", row["reply_result"], 0))
        if name == "output-fifo-first" and row["output_byte"] != ord("A"):
            failures.append((name, "physical-fifo-order", row["output_byte"], ord("A")))
        if name == "ordinary-full-capacity" and row["input_count"] != 256:
            failures.append((name, "canonical-capacity", row["input_count"], 256))
        if name in OUTPUT_RESULTS:
            expected = OUTPUT_RESULTS[name]
            actual = tuple(row[key] for key in OUTPUT_FIELDS)
            if actual != expected:
                failures.append((name, "output-lifetime-effects", actual, expected))
            if row["rbr"] != 0:
                failures.append((name, "foreground-consumed-input"))
            # Fixed envelope work, the <=64-byte pending clear, and per-span work.
            copies = expected[3]
            if counts[Kind.RANGE_VISIT] > 384 + 64 + 4 * copies or counts[Kind.INDEX_PROBE] > 16 + 4 * copies:
                failures.append((name, "output-span-work"))
    by_name = {row["name"]: work_totals(snapshot).per_owner[Owner.TTY_SERVICE]
               for row, snapshot in zip(records, work, strict=True)}
    for empty, dense in (("receive-empty", "receive-dense"), ("output-empty", "output-full-input"),
                         ("service-write-empty", "service-write-full-input")):
        if by_name[empty] != by_name[dense]:
            failures.append((dense, "queue-dependent-work"))
    return tuple(failures)


def check_native_products(root, executables):
    from tools.generate_selected_tty_fixture import source_bundle

    root = Path(root).resolve()
    build = root / "build/host-debug"
    expected = tuple(str(build / name) for name in TARGETS)
    if tuple(str(Path(path).absolute()) for path in executables) != expected:
        raise ValueError("TTY01 native products have foreign ownership")
    products = {path: read_regular(path)[1] for path in expected}
    tool = native_symbols_tool()
    inputs, measured = {}, {}
    for channel, path in zip(("ordinary", "work"), expected, strict=True):
        for relative, raw in source_bundle(root, channel).items():
            generated = build / "selected-tty" / channel / relative
            actual, identity = read_regular(generated)
            if actual != raw or identity["mode"] != 0o644:
                raise ValueError("TTY01 compiled input is stale or foreign")
            inputs[str(generated)] = identity
        symbols = subprocess.check_output((tool["path"], "-a", path), cwd=root, text=True, timeout=30)
        wanted = frozenset() if channel == "ordinary" else frozenset((
            "micros_test_work_begin", "micros_test_work_finish", "micros_test_work_record",
        ))
        if observation_symbols(symbols) != wanted:
            raise ValueError("TTY01 product has the wrong collector linkage")
        completed = subprocess.run((path, "--run", channel), cwd=root, stdin=subprocess.DEVNULL,
                                   capture_output=True, text=True, timeout=60)
        if completed.returncode or completed.stderr:
            raise ValueError("TTY01 native product failed:\n" + completed.stdout + completed.stderr)
        measured[channel] = parse_native_output(completed.stdout, channel)
        print(f"MICROS_TTY01_NATIVE_ACCEPTED channel={channel} cases={len(measured[channel][0])}", flush=True)
    if ({path: read_regular(path)[1] for path in expected} != products
        or {path: read_regular(path)[1] for path in inputs} != inputs or native_symbols_tool() != tool):
        raise ValueError("TTY01 native input/product/tool changed during execution")
    if measured["ordinary"][0] != measured["work"][0] or measured["ordinary"][1]:
        raise ValueError("TTY01 passive observations changed semantics")
    failures = work_failures(*measured["work"])
    if failures:
        raise ValueError("TTY01 independent behavior/work bounds failed: " + repr(failures))
    return measured

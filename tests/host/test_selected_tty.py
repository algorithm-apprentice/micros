import copy
import json
import os
from pathlib import Path
import subprocess
import unittest
from unittest.mock import patch

from tests.host import selected_tty_evidence as native
from tests.host.native_observations import declarations
from tests.host.selected_tty_source import validate_native_sites
from tests.host.work_count_types import Kind, Owner


def work_records():
    records, work = [], []
    for index, (name, result, probes, audits) in enumerate(native.CASES, 1):
        row = {key: 0 for key in native.CASE_FIELDS}
        row.update(version=1, case=index, name=name, result=result, preserved=1, before_state=1, after_state=1)
        if name in native.IRQ_RESULTS:
            row.update(zip(("input_count", "errors", "rbr", "thr", "copies", "notifies"), native.IRQ_RESULTS[name]))
            row.update(iir=1, acks=1)
            received = native.IRQ_RESULTS[name][2]
            remaining = received if name == "irq-ack-failure" else 0
            row.update(raw_head=received, raw_tail=received - remaining, raw_count=remaining, mcr=3)
        if name in native.RAW_RESULTS:
            row.update(zip(("raw_head", "raw_tail", "raw_count", "mcr"), native.RAW_RESULTS[name][:4]))
        if name in native.OUTPUT_RESULTS:
            row.update(zip(native.OUTPUT_FIELDS, native.OUTPUT_RESULTS[name]))
        if name == "output-fifo-first":
            row["output_byte"] = ord("A")
        if name == "ordinary-full-capacity":
            row["input_count"] = 256
        counts = [[0] * len(Kind) for _ in Owner]
        counts[Owner.TTY_SERVICE][Kind.COMPLETE_VALIDATOR_CALL] = audits
        if name == "complete-diagnostic":
            counts[Owner.TTY_SERVICE][Kind.RECORD_VISIT] = 258
        records.append(row)
        work.append(dict(version=1, reserved0=0, producer=native.PRODUCER, case=index,
                         owner_mask=native.OWNER_MASK, reserved1=0, counts=counts))
    return records, work


class SelectedTtyTest(unittest.TestCase):
    def test_launcher_rejects_python_redirection_before_exec(self):
        root = Path(__file__).resolve().parents[2]
        build = root / "build/host-debug"
        result = subprocess.run(
            (str(build / "selected_tty_test"), str(build / "selected_tty_ordinary")),
            env={**os.environ, "__PYVENV_LAUNCHER__": "/invalid/tty01/python"},
            stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=10,
        )
        self.assertEqual(2, result.returncode)
        self.assertEqual("", result.stdout)
        self.assertIn("__PYVENV_LAUNCHER__ is unsupported", result.stderr)

    def test_work_and_irq_order_cannot_be_waived(self):
        records, snapshots = work_records()
        self.assertEqual(native.work_failures(records, snapshots), ())
        for name, field, value in (
            ("receive-dense", "audits", 1), ("output-full-input", "probes", 256),
            ("stage-short", "probes", 256), ("diagnostic-no-work", "audits", 1),
            ("complete-diagnostic", "audits", 0), ("irq-receive", "iir", 2),
            ("irq-read", "early", 1), ("irq-line-error", "input_count", 0),
            ("irq-ack-failure", "copies", 1), ("reply-corrupt-before-release", "preserved", 0),
            ("raw-full-drop", "raw_count", 40959), ("raw-consume-low", "mcr", 1),
            ("raw-span-full-wrapped", "raw_after", 1), ("reply-unknown-release", "preserved", 0),
            ("raw-span-full-wrapped", "ranges", 40960), ("raw-consume-low", "indexed", 40960),
            ("output-fifo-first", "output_byte", ord("x")), ("write-overlap", "reply_result", -6),
            ("opaque-lower-id", "reply_result", -7), ("ordinary-full-capacity", "input_count", 255),
            ("lf-copy-short", "copy_bytes", 4), ("lf-copy-long", "copies", 1),
            ("lf-copy-long", "ranges", 40960), ("output-span-full", "indexed", 40960),
            ("output-kick-unready", "output_count", 0), ("output-kick-ready", "rbr", 1),
            ("output-kick-ready", "errors", 0), ("output-kick-unready", "lsr", 2),
            ("output-partial-erase", "echo_drops", 0), ("tx-output-low-water", "output_events", 1),
            ("tx-input-low-water", "output_events", 0), ("write-cancel-retains-output", "output_count", 0),
            ("write-first-copy-rejected", "reply_result", 0), ("opaque-maximum-id", "reply_result", -7),
        ):
            rows, work = copy.deepcopy((records, snapshots))
            index = next(i for i, row in enumerate(rows) if row["name"] == name)
            if field in ("audits", "probes", "ranges", "indexed"):
                kind = {"audits": Kind.COMPLETE_VALIDATOR_CALL, "probes": Kind.RECORD_VISIT,
                        "ranges": Kind.RANGE_VISIT, "indexed": Kind.INDEX_PROBE}[field]
                work[index]["counts"][Owner.TTY_SERVICE][kind] = value
            else:
                rows[index][field] = value
            with self.subTest(name=name, field=field):
                self.assertTrue(native.work_failures(rows, work))
        work = copy.deepcopy(snapshots)
        work[0]["counts"][Owner.RUNTIME][Kind.INDEX_PROBE] = 1
        with self.assertRaises(ValueError):
            native.work_failures(records, work)

    def test_case_and_work_pairing_is_complete(self):
        records, work = work_records()
        lines = [line for row, snapshot in zip(records, work, strict=True) for line in (
            "MICROS_TTY01_CASE " + json.dumps(row), "MICROS_TTY01_WORK " + json.dumps(snapshot),
        )]
        ending = "MICROS_TTY01_NATIVE_PASS cases=" + str(len(records)) + "\n"
        self.assertEqual(native.parse_native_output("\n".join(lines) + "\n" + ending, "work"),
                         (tuple(records), tuple(work)))
        for changed in (lines[1:], lines[:-1], [*lines, lines[-1]], [*lines, "unknown"]):
            with self.subTest(changed=changed[:1]), self.assertRaises(ValueError):
                native.parse_native_output("\n".join(changed) + "\n" + ending, "work")

    def test_actual_array_and_loop_observations_cannot_move(self):
        root = Path(__file__).resolve().parents[2]
        path = "servers/tty/tty_core.c"
        text = (root / path).read_text()
        validate_native_sites(root, path, text)
        changed = text.replace("state->input[input_index(state, index)]", "state->input[0]", 1)
        self.assertNotEqual(text, changed)
        with self.assertRaises(ValueError):
            validate_native_sites(root, path, changed)

    def test_observations_reject_wrapper_estimates_and_inflated_units(self):
        root = Path(__file__).resolve().parents[2]
        path = "servers/tty/tty_core.c"
        text = (root / path).read_text()
        for extra in (False, True):
            functions = dict(declarations(root)["families"]["TTY01"]["sites"][path])
            data = {"families": {"TTY01": {"sites": {path: functions}}}}
            if extra:
                name = "micros_tty_record_receive_error"
                channels, entry = functions["micros_tty_state_validate"][0]
                entry = ("tty01-injected-wrapper-estimate", *entry[1:3], "RANGE_VISIT", *entry[4:])
                functions[name] = ((channels, entry), *functions[name])
            else:
                name = "micros_tty_state_validate"
                channels, entry = functions[name][0]
                functions[name] = ((channels, (*entry[:4], 256, *entry[5:])), *functions[name][1:])
            with self.subTest(extra=extra), patch("tests.host.selected_tty_source.declarations", return_value=data):
                with self.assertRaises(ValueError):
                    validate_native_sites(root, path, text)


if __name__ == "__main__":
    unittest.main()

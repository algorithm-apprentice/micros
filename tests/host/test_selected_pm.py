import copy
import json
from pathlib import Path
import re
import unittest

from tests.host import selected_pm_evidence as native
from tests.host.selected_pm_source import validate_native_sites
from tests.host.work_count_types import Kind, Owner


def work_records():
    records = [dict(row, before_state=1, after_state=1 if row["preserved"] else 2)
               for row in native.expected_cases()]
    snapshots = []
    for row, spec in zip(records, native.CASES, strict=True):
        counts = [[0] * len(Kind) for _ in Owner]
        counts[Owner.PM_SERVICE][Kind.RANGE_VISIT] = native.SELECTOR_VISITS.get(row["name"], 0)
        if spec[3] == "diagnostic":
            counts[Owner.PM_SERVICE][Kind.COMPLETE_VALIDATOR_CALL] = 1
        if spec[3] in ("kernel", "mixed"):
            counts[Owner.KERNEL_PM][Kind.COMPLETE_VALIDATOR_CALL] = 3
            counts[Owner.KERNEL_PM][Kind.INDEX_PROBE] = 4
        snapshots.append({
            "version": 1, "reserved0": 0, "producer": native.PRODUCER, "case": row["case"],
            "owner_mask": native.OWNER_MASK, "reserved1": 0, "counts": counts,
        })
    return records, snapshots


class SelectedPmTest(unittest.TestCase):
    def test_pair_compiles_the_complete_current_pm_owners(self):
        from tests.host.test_frame_ownership_source_layout import cmake_command
        from tests.host.test_pm_service_source_layout import SOURCE_SETS

        root = Path(__file__).resolve().parents[2]
        cmake = (root / "CMakeLists.txt").read_text()
        inputs = cmake_command(cmake, "set", "PM01_NATIVE_INPUTS")
        for name in ("MICROS_PM_CORE_SOURCES", "MICROS_PM_COORDINATOR_SOURCES", "MICROS_SPAWN_REQUEST_SOURCES"):
            self.assertEqual(inputs.count("${" + name + "}"), 1)
            inputs = inputs.replace("${" + name + "}", " ".join(SOURCE_SETS[name]))
        self.assertEqual(tuple(re.findall(r"(?:servers|lib|kernel)/[a-z_/]+\.c", inputs)), native.NATIVE_SOURCES)
        for target, sources in (("selected_pm_ordinary", "PM01_SOURCES_ordinary"),
                                ("selected_pm_test", "PM01_SOURCES_work")):
            command = cmake_command(cmake, "add_executable", target)
            self.assertIn("${" + sources + "}", command)
            self.assertIn("${PM01_FIXTURES}", command)
            self.assertNotIn("servers/pm/", command)
        self.assertIn('COMMAND selected_pm_test "$<TARGET_FILE:selected_pm_ordinary>"',
                      cmake_command(cmake, "add_test", "NAME selected-pm"))
        self.assertIn("PROPERTIES LABELS slow", cmake_command(cmake, "set_tests_properties", "selected-pm"))

    def test_point_search_and_diagnostic_bounds_cannot_be_waived(self):
        records, snapshots = work_records()
        self.assertEqual(native.work_failures(records, snapshots), ())
        for name, kind, value in (
            ("caller-sparse", Kind.COMPLETE_VALIDATOR_CALL, 1),
            ("caller-dense", Kind.RECORD_VISIT, 9),
            ("caller-dense", Kind.INDEX_PROBE, 5),
            ("reserve", Kind.RECORD_VISIT, 77),
            ("zombie", Kind.RECORD_VISIT, 32 * 64 + 65),
            ("diagnostic", Kind.COMPLETE_VALIDATOR_CALL, 0),
            ("wait-early", Kind.RANGE_VISIT, 64),
        ):
            changed = copy.deepcopy(snapshots)
            index = next(i for i, row in enumerate(records) if row["name"] == name)
            changed[index]["counts"][Owner.PM_SERVICE][kind] = value
            with self.subTest(name=name, kind=kind):
                self.assertTrue(native.work_failures(records, changed))

    def test_kernel_selection_does_not_hide_its_retained_audits(self):
        records, snapshots = work_records()
        index = next(i for i, row in enumerate(records) if row["name"] == "kernel-reserve")
        for kind, value in ((Kind.COMPLETE_VALIDATOR_CALL, 0), (Kind.INDEX_PROBE, 0), (Kind.INDEX_PROBE, 65)):
            changed = copy.deepcopy(snapshots)
            changed[index]["counts"][Owner.KERNEL_PM][kind] = value
            with self.subTest(kind=kind, value=value):
                self.assertTrue(native.work_failures(records, changed))

    def test_case_and_snapshot_pairing_is_complete(self):
        records, snapshots = work_records()
        lines = [line for record, snapshot in zip(records, snapshots, strict=True) for line in (
            "MICROS_PM01_CASE " + json.dumps(record), "MICROS_PM01_WORK " + json.dumps(snapshot))]
        ending = "MICROS_PM01_NATIVE_PASS cases=" + str(len(records)) + "\n"
        self.assertEqual(native.parse_native_output("\n".join(lines) + "\n" + ending, "work"),
                         (tuple(records), tuple(snapshots)))
        for changed in (lines[1:], lines[:-1], [lines[0], *lines], [*lines, "unexpected"]):
            with self.subTest(changed=changed[:1]), self.assertRaises(ValueError):
                native.parse_native_output("\n".join(changed) + "\n" + ending, "work")

    def test_probe_or_scan_cannot_move_away_from_the_actual_operation(self):
        root = Path(__file__).resolve().parents[2]
        path = "servers/pm/pm_core.c"
        text = (root / path).read_text()
        validate_native_sites(root, path, text)
        changed = text.replace("table->records[index]", "table->records[0]", 1)
        self.assertNotEqual(text, changed)
        with self.assertRaises(ValueError):
            validate_native_sites(root, path, changed)
        path = "kernel/pm/pm_control_reservation.c"
        text = (root / path).read_text()
        validate_native_sites(root, path, text)
        changed = text.replace("inspected < MICROS_PROCESS_CAPACITY", "inspected < MICROS_PROCESS_CAPACITY - 1", 1)
        self.assertNotEqual(text, changed)
        with self.assertRaises(ValueError):
            validate_native_sites(root, path, changed)

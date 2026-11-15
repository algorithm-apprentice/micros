#!/usr/bin/env -S python3.15 -E -S -B

"""Check actual PM semantics and independently bounded selected work."""

import argparse
from pathlib import Path
import subprocess
import sys

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tests.host.selected_pm_evidence import (
    KERNEL_AUDIT_OWNERS, MOVEMENT_KINDS, MOVEMENT_OWNERS, check_native_products, work_totals,
)
from tests.host.source_snapshot import checked_source_view
from tests.host.work_count_types import Kind, Owner
from tools.python_host_runtime import require_current_runtime


ROOT = Path(__file__).resolve().parents[1]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--executable", action="append", required=True)
    arguments = parser.parse_args(argv)
    if len(arguments.executable) != 2:
        parser.error("PM01 requires one ordinary and one observed executable")
    require_current_runtime()
    if Path.cwd().resolve() != ROOT:
        raise ValueError("PM01 checks require the project root")
    with checked_source_view(ROOT):
        measured = check_native_products(ROOT, arguments.executable)
    for row, snapshot in zip(*measured["work"], strict=True):
        totals = work_totals(snapshot)
        pm, kernel = totals.per_owner[Owner.PM_SERVICE], totals.per_owner[Owner.KERNEL_PM]
        world_audits = sum(totals.per_owner[owner][Kind.COMPLETE_VALIDATOR_CALL] for owner in KERNEL_AUDIT_OWNERS)
        copied, cleared, copies, clears = (
            sum(totals.per_owner[owner][kind] for owner in MOVEMENT_OWNERS) for kind in MOVEMENT_KINDS
        )
        print(f"MICROS_PM01_WORK_SUMMARY case={row['name']}"
              f" pm_audits={pm[Kind.COMPLETE_VALIDATOR_CALL]} records={pm[Kind.RECORD_VISIT]}"
              f" endpoint_probes={pm[Kind.INDEX_PROBE]}"
              f" wait_selector_visits={pm[Kind.RANGE_VISIT]}"
              f" kernel_audits={kernel[Kind.COMPLETE_VALIDATOR_CALL]}"
              f" kernel_world_audits={world_audits}"
              f" kernel_metadata_probes={kernel[Kind.INDEX_PROBE]}"
              f" kernel_selection={kernel[Kind.RANGE_VISIT]}"
              f" copied_bytes={copied} cleared_bytes={cleared} copy_units={copies} clear_units={clears}")
    print("MICROS_PM01_CURRENT_PASS products=2")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as error:
        print("MICROS_PM01_ERROR " + str(error), file=sys.stderr)
        raise SystemExit(2) from error

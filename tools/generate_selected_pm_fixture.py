#!/usr/bin/env -S python3.15 -E -S -B

"""Materialize current ordinary/observed PM admission inputs."""

import argparse
from pathlib import Path
import re
import sys

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tests.host import native_observations
from tests.host.c_source_records import file_scope_objects, function_records
from tests.host.selected_pm_evidence import (
    EXTRA_HEADERS, HEADER_DIRECTORIES, NATIVE_SOURCES, NATIVE_SUBSETS, OBSERVED_HEADERS, PURE_HELPER_SOURCES,
)
from tests.host.selected_pm_source import MOVEMENT_HELPERS, validate_native_sites
from tests.host.source_snapshot import checked_source_view, source_bytes
from tools.python_host_runtime import require_current_runtime
from tools.stack_artifact_files import read_regular
from tools.stack_bound_manifest import owned_artifact


ROOT = Path(__file__).resolve().parents[1]


def source_bundle(root, channel):
    root = Path(root).resolve()
    if channel not in ("ordinary", "work"):
        raise ValueError("PM01 materialization has an unknown channel")
    family = native_observations.declarations(root)["families"]["PM01"]
    if tuple(family["native_sources"]) != NATIVE_SOURCES or family["subsets"] != NATIVE_SUBSETS:
        raise ValueError("PM01 native source membership changed")
    if set(family["sites"]) != set((*NATIVE_SOURCES, *OBSERVED_HEADERS)):
        raise ValueError("PM03 measured source/header closure changed")
    headers = tuple(sorted({
        *(str(path.relative_to(root)) for folder in HEADER_DIRECTORIES for path in (root / folder).rglob("*.h")),
        *EXTRA_HEADERS,
    }))
    outputs = {}
    for path in (*NATIVE_SOURCES, *headers):
        raw = source_bytes(root, root / path)
        if read_regular(root / path)[1]["mode"] != 0o644:
            raise ValueError("PM01 native input changed mode: " + path)
        if path in NATIVE_SOURCES or path in OBSERVED_HEADERS:
            validate_native_sites(root, path, raw.decode())
            text = native_observations.observe_source(root, "PM01", path, raw.decode(), channel)
            if path in PURE_HELPER_SOURCES:
                records = function_records(text)
                text = '#include <stddef.h>\n#include <stdint.h>\n#include "lib/runtime/memory.h"\n'
                for name in NATIVE_SUBSETS[path]:
                    record = records[name]
                    text += record.signature + ";\n" + record.signature + "{" + record.body + "}\n"
            for name, (unit, _, facade) in MOVEMENT_HELPERS.get(path, {}).items():
                signature = ("void pm04_test_" + facade
                             + "(void *destination, const void *source, size_t size, uint8_t value)")
                arguments = ("destination, source, size" if unit == "COPY_UNIT" else
                             "destination, size, value" if name == "pm_service_fill_bytes" else "destination, size")
                text += "\n" + signature + ";\n" + signature + "\n{\n"
                text += "    (void)source;\n    (void)value;\n    " + name + "(" + arguments + ");\n}\n"
            raw = (native_observations.PREFIX + text).encode() if channel == "work" else text.encode()
        outputs[path] = raw
    ready, visited = list(NATIVE_SOURCES), set()
    while ready:
        path = ready.pop()
        if path in visited:
            continue
        visited.add(path)
        text = outputs[path].decode()
        if path in headers and path not in OBSERVED_HEADERS and (function_records(text) or file_scope_objects(text)):
            raise ValueError("PM01 included header introduced unobserved code or state: " + path)
        for delimiter, name in re.findall(r'(?m)^\s*#\s*include\s*(["<])([^">]+)[">]', text):
            if delimiter == "<" and name in ("limits.h", "stdatomic.h", "stdbool.h", "stddef.h", "stdint.h"):
                continue
            candidates = tuple(str(candidate) for candidate in (Path(path).parent / name, Path(name), Path("include") / name))
            selected = next((candidate for candidate in candidates if candidate in outputs), None)
            if selected is None:
                raise ValueError("PM01 include leaves its qualified inputs: " + name)
            ready.append(selected)
    return outputs


def main(argv=None):
    argparse.ArgumentParser(description=__doc__, allow_abbrev=False).parse_args(argv)
    require_current_runtime()
    if Path.cwd().resolve() != ROOT:
        raise ValueError("PM01 generation requires the project root")
    for channel in ("ordinary", "work"):
        directory = owned_artifact(ROOT, "build/host-debug/selected-pm/" + channel)
        directory.mkdir(parents=True, exist_ok=True)
        for relative, raw in source_bundle(ROOT, channel).items():
            destination = owned_artifact(directory, relative)
            destination.parent.mkdir(parents=True, exist_ok=True)
            if destination.exists() or destination.is_symlink():
                previous, identity = read_regular(destination)
                if previous == raw and identity["mode"] == 0o644:
                    continue
            destination.write_bytes(raw)
            destination.chmod(0o644)
    return 0


if __name__ == "__main__":
    try:
        with checked_source_view(ROOT):
            status = main()
        raise SystemExit(status)
    except (OSError, ValueError, RuntimeError) as error:
        print("MICROS_PM01_GENERATION_ERROR " + str(error), file=sys.stderr)
        raise SystemExit(2) from error

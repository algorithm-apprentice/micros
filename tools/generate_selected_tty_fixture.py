#!/usr/bin/env -S python3.15 -E -S -B

"""Materialize the current ordinary/observed TTY source closure."""

import argparse
from pathlib import Path
import re
import sys

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tests.host import native_observations
from tests.host.c_source_records import file_scope_objects, function_records
from tests.host.selected_tty_evidence import NATIVE_SOURCES, NATIVE_SUBSETS, SERVICE_SOURCE
from tests.host.selected_tty_source import validate_native_sites
from tests.host.source_snapshot import checked_source_view, source_bytes
from tools.python_host_runtime import require_current_runtime
from tools.stack_artifact_files import read_regular
from tools.stack_bound_manifest import owned_artifact


ROOT = Path(__file__).resolve().parents[1]


def source_bundle(root, channel):
    root = Path(root).resolve()
    if channel not in ("ordinary", "work"):
        raise ValueError("TTY01 materialization has an unknown channel")
    family = native_observations.declarations(root)["families"]["TTY01"]
    if tuple(family["native_sources"]) != NATIVE_SOURCES or family["subsets"] != NATIVE_SUBSETS:
        raise ValueError("TTY01 source/subset membership changed")
    if set(family["sites"]) != set(NATIVE_SOURCES):
        raise ValueError("TTY01 measured closure changed")
    headers = tuple(sorted({
        *(str(path.relative_to(root)) for folder in ("include", "servers/tty") for path in (root / folder).rglob("*.h")),
        "tests/work/work_counts.h",
    }))
    outputs = {}
    for path in (*NATIVE_SOURCES, *headers):
        raw = source_bytes(root, root / path)
        if read_regular(root / path)[1]["mode"] != 0o644:
            raise ValueError("TTY01 native input changed mode")
        if path in NATIVE_SOURCES:
            validate_native_sites(root, path, raw.decode())
            text = native_observations.observe_source(root, "TTY01", path, raw.decode(), channel)
            if path == SERVICE_SOURCE:
                records = function_records(text)
                text = ('#include "servers/tty/tty_service_core.h"\n'
                        '#include "servers/tty/tty_uart.h"\n#include "servers/tty/tty_control.h"\n'
                        "static struct micros_tty_service_state tty_service;\n"
                        "static struct micros_tty_uart_state tty_uart;\n")
                for name in NATIVE_SUBSETS[path]:
                    record = records[name]
                    text += record.signature + ";\n" + record.signature + "{" + record.body + "}\n"
                text += (
                    "\nstruct micros_tty_service_state *tty01_native_service(void);\n"
                    "struct micros_tty_service_state *tty01_native_service(void) { return &tty_service; }\n"
                    "struct micros_tty_uart_state *tty01_native_uart(void);\n"
                    "struct micros_tty_uart_state *tty01_native_uart(void) { return &tty_uart; }\n"
                    "bool tty01_native_irq(const struct micros_tty_uart_bus *bus, const struct micros_tty_service_io *io);\n"
                    "bool tty01_native_irq(const struct micros_tty_uart_bus *bus, const struct micros_tty_service_io *io)"
                    " { return handle_irq(bus, io); }\n"
                )
            raw = (native_observations.PREFIX + text).encode() if channel == "work" else text.encode()
        outputs[path] = raw
    ready, visited = list(NATIVE_SOURCES), set()
    while ready:
        path = ready.pop()
        if path in visited:
            continue
        visited.add(path)
        text = outputs[path].decode()
        if path in headers and (function_records(text) or file_scope_objects(text)):
            raise ValueError("TTY01 header introduced unobserved code or state: " + path)
        for delimiter, name in re.findall(r'(?m)^\s*#\s*include\s*(["<])([^">]+)[">]', text):
            if delimiter == "<" and name in ("limits.h", "stdatomic.h", "stdbool.h", "stddef.h", "stdint.h"):
                continue
            candidates = tuple(str(candidate) for candidate in (Path(path).parent / name, Path(name), Path("include") / name))
            selected = next((candidate for candidate in candidates if candidate in outputs), None)
            if selected is None:
                raise ValueError("TTY01 include leaves its qualified input set: " + name)
            ready.append(selected)
    return outputs


def main(argv=None):
    argparse.ArgumentParser(description=__doc__, allow_abbrev=False).parse_args(argv)
    require_current_runtime()
    if Path.cwd().resolve() != ROOT:
        raise ValueError("TTY01 generation requires the project root")
    for channel in ("ordinary", "work"):
        directory = owned_artifact(ROOT, "build/host-debug/selected-tty/" + channel)
        directory.mkdir(parents=True, exist_ok=True)
        for relative, raw in source_bundle(ROOT, channel).items():
            target = owned_artifact(directory, relative)
            target.parent.mkdir(parents=True, exist_ok=True)
            if target.exists() or target.is_symlink():
                previous, identity = read_regular(target)
                if previous == raw and identity["mode"] == 0o644:
                    continue
            target.write_bytes(raw)
            target.chmod(0o644)
    return 0


if __name__ == "__main__":
    try:
        with checked_source_view(ROOT):
            status = main()
        raise SystemExit(status)
    except (OSError, ValueError, RuntimeError) as error:
        print("MICROS_TTY01_GENERATION_ERROR " + str(error), file=sys.stderr)
        raise SystemExit(2) from error

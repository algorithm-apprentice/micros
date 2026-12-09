#!/usr/bin/env -S python3.15 -E -S -B

"""Verify and render the versioned POSIX.1-2024 conformance capability matrix."""

import argparse
import json
import re
import sys
from pathlib import Path


MATRIX_RELATIVE_PATH = Path("docs/conformance/posix-2024-capability-matrix.json")
MARKDOWN_RELATIVE_PATH = Path("docs/conformance/posix-2024-capability-matrix.md")

ADR_ROW_RE = re.compile(
    r"^\|\s*\[(\d{4})\]\(([^)]+)\)\s*\|\s*[^|]+\|\s*(Proposed|Accepted|Rejected|Superseded)\s*\|$",
    re.MULTILINE,
)
SOM_ROW_RE = re.compile(r"^\|\s*(SOM-\d{2})\s*\|", re.MULTILINE)
CTEST_RE = re.compile(r"add_test\(\s*NAME\s+([^\s\)]+)")
MACRO_INT_RE = re.compile(
    r"^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\s+\(?(-?\d+)[uUlL]*\)?\s*$",
    re.MULTILINE,
)
SC_CASE_RE = re.compile(r"\bcase\s+(_SC_[A-Za-z0-9_]+)\s*:")
SWITCH_BLOCK_RE = re.compile(r"switch\s*\(\s*name\s*\)\s*\{(.*?)\n\s*\}", re.DOTALL)
RETURN_STMT_RE = re.compile(r"return\s+([^;]+);")
PRIVATE_INCLUDE_RE = re.compile(r'^\s*#\s*include\s*[<"]micros/', re.MULTILINE)
TARGET_IFDEF_RE = re.compile(r"\b__micros__\b")
C_COMMENT_RE = re.compile(r"//[^\n]*|/\*.*?\*/", re.DOTALL)
VALID_UNCLAIMED_CLASSIFICATIONS = frozenset({
    "unclaimed_optional",
    "unclaimed_xsi",
    "conditionally_inapplicable",
    "future_platform_extension",
})


def strip_c_comments(text: str) -> str:
    return C_COMMENT_RE.sub(" ", text)


def parse_accepted_adrs(root: Path) -> dict[str, str]:
    readme = root / "docs/adr/README.md"
    if not readme.is_file():
        return {}
    return {m.group(1): m.group(3) for m in ADR_ROW_RE.finditer(readme.read_text(encoding="utf-8"))}


def parse_som_ids(root: Path) -> list[str]:
    manifest = root / "docs/research/posix-staged-omission-manifest.md"
    if not manifest.is_file():
        return []
    return SOM_ROW_RE.findall(manifest.read_text(encoding="utf-8"))


def parse_ctests(root: Path) -> set[str]:
    cmake = root / "CMakeLists.txt"
    if not cmake.is_file():
        return set()
    return set(CTEST_RE.findall(cmake.read_text(encoding="utf-8")))


def parse_workflows(root: Path) -> set[str]:
    presets = root / "CMakePresets.json"
    if not presets.is_file():
        return set()
    data = json.loads(presets.read_text(encoding="utf-8"))
    return {entry["name"] for entry in data.get("workflowPresets", [])}


def parse_validation_plan_workflows(root: Path) -> set[str]:
    vp_path = root / "tools/validation_plan.py"
    if not vp_path.is_file():
        return set()
    text = vp_path.read_text(encoding="utf-8")
    m = re.search(r"QEMU_WORKFLOWS\s*=\s*\((.*?)\)", text, re.DOTALL)
    if not m:
        return set()
    return set(re.findall(r'"(test-qemu-[^"]+)"', m.group(1)))


def parse_int_macros(header_path: Path) -> dict[str, int]:
    if not header_path.is_file():
        return {}
    text = strip_c_comments(header_path.read_text(encoding="utf-8"))
    return {m.group(1): int(m.group(2)) for m in MACRO_INT_RE.finditer(text)}


def parse_sysconf_returns(sysconf_path: Path) -> dict[str, str]:
    """Map each `case _SC_*:` in sysconf() to its effective return expression."""
    if not sysconf_path.is_file():
        return {}
    text = strip_c_comments(sysconf_path.read_text(encoding="utf-8"))
    match = SWITCH_BLOCK_RE.search(text)
    if not match:
        return {}
    body = match.group(1)
    result: dict[str, str] = {}
    pending_cases: list[str] = []
    for raw_line in body.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        case_m = re.match(r"^case\s+(_SC_[A-Za-z0-9_]+)\s*:", line)
        if case_m:
            pending_cases.append(case_m.group(1))
            rest = line[case_m.end():].strip()
            ret_m = RETURN_STMT_RE.search(rest)
            if ret_m:
                expr = ret_m.group(1).strip()
                for sc in pending_cases:
                    result[sc] = expr
                pending_cases.clear()
            continue
        if re.match(r"^default\s*:", line):
            pending_cases.clear()
            continue
        ret_m = RETURN_STMT_RE.search(line)
        if ret_m and pending_cases:
            expr = ret_m.group(1).strip()
            for sc in pending_cases:
                result[sc] = expr
            pending_cases.clear()
    return result


def render_markdown(matrix: dict) -> str:
    profile = matrix["profile"]
    claimed = profile["claimed_macros"]
    unclaimed = profile["unclaimed_macros"]
    lines: list[str] = [
        "# POSIX.1-2024 Capability Matrix",
        "",
        "Generated from [`posix-2024-capability-matrix.json`](posix-2024-capability-matrix.json)",
        "and verified automatically by `tools/check_posix_conformance.py` and",
        "`tests/host/test_check_posix_conformance.py`.",
        "",
        f"- Schema version: `{matrix['schema_version']}`",
        f"- Target standard: `{matrix['standard']}`",
        f"- Target architecture: `{matrix['architecture']}`",
        f"- Governing ADR: [ADR-{matrix['conformance_adr']}](../adr/0188-posix-2024-conformance-matrix-and-workload-gate.md)",
        f"- `_POSIX_VERSION`: `{profile['posix_version']}L` (`_POSIX2_VERSION`: `{profile['posix2_version']}L`)",
        f"- `_XOPEN_UNIX` claimed: `{'yes' if profile['xopen_unix_claimed'] else 'no'}`",
        f"- System interface families verified: `{len(matrix['system_interfaces'])}`",
        f"- Claimed POSIX option groups verified: `{len(matrix['option_groups'])}`",
        f"- Unclaimed / conditional / future rows documented: `{len(matrix['unclaimed_and_conditional'])}`",
        f"- Staged-omission manifest (`SOM-01`..`SOM-28`) closed: `{len(matrix['som_closure'])}/{len(matrix['som_closure'])}`",
        "",
        "## Claimed Feature-Test Macros and `sysconf()` Profile",
        "",
        "| Feature-test macro | Compile-time value | Runtime `sysconf()` query | Status |",
        "| --- | --- | --- | --- |",
    ]
    for macro, info in claimed.items():
        val = f"{info['value']}L" if info["value"] > 1 else str(info["value"])
        lines.append(f"| `{macro}` | `{val}` | `{info['sysconf']}` | Claimed |")
    for macro, info in unclaimed.items():
        lines.append(
            f"| `{macro}` | `({info['value']})` | `{info['sysconf']}` | Explicitly unclaimed (`-1`) |"
        )

    lines.extend(
        [
            "",
            "## System Interfaces Capability Matrix",
            "",
            "| ID | Area | Category | SOM IDs | ADRs | Public Headers | Native Tests | QEMU Workflows |",
            "| --- | --- | --- | --- | --- | --- | --- | --- |",
        ]
    )
    for row in matrix["system_interfaces"]:
        soms = ", ".join(f"`{s}`" for s in row["som_ids"])
        adrs = ", ".join(f"ADR-{a}" for a in row["adrs"])
        hdrs = ", ".join(f"`{h.removeprefix('include/posix/')}`" for h in row["headers"])
        ntests = ", ".join(f"`{t}`" for t in row["native_tests"])
        qflows = ", ".join(f"`{w}`" for w in row["qemu_workflows"])
        lines.append(
            f"| `{row['id']}` | {row['area']} | `{row['category']}` | {soms} | {adrs} | {hdrs} | {ntests} | {qflows} |"
        )

    lines.extend(
        [
            "",
            "## Claimed POSIX.1-2024 Option Groups",
            "",
            "| Option Code | Macro | `sysconf()` Query | ADRs | Verified Symbols | QEMU Workflows |",
            "| --- | --- | --- | --- | --- | --- |",
        ]
    )
    for opt in matrix["option_groups"]:
        adrs = ", ".join(f"ADR-{a}" for a in opt["adrs"])
        syms = ", ".join(f"`{s}`" for s in opt["required_symbols"])
        qflows = ", ".join(f"`{w}`" for w in opt["qemu_workflows"])
        lines.append(
            f"| `{opt['code']}` | `{opt['macro']}` | `{opt['sysconf']}` | {adrs} | {syms} | {qflows} |"
        )

    lines.extend(
        [
            "",
            "## Shell and Utilities Surface",
            "",
            "| ID | Binary | SOM IDs | ADRs | Applets / Builtins | Native Tests | QEMU Workflows |",
            "| --- | --- | --- | --- | --- | --- | --- |",
        ]
    )
    for row in matrix["shell_and_utilities"]:
        soms = ", ".join(f"`{s}`" for s in row["som_ids"])
        adrs = ", ".join(f"ADR-{a}" for a in row["adrs"])
        applets = ", ".join(f"`{a}`" for a in row["applets"])
        ntests = ", ".join(f"`{t}`" for t in row["native_tests"])
        qflows = ", ".join(f"`{w}`" for w in row["qemu_workflows"])
        lines.append(
            f"| `{row['id']}` | `{row['binary']}` | {soms} | {adrs} | {applets} | {ntests} | {qflows} |"
        )

    lines.extend(
        [
            "",
            "## Unclaimed Optional, XSI, Conditionally Inapplicable, and Future Surfaces",
            "",
            "| ID | Classification | Surface | Normative POSIX.1-2024 Condition / Scope |",
            "| --- | --- | --- | --- |",
        ]
    )
    for row in matrix["unclaimed_and_conditional"]:
        lines.append(
            f"| `{row['id']}` | `{row['classification']}` | {row['surface']} | {row['posix_condition']} |"
        )

    lines.extend(
        [
            "",
            "## Pure-POSIX Zero-Private-Header Targets",
            "",
            "Every C source and header file under the following paths is verified to contain",
            "zero `#include \"micros/...\"` directives and zero `__micros__` target branches:",
            "",
        ]
    )
    for target in matrix["pure_posix_targets"]:
        lines.append(f"- `{target}`")

    lines.extend(
        [
            "",
            "## Staged-Omission Manifest Closure (`SOM-01`..`SOM-28`)",
            "",
            "| SOM ID | Status | ADRs | Native Tests | QEMU Workflows |",
            "| --- | --- | --- | --- | --- |",
        ]
    )
    for row in matrix["som_closure"]:
        adrs = ", ".join(f"ADR-{a}" for a in row["adrs"])
        ntests = ", ".join(f"`{t}`" for t in row["native_tests"])
        qflows = ", ".join(f"`{w}`" for w in row["qemu_workflows"])
        lines.append(
            f"| `{row['som_id']}` | `{row['status']}` | {adrs} | {ntests} | {qflows} |"
        )

    lines.append("")
    return "\n".join(lines)


def validate_repository(root: Path, *, check_markdown_sync: bool = True) -> list[str]:
    errors: list[str] = []
    matrix_path = root / MATRIX_RELATIVE_PATH
    if not matrix_path.is_file():
        return [f"missing capability matrix: {MATRIX_RELATIVE_PATH}"]

    try:
        matrix = json.loads(matrix_path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        return [f"invalid JSON in {MATRIX_RELATIVE_PATH}: {exc}"]

    if matrix.get("schema_version") != "1.0":
        errors.append(f"unsupported schema_version: {matrix.get('schema_version')!r}")

    accepted_adrs = parse_accepted_adrs(root)
    ctests = parse_ctests(root)
    workflows = parse_workflows(root)
    vp_workflows = parse_validation_plan_workflows(root)
    unistd_path = root / "include/posix/unistd.h"
    sysconf_path = root / "lib/posix/posix_sysconf.c"
    unistd_macros = parse_int_macros(unistd_path)
    sysconf_returns = parse_sysconf_returns(sysconf_path)
    manifest_soms = parse_som_ids(root)
    valid_soms = set(manifest_soms)

    if not matrix_path.read_text(encoding="utf-8").isascii():
        errors.append(f"{MATRIX_RELATIVE_PATH} contains non-ASCII characters")

    def check_adr(adr_id: str, ctx: str) -> None:
        status = accepted_adrs.get(adr_id)
        if status != "Accepted":
            errors.append(f"{ctx}: ADR-{adr_id} is {status or 'missing'} (expected Accepted)")

    def check_ctest(name: str, ctx: str) -> None:
        if name not in ctests:
            errors.append(f"{ctx}: native CTest '{name}' not found in CMakeLists.txt")

    def check_workflow(name: str, ctx: str) -> None:
        if name not in workflows:
            errors.append(f"{ctx}: QEMU workflow '{name}' not found in CMakePresets.json")
        if name not in vp_workflows:
            errors.append(f"{ctx}: QEMU workflow '{name}' not found in tools/validation_plan.py")

    def check_symbols(headers: list[str], symbols: list[str], ctx: str) -> None:
        combined = []
        for hdr in headers:
            hdr_path = root / hdr
            if not hdr_path.is_file():
                errors.append(f"{ctx}: missing header '{hdr}'")
                continue
            combined.append(strip_c_comments(hdr_path.read_text(encoding="utf-8")))
        haystack = "\n".join(combined)
        for sym in symbols:
            if not re.search(rf"\b{re.escape(sym)}\b", haystack):
                errors.append(f"{ctx}: symbol '{sym}' not found in {headers}")

    check_adr(matrix.get("conformance_adr", ""), "matrix.conformance_adr")

    profile = matrix.get("profile", {})
    if not profile.get("xopen_unix_claimed", False):
        if unistd_path.is_file() and re.search(
            r"^\s*#\s*define\s+_XOPEN_UNIX\b",
            strip_c_comments(unistd_path.read_text(encoding="utf-8")),
            re.MULTILINE,
        ):
            errors.append("profile: _XOPEN_UNIX defined in unistd.h despite xopen_unix_claimed=false")

    claimed_macros = profile.get("claimed_macros", {})
    unclaimed_macros = profile.get("unclaimed_macros", {})
    overlap = set(claimed_macros) & set(unclaimed_macros)
    if overlap:
        errors.append(f"profile: macros present in both claimed and unclaimed: {sorted(overlap)}")

    for group_name, entries in (("claimed_macros", claimed_macros), ("unclaimed_macros", unclaimed_macros)):
        for macro, info in entries.items():
            expected_val = info.get("value")
            sc_name = info.get("sysconf")
            actual_val = unistd_macros.get(macro)
            if actual_val != expected_val:
                errors.append(
                    f"profile.{group_name}.{macro}: unistd.h defines {actual_val!r}, matrix expects {expected_val!r}"
                )
            if sc_name not in unistd_macros:
                errors.append(f"profile.{group_name}.{macro}: {sc_name} missing from include/posix/unistd.h")
            ret_expr = sysconf_returns.get(sc_name)
            if ret_expr is None:
                errors.append(
                    f"profile.{group_name}.{macro}: case {sc_name} missing from lib/posix/posix_sysconf.c"
                )
            else:
                expected_exprs = {macro, str(expected_val), f"{expected_val}L"}
                if ret_expr not in expected_exprs:
                    errors.append(
                        f"profile.{group_name}.{macro}: sysconf({sc_name}) returns '{ret_expr}', "
                        f"expected one of {sorted(expected_exprs)}"
                    )

    # Check 1-to-1 match between claimed option macros and option_groups.
    expected_option_macros = set(claimed_macros) - {"_POSIX_VERSION", "_POSIX2_VERSION"}
    option_group_macros = set()
    for opt in matrix.get("option_groups", []):
        ctx = f"option_groups.{opt.get('code')}"
        macro = opt.get("macro")
        option_group_macros.add(macro)
        if macro not in claimed_macros:
            errors.append(f"{ctx}: macro '{macro}' not in profile.claimed_macros")
        elif claimed_macros[macro]["sysconf"] != opt.get("sysconf"):
            errors.append(f"{ctx}: sysconf mismatch with profile.claimed_macros")
        for adr in opt.get("adrs", []):
            check_adr(adr, ctx)
        check_symbols(opt.get("headers", []), opt.get("required_symbols", []), ctx)
        for wf in opt.get("qemu_workflows", []):
            check_workflow(wf, ctx)

    if option_group_macros != expected_option_macros:
        missing = sorted(expected_option_macros - option_group_macros)
        extra = sorted(option_group_macros - expected_option_macros)
        errors.append(
            f"option_groups mismatch with claimed option macros: missing={missing}, extra={extra}"
        )

    # Check all public headers under include/posix are covered.
    posix_header_root = root / "include/posix"
    actual_headers = {
        p.relative_to(root).as_posix() for p in posix_header_root.rglob("*.h")
    } if posix_header_root.is_dir() else set()
    covered_headers: set[str] = set()
    seen_si_ids: set[str] = set()
    for row in matrix.get("system_interfaces", []):
        row_id = row.get("id", "<missing>")
        ctx = f"system_interfaces.{row_id}"
        if row_id in seen_si_ids:
            errors.append(f"{ctx}: duplicate id")
        seen_si_ids.add(row_id)
        if row.get("status") != "verified":
            errors.append(f"{ctx}: unexpected status {row.get('status')!r}")
        for som_id in row.get("som_ids", []):
            if som_id not in valid_soms:
                errors.append(f"{ctx}: unknown SOM ID '{som_id}'")
        for adr in row.get("adrs", []):
            check_adr(adr, ctx)
        headers = row.get("headers", [])
        if not headers:
            errors.append(f"{ctx}: headers list must not be empty")
        covered_headers.update(headers)
        check_symbols(headers, row.get("required_symbols", []), ctx)
        for impl in row.get("implementations", []):
            if not (root / impl).exists():
                errors.append(f"{ctx}: missing implementation path '{impl}'")
        for test_name in row.get("native_tests", []):
            check_ctest(test_name, ctx)
        for wf in row.get("qemu_workflows", []):
            check_workflow(wf, ctx)

    uncovered_headers = sorted(actual_headers - covered_headers)
    if uncovered_headers:
        errors.append(f"uncovered headers under include/posix/: {uncovered_headers}")

    # Check shell & utilities rows (including applet presence in implementation sources).
    for row in matrix.get("shell_and_utilities", []):
        ctx = f"shell_and_utilities.{row.get('id')}"
        for som_id in row.get("som_ids", []):
            if som_id not in valid_soms:
                errors.append(f"{ctx}: unknown SOM ID '{som_id}'")
        for adr in row.get("adrs", []):
            check_adr(adr, ctx)
        impl_texts: list[str] = []
        for impl in row.get("implementations", []):
            impl_path = root / impl
            if not impl_path.exists():
                errors.append(f"{ctx}: missing implementation path '{impl}'")
                continue
            src_files = [impl_path] if impl_path.is_file() else sorted(
                p for p in impl_path.rglob("*") if p.is_file() and p.suffix in {".c", ".h"}
            )
            for sf in src_files:
                impl_texts.append(sf.read_text(encoding="utf-8"))
        combined_impl = "\n".join(impl_texts)
        for applet in row.get("applets", []):
            if f'"{applet}"' not in combined_impl and row.get("binary") != f"/bin/{applet}":
                errors.append(
                    f"{ctx}: applet/builtin '{applet}' not referenced as string literal in {row.get('implementations')}"
                )
        for test_name in row.get("native_tests", []):
            check_ctest(test_name, ctx)
        for wf in row.get("qemu_workflows", []):
            check_workflow(wf, ctx)

    # Check unclaimed/conditional rows.
    seen_unclaimed_ids: set[str] = set()
    for row in matrix.get("unclaimed_and_conditional", []):
        uid = row.get("id", "<missing>")
        ctx = f"unclaimed_and_conditional.{uid}"
        if uid in seen_unclaimed_ids:
            errors.append(f"{ctx}: duplicate id")
        seen_unclaimed_ids.add(uid)
        if row.get("classification") not in VALID_UNCLAIMED_CLASSIFICATIONS:
            errors.append(f"{ctx}: invalid classification {row.get('classification')!r}")
        if not row.get("surface") or not row.get("posix_condition"):
            errors.append(f"{ctx}: surface and posix_condition must be non-empty")

    # Check SOM-01..SOM-28 closure against staged-omission manifest.
    matrix_soms: list[str] = []
    for row in matrix.get("som_closure", []):
        som_id = row.get("som_id", "<missing>")
        ctx = f"som_closure.{som_id}"
        matrix_soms.append(som_id)
        if row.get("status") != "complete":
            errors.append(f"{ctx}: expected status 'complete', got {row.get('status')!r}")
        for adr in row.get("adrs", []):
            check_adr(adr, ctx)
        for test_name in row.get("native_tests", []):
            check_ctest(test_name, ctx)
        for wf in row.get("qemu_workflows", []):
            check_workflow(wf, ctx)
    if len(matrix_soms) != len(set(matrix_soms)):
        errors.append("som_closure contains duplicate SOM IDs")
    if set(matrix_soms) != set(manifest_soms):
        errors.append(
            f"som_closure mismatch with staged-omission manifest: "
            f"missing={sorted(set(manifest_soms) - set(matrix_soms))}, "
            f"extra={sorted(set(matrix_soms) - set(manifest_soms))}"
        )

    # Check pure-POSIX targets contain zero private micros headers or __micros__ guards.
    for target in matrix.get("pure_posix_targets", []):
        tpath = root / target
        if not tpath.exists():
            errors.append(f"pure_posix_targets: missing path '{target}'")
            continue
        files = [tpath] if tpath.is_file() else sorted(
            p for p in tpath.rglob("*") if p.is_file() and p.suffix in {".c", ".h"}
        )
        if not files:
            errors.append(f"pure_posix_targets: no C source/header files under '{target}'")
        for src in files:
            rel = src.relative_to(root).as_posix()
            text = strip_c_comments(src.read_text(encoding="utf-8"))
            if PRIVATE_INCLUDE_RE.search(text):
                errors.append(f"pure_posix_targets: private micros/ include found in '{rel}'")
            if TARGET_IFDEF_RE.search(text):
                errors.append(f"pure_posix_targets: __micros__ guard found in '{rel}'")

    # Check rendered Markdown synchronization and ASCII purity.
    if check_markdown_sync:
        md_path = root / MARKDOWN_RELATIVE_PATH
        expected_md = render_markdown(matrix)
        if not expected_md.isascii():
            errors.append("rendered POSIX conformance Markdown contains non-ASCII characters")
        if not md_path.is_file():
            errors.append(f"missing rendered Markdown matrix: {MARKDOWN_RELATIVE_PATH}")
        else:
            actual_md = md_path.read_text(encoding="utf-8")
            if actual_md != expected_md:
                errors.append(
                    f"{MARKDOWN_RELATIVE_PATH} is out of sync with {MATRIX_RELATIVE_PATH}; "
                    f"run tools/check_posix_conformance.py --write-markdown"
                )

    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument(
        "--write-markdown",
        action="store_true",
        help="Regenerate docs/conformance/posix-2024-capability-matrix.md from JSON",
    )
    args = parser.parse_args(argv)
    root = args.root.resolve()

    if args.write_markdown:
        matrix = json.loads((root / MATRIX_RELATIVE_PATH).read_text(encoding="utf-8"))
        rendered = render_markdown(matrix)
        if not rendered.isascii():
            print("error: rendered Markdown is not pure ASCII", file=sys.stderr)
            return 1
        md_path = root / MARKDOWN_RELATIVE_PATH
        md_path.parent.mkdir(parents=True, exist_ok=True)
        md_path.write_text(rendered, encoding="utf-8", newline="\n")

    errors = validate_repository(root, check_markdown_sync=True)
    if errors:
        for err in errors:
            print(f"error: {err}", file=sys.stderr)
        return 1

    matrix = json.loads((root / MATRIX_RELATIVE_PATH).read_text(encoding="utf-8"))
    print(
        f"validated POSIX.1-2024 conformance matrix: "
        f"{len(matrix['system_interfaces'])} system-interface rows, "
        f"{len(matrix['option_groups'])} claimed option groups, "
        f"{len(matrix['shell_and_utilities'])} shell/utility suites, "
        f"{len(matrix['unclaimed_and_conditional'])} unclaimed/conditional entries, "
        f"{len(matrix['som_closure'])} SOM closures, "
        f"{len(matrix['pure_posix_targets'])} pure-POSIX targets"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

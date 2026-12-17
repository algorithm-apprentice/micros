#!/usr/bin/env -S python3.15 -E -S -B

"""Verify and render the versioned POSIX.1-2024 conformance capability matrix."""

import argparse
import json
import re
import sys
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools.cmake_sources import read_all_cmake_sources


MATRIX_RELATIVE_PATH = Path("docs/conformance/posix-2024-capability-matrix.json")
MARKDOWN_RELATIVE_PATH = Path("docs/conformance/posix-2024-capability-matrix.md")

ADR_ROW_RE = re.compile(
    r"^\|\s*\[(\d{4})\]\(([^)]+)\)\s*\|\s*[^|]+\|\s*(Proposed|Accepted|Rejected|Superseded)\s*\|$",
    re.MULTILINE,
)
SOM_LINE_RE = re.compile(r"^\|\s*(SOM-\d{2})\s*\|(.*)$", re.MULTILINE)
CTEST_RE = re.compile(r"add_test\(\s*NAME\s+([^\s\)]+)")
MACRO_INT_RE = re.compile(
    r"^\s*#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)\s+\(?(-?\d+)[uUlL]*\)?\s*$",
    re.MULTILINE,
)
SYSCONF_FUNC_RE = re.compile(r"\blong\s+sysconf\s*\(\s*int\s+(\w+)\s*\)\s*\{")
RETURN_STMT_RE = re.compile(r"\breturn\s+([^;]+);")
INCLUDE_DIRECTIVE_RE = re.compile(r'^\s*#\s*include\s*([<"])([^">]+)[">]', re.MULTILINE)
FORBIDDEN_INCLUDE_PREFIXES = ("micros/", "include/", "lib/", "kernel/", "servers/", "user/", "../", "/")
TARGET_IFDEF_RE = re.compile(r"\b__micros__\b")
C_COMMENT_RE = re.compile(r"//[^\n]*|/\*.*?\*/", re.DOTALL)

EXCLUDED_UNISTD_POSIX_MACROS = frozenset({"_POSIX_VDISABLE"})
VALID_UNCLAIMED_CLASSIFICATIONS = frozenset({
    "not_yet_implemented",
    "unclaimed_optional",
    "unclaimed_xsi",
    "conditionally_inapplicable",
    "future_platform_extension",
})
VALID_OPTION_CONFORMANCE = frozenset({"complete", "subprofile"})
VALID_CONFORMANCE_SCOPES = frozenset({
    "posix_2024_subprofile_baseline",
    "posix_2024_complete",
})


def strip_c_comments(text: str) -> str:
    return C_COMMENT_RE.sub(" ", text)


def parse_adr_index(root: Path) -> dict[str, tuple[str, str]]:
    """Return {adr_id: (filename, status)} from docs/adr/README.md."""
    readme = root / "docs/adr/README.md"
    if not readme.is_file():
        return {}
    return {
        m.group(1): (m.group(2), m.group(3))
        for m in ADR_ROW_RE.finditer(readme.read_text(encoding="utf-8"))
    }


def parse_som_rows(root: Path) -> dict[str, str]:
    """Return {som_id: row_tail} from docs/research/posix-staged-omission-manifest.md."""
    manifest = root / "docs/research/posix-staged-omission-manifest.md"
    if not manifest.is_file():
        return {}
    return {m.group(1): m.group(2) for m in SOM_LINE_RE.finditer(manifest.read_text(encoding="utf-8"))}


def parse_ctests(root: Path) -> set[str]:
    source = read_all_cmake_sources(root)
    if not source:
        return set()
    return set(CTEST_RE.findall(source))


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


def _extract_brace_block(text: str, open_brace_idx: int) -> str:
    depth = 0
    for idx in range(open_brace_idx, len(text)):
        ch = text[idx]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return text[open_brace_idx + 1 : idx]
    return ""


def parse_sysconf_body(sysconf_path: Path) -> tuple[dict[str, tuple[str, bool]], tuple[str, bool] | None]:
    """
    Parse `long sysconf(int <param>)` switch body.

    Returns:
      - cases: {_SC_*: (return_expr, sets_errno)}
      - default_info: (return_expr, sets_errno_einval) or None
    """
    if not sysconf_path.is_file():
        return {}, None
    text = strip_c_comments(sysconf_path.read_text(encoding="utf-8"))
    fn_m = SYSCONF_FUNC_RE.search(text)
    if not fn_m:
        return {}, None
    param = fn_m.group(1)
    fn_body = _extract_brace_block(text, fn_m.end() - 1)
    sw_m = re.search(rf"\bswitch\s*\(\s*{re.escape(param)}\s*\)\s*\{{", fn_body)
    if not sw_m:
        return {}, None
    sw_body = _extract_brace_block(fn_body, sw_m.end() - 1)

    cases: dict[str, tuple[str, bool]] = {}
    default_info: tuple[str, bool] | None = None
    pending_cases: list[str] = []
    in_default = False
    chunk_lines: list[str] = []

    def flush(ret_expr: str) -> None:
        nonlocal in_default
        joined = " ".join(chunk_lines)
        sets_errno = bool(re.search(r"\berrno\s*=", joined))
        if in_default:
            sets_einval = bool(re.search(r"\berrno\s*=\s*EINVAL\b", joined))
            nonlocal default_info
            default_info = (ret_expr, sets_einval)
            in_default = False
        else:
            for sc in pending_cases:
                cases[sc] = (ret_expr, sets_errno)
            pending_cases.clear()
        chunk_lines.clear()

    for raw_line in sw_body.splitlines():
        line = raw_line.strip()
        if not line:
            continue
        case_m = re.match(r"^case\s+(_SC_[A-Za-z0-9_]+)\s*:(.*)$", line)
        if case_m:
            if in_default:
                in_default = False
                chunk_lines.clear()
            pending_cases.append(case_m.group(1))
            rest = case_m.group(2).strip()
            if rest:
                chunk_lines.append(rest)
                ret_m = RETURN_STMT_RE.search(rest)
                if ret_m:
                    flush(ret_m.group(1).strip())
            continue
        def_m = re.match(r"^default\s*:(.*)$", line)
        if def_m:
            pending_cases.clear()
            chunk_lines.clear()
            in_default = True
            rest = def_m.group(1).strip()
            if rest:
                chunk_lines.append(rest)
                ret_m = RETURN_STMT_RE.search(rest)
                if ret_m:
                    flush(ret_m.group(1).strip())
            continue
        if pending_cases or in_default:
            chunk_lines.append(line)
            ret_m = RETURN_STMT_RE.search(line)
            if ret_m:
                flush(ret_m.group(1).strip())

    return cases, default_info


def render_markdown(matrix: dict, adr_index: dict[str, tuple[str, str]] | None = None) -> str:
    profile = matrix["profile"]
    claimed = profile["claimed_macros"]
    runtime_macros = profile.get("runtime_macros", {})
    unclaimed = profile["unclaimed_macros"]
    adr_id = matrix["conformance_adr"]
    adr_file = adr_index[adr_id][0] if (adr_index and adr_id in adr_index) else f"{adr_id}.md"
    som_rows = matrix["som_closure"]
    som_range = f"`{som_rows[0]['som_id']}`..`{som_rows[-1]['som_id']}`" if som_rows else "`none`"
    complete_soms = sum(1 for row in som_rows if row["status"] == "complete")
    nyi_count = sum(
        1 for row in matrix["unclaimed_and_conditional"] if row["classification"] == "not_yet_implemented"
    )
    opt_complete = sum(1 for opt in matrix["option_groups"] if opt["conformance"] == "complete")
    opt_sub = sum(1 for opt in matrix["option_groups"] if opt["conformance"] == "subprofile")

    lines: list[str] = [
        "# POSIX.1-2024 Capability Matrix",
        "",
        "Generated from [`posix-2024-capability-matrix.json`](posix-2024-capability-matrix.json)",
        "and verified automatically by `tools/check_posix_conformance.py` and",
        "`tests/host/test_check_posix_conformance.py`.",
        "",
        f"- Schema version: `{matrix['schema_version']}`",
        f"- Target standard: `{matrix['standard']}`",
        f"- Conformance scope: `{matrix['conformance_scope']}`",
        f"- Target architecture: `{matrix['architecture']}`",
        f"- Governing ADR: [ADR-{adr_id}](../adr/{adr_file})",
        f"- `_POSIX_VERSION`: `{profile['posix_version']}L` (`_POSIX2_VERSION`: `{profile['posix2_version']}L`)",
        f"- `_XOPEN_UNIX` claimed: `{'yes' if profile['xopen_unix_claimed'] else 'no'}`",
        f"- System interface families verified: `{len(matrix['system_interfaces'])}`",
        f"- Claimed POSIX option groups verified: `{len(matrix['option_groups'])}` (`{opt_complete}` complete, `{opt_sub}` subprofile)",
        f"- Mandatory Base rows marked `not_yet_implemented`: `{nyi_count}`",
        f"- Optional / XSI / conditional / future rows documented: `{len(matrix['unclaimed_and_conditional']) - nyi_count}`",
        f"- Staged-omission manifest ({som_range}): `{complete_soms}/{len(som_rows)}` complete (`SOM-28`: `{som_rows[-1]['status'] if som_rows else 'none'}`)",
        "",
        "## Claimed Feature-Test Macros and `sysconf()` Profile",
        "",
        "| Feature-test macro | Compile-time value | Runtime `sysconf()` query | Status |",
        "| --- | --- | --- | --- |",
    ]
    for macro, info in claimed.items():
        val = f"{info['value']}L" if info["value"] >= 100000 else str(info["value"])
        lines.append(f"| `{macro}` | `{val}` | `{info['sysconf']}` | Claimed |")
    for macro, info in runtime_macros.items():
        lines.append(
            f"| `{macro}` | `{info['value']}` | `{info['sysconf']}` | Runtime-determined (`sysconf()`, `202405L` with live `NET`, `-1` without `NET`) |"
        )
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
            "| Option Code | Macro | `sysconf()` Query | Conformance | Subprofile Gaps | ADRs | Verified Symbols | QEMU Workflows |",
            "| --- | --- | --- | --- | --- | --- | --- | --- |",
        ]
    )
    for opt in matrix["option_groups"]:
        adrs = ", ".join(f"ADR-{a}" for a in opt["adrs"])
        syms = ", ".join(f"`{s}`" for s in opt["required_symbols"])
        qflows = ", ".join(f"`{w}`" for w in opt["qemu_workflows"])
        gaps = "; ".join(opt.get("subprofile_gaps", [])) or "none"
        lines.append(
            f"| `{opt['code']}` | `{opt['macro']}` | `{opt['sysconf']}` | `{opt['conformance']}` | {gaps} | {adrs} | {syms} | {qflows} |"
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
            "## Not-Yet-Implemented Base, Unclaimed Optional, XSI, Conditional, and Future Surfaces",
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
            "zero project-private `#include` directives and zero `__micros__` target branches:",
            "",
        ]
    )
    for target in matrix["pure_posix_targets"]:
        lines.append(f"- `{target}`")

    lines.extend(
        [
            "",
            f"## Staged-Omission Manifest Closure ({som_range})",
            "",
            "| SOM ID | Status | ADRs | Native Tests | QEMU Workflows |",
            "| --- | --- | --- | --- | --- |",
        ]
    )
    for row in som_rows:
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

    raw_matrix = matrix_path.read_text(encoding="utf-8")
    if not raw_matrix.isascii():
        errors.append(f"{MATRIX_RELATIVE_PATH} contains non-ASCII characters")
    try:
        matrix = json.loads(raw_matrix)
    except json.JSONDecodeError as exc:
        return [f"invalid JSON in {MATRIX_RELATIVE_PATH}: {exc}"]

    if matrix.get("schema_version") != "1.0":
        errors.append(f"unsupported schema_version: {matrix.get('schema_version')!r}")

    scope = matrix.get("conformance_scope")
    if scope not in VALID_CONFORMANCE_SCOPES:
        errors.append(f"invalid conformance_scope: {scope!r}")

    adr_index = parse_adr_index(root)
    ctests = parse_ctests(root)
    workflows = parse_workflows(root)
    vp_workflows = parse_validation_plan_workflows(root)
    unistd_path = root / "include/posix/unistd.h"
    sysconf_path = root / "lib/posix/posix_sysconf.c"
    unistd_macros = parse_int_macros(unistd_path)
    sysconf_cases, sysconf_default = parse_sysconf_body(sysconf_path)
    som_rows = parse_som_rows(root)
    valid_soms = set(som_rows)

    def check_nonempty(values: list, field: str, ctx: str) -> None:
        if not isinstance(values, list) or len(values) == 0:
            errors.append(f"{ctx}: '{field}' must be a non-empty list")

    def check_adr(adr_id: str, ctx: str) -> None:
        entry = adr_index.get(adr_id)
        status = entry[1] if entry else None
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

    # Validate profile invariants and reverse _POSIX_*/_XOPEN_* coverage in unistd.h.
    profile = matrix.get("profile", {})
    xopen_defined = unistd_path.is_file() and bool(re.search(
        r"^\s*#\s*define\s+_XOPEN_UNIX\b",
        strip_c_comments(unistd_path.read_text(encoding="utf-8")),
        re.MULTILINE,
    ))
    if not profile.get("xopen_unix_claimed", False):
        if xopen_defined:
            errors.append("profile: _XOPEN_UNIX defined in unistd.h despite xopen_unix_claimed=false")
    else:
        if not xopen_defined:
            errors.append("profile: _XOPEN_UNIX missing from unistd.h despite xopen_unix_claimed=true")

    claimed_macros = profile.get("claimed_macros", {})
    runtime_macros = profile.get("runtime_macros", {})
    unclaimed_macros = profile.get("unclaimed_macros", {})
    overlap_cu = set(claimed_macros) & set(unclaimed_macros)
    overlap_cr = set(claimed_macros) & set(runtime_macros)
    overlap_ru = set(runtime_macros) & set(unclaimed_macros)
    if overlap_cu or overlap_cr or overlap_ru:
        errors.append(
            f"profile: macros present in multiple macro groups: "
            f"{sorted(overlap_cu | overlap_cr | overlap_ru)}"
        )

    if claimed_macros.get("_POSIX_VERSION", {}).get("value") != profile.get("posix_version"):
        errors.append("profile: posix_version does not match claimed_macros._POSIX_VERSION.value")
    if claimed_macros.get("_POSIX2_VERSION", {}).get("value") != profile.get("posix2_version"):
        errors.append("profile: posix2_version does not match claimed_macros._POSIX2_VERSION.value")

    if sysconf_default is None or sysconf_default[0] != "-1" or not sysconf_default[1]:
        errors.append(
            "lib/posix/posix_sysconf.c: sysconf() default branch must set errno = EINVAL and return -1"
        )

    for group_name, entries in (
        ("claimed_macros", claimed_macros),
        ("runtime_macros", runtime_macros),
        ("unclaimed_macros", unclaimed_macros),
    ):
        for macro, info in entries.items():
            expected_val = info.get("value")
            sc_name = info.get("sysconf")
            if group_name == "claimed_macros" and (not isinstance(expected_val, int) or expected_val <= 0):
                errors.append(f"profile.{group_name}.{macro}: claimed macro value must be > 0")
            if group_name == "runtime_macros" and expected_val != 0:
                errors.append(f"profile.{group_name}.{macro}: runtime macro value must be 0")
            if group_name == "unclaimed_macros" and expected_val != -1:
                errors.append(f"profile.{group_name}.{macro}: unclaimed macro value must be -1")
            actual_val = unistd_macros.get(macro)
            if actual_val != expected_val:
                errors.append(
                    f"profile.{group_name}.{macro}: unistd.h defines {actual_val!r}, matrix expects {expected_val!r}"
                )
            if sc_name not in unistd_macros:
                errors.append(f"profile.{group_name}.{macro}: {sc_name} missing from include/posix/unistd.h")
            case_info = sysconf_cases.get(sc_name)
            if case_info is None:
                errors.append(
                    f"profile.{group_name}.{macro}: case {sc_name} missing from sysconf() in lib/posix/posix_sysconf.c"
                )
            else:
                ret_expr, sets_errno = case_info
                if group_name == "runtime_macros":
                    if not ret_expr or ret_expr in {"-1", "0", "0L", macro} or "(" not in ret_expr:
                        errors.append(
                            f"profile.{group_name}.{macro}: sysconf({sc_name}) returns '{ret_expr}', "
                            f"expected a runtime query call expression"
                        )
                else:
                    expected_exprs = {macro, str(expected_val), f"{expected_val}L"}
                    if ret_expr not in expected_exprs:
                        errors.append(
                            f"profile.{group_name}.{macro}: sysconf({sc_name}) returns '{ret_expr}', "
                            f"expected one of {sorted(expected_exprs)}"
                        )
                if sets_errno:
                    errors.append(
                        f"profile.{group_name}.{macro}: sysconf({sc_name}) must not modify errno"
                    )

    unistd_posix_feature_macros = {
        name for name in unistd_macros
        if (name.startswith("_POSIX_") or name.startswith("_POSIX2_") or name.startswith("_XOPEN_"))
        and name not in EXCLUDED_UNISTD_POSIX_MACROS
    }
    matrix_posix_feature_macros = set(claimed_macros) | set(runtime_macros) | set(unclaimed_macros)
    uncovered_posix_macros = sorted(unistd_posix_feature_macros - matrix_posix_feature_macros)
    if uncovered_posix_macros:
        errors.append(
            f"profile: unistd.h defines _POSIX*/_XOPEN* macros missing from matrix: {uncovered_posix_macros}"
        )

    # Check 1-to-1 match between claimed option macros and option_groups.
    expected_option_macros = set(claimed_macros) - {"_POSIX_VERSION", "_POSIX2_VERSION", "_XOPEN_VERSION"}
    option_group_macros: set[str] = set()
    seen_option_codes: set[str] = set()
    has_subprofile_option = False
    option_groups = matrix.get("option_groups", [])
    check_nonempty(option_groups, "option_groups", "matrix")
    for opt in option_groups:
        code = opt.get("code", "<missing>")
        ctx = f"option_groups.{code}"
        if code in seen_option_codes:
            errors.append(f"{ctx}: duplicate option code")
        seen_option_codes.add(code)
        conf = opt.get("conformance")
        if conf not in VALID_OPTION_CONFORMANCE:
            errors.append(f"{ctx}: invalid conformance {conf!r}")
        elif conf == "subprofile":
            has_subprofile_option = True
            check_nonempty(opt.get("subprofile_gaps", []), "subprofile_gaps", ctx)
        elif opt.get("subprofile_gaps"):
            errors.append(f"{ctx}: complete option group must not declare subprofile_gaps")
        macro = opt.get("macro")
        option_group_macros.add(macro)
        if macro not in claimed_macros:
            errors.append(f"{ctx}: macro '{macro}' not in profile.claimed_macros")
        elif claimed_macros[macro]["sysconf"] != opt.get("sysconf"):
            errors.append(f"{ctx}: sysconf mismatch with profile.claimed_macros")
        check_nonempty(opt.get("adrs", []), "adrs", ctx)
        check_nonempty(opt.get("headers", []), "headers", ctx)
        check_nonempty(opt.get("required_symbols", []), "required_symbols", ctx)
        check_nonempty(opt.get("qemu_workflows", []), "qemu_workflows", ctx)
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
    si_rows = matrix.get("system_interfaces", [])
    check_nonempty(si_rows, "system_interfaces", "matrix")
    for row in si_rows:
        row_id = row.get("id", "<missing>")
        ctx = f"system_interfaces.{row_id}"
        if row_id in seen_si_ids:
            errors.append(f"{ctx}: duplicate id")
        seen_si_ids.add(row_id)
        if row.get("status") != "verified":
            errors.append(f"{ctx}: unexpected status {row.get('status')!r}")
        check_nonempty(row.get("som_ids", []), "som_ids", ctx)
        check_nonempty(row.get("adrs", []), "adrs", ctx)
        check_nonempty(row.get("headers", []), "headers", ctx)
        check_nonempty(row.get("required_symbols", []), "required_symbols", ctx)
        check_nonempty(row.get("implementations", []), "implementations", ctx)
        check_nonempty(row.get("native_tests", []), "native_tests", ctx)
        check_nonempty(row.get("qemu_workflows", []), "qemu_workflows", ctx)
        for som_id in row.get("som_ids", []):
            if som_id not in valid_soms:
                errors.append(f"{ctx}: unknown SOM ID '{som_id}'")
        for adr in row.get("adrs", []):
            check_adr(adr, ctx)
        headers = row.get("headers", [])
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
    seen_sh_ids: set[str] = set()
    sh_rows = matrix.get("shell_and_utilities", [])
    check_nonempty(sh_rows, "shell_and_utilities", "matrix")
    for row in sh_rows:
        row_id = row.get("id", "<missing>")
        ctx = f"shell_and_utilities.{row_id}"
        if row_id in seen_sh_ids:
            errors.append(f"{ctx}: duplicate id")
        seen_sh_ids.add(row_id)
        check_nonempty(row.get("som_ids", []), "som_ids", ctx)
        check_nonempty(row.get("adrs", []), "adrs", ctx)
        check_nonempty(row.get("applets", []), "applets", ctx)
        check_nonempty(row.get("implementations", []), "implementations", ctx)
        check_nonempty(row.get("native_tests", []), "native_tests", ctx)
        check_nonempty(row.get("qemu_workflows", []), "qemu_workflows", ctx)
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

    # Check unclaimed/NYI/conditional rows.
    seen_unclaimed_ids: set[str] = set()
    has_nyi = False
    for row in matrix.get("unclaimed_and_conditional", []):
        uid = row.get("id", "<missing>")
        ctx = f"unclaimed_and_conditional.{uid}"
        if uid in seen_unclaimed_ids:
            errors.append(f"{ctx}: duplicate id")
        seen_unclaimed_ids.add(uid)
        cls = row.get("classification")
        if cls not in VALID_UNCLAIMED_CLASSIFICATIONS:
            errors.append(f"{ctx}: invalid classification {cls!r}")
        if cls == "not_yet_implemented":
            has_nyi = True
        if not row.get("surface") or not row.get("posix_condition"):
            errors.append(f"{ctx}: surface and posix_condition must be non-empty")

    # Enforce ADR-0081 honesty invariant: cannot claim full conformance while NYI/subprofile gaps remain.
    if (has_nyi or has_subprofile_option) and scope == "posix_2024_complete":
        errors.append(
            "conformance_scope cannot be 'posix_2024_complete' while not_yet_implemented or subprofile option gaps remain"
        )

    # Check SOM closure against staged-omission manifest.
    matrix_soms: list[str] = []
    som_closure = matrix.get("som_closure", [])
    check_nonempty(som_closure, "som_closure", "matrix")
    for row in som_closure:
        som_id = row.get("som_id", "<missing>")
        ctx = f"som_closure.{som_id}"
        matrix_soms.append(som_id)
        status = row.get("status")
        if som_id == "SOM-28":
            if has_nyi or has_subprofile_option:
                if status != "subprofile_verified":
                    errors.append(
                        f"{ctx}: must be 'subprofile_verified' while NYI/subprofile gaps remain (got {status!r})"
                    )
            elif status != "complete":
                errors.append(f"{ctx}: expected status 'complete', got {status!r}")
        else:
            if status != "complete":
                errors.append(f"{ctx}: expected status 'complete', got {status!r}")
            manifest_tail = som_rows.get(som_id, "")
            if manifest_tail and not re.search(r"\bComplet(?:e|ed)\b", manifest_tail):
                errors.append(
                    f"{ctx}: manifest row in docs/research/posix-staged-omission-manifest.md is not marked Complete"
                )
        check_nonempty(row.get("adrs", []), "adrs", ctx)
        check_nonempty(row.get("native_tests", []), "native_tests", ctx)
        check_nonempty(row.get("qemu_workflows", []), "qemu_workflows", ctx)
        for adr in row.get("adrs", []):
            check_adr(adr, ctx)
        for test_name in row.get("native_tests", []):
            check_ctest(test_name, ctx)
        for wf in row.get("qemu_workflows", []):
            check_workflow(wf, ctx)
    if len(matrix_soms) != len(set(matrix_soms)):
        errors.append("som_closure contains duplicate SOM IDs")
    if set(matrix_soms) != valid_soms:
        errors.append(
            f"som_closure mismatch with staged-omission manifest: "
            f"missing={sorted(valid_soms - set(matrix_soms))}, "
            f"extra={sorted(set(matrix_soms) - valid_soms)}"
        )

    # Check pure-POSIX targets contain zero private includes or __micros__ guards.
    pure_targets = matrix.get("pure_posix_targets", [])
    check_nonempty(pure_targets, "pure_posix_targets", "matrix")
    for target in pure_targets:
        tpath = root / target
        if not tpath.exists():
            errors.append(f"pure_posix_targets: missing path '{target}'")
            continue
        files = [tpath] if tpath.is_file() else sorted(
            p for p in tpath.rglob("*") if p.is_file() and p.suffix in {".c", ".h"}
        )
        if not files:
            errors.append(f"pure_posix_targets: no C source/header files under '{target}'")
        target_prefix = (target.rstrip("/") + "/") if tpath.is_dir() else None
        for src in files:
            rel = src.relative_to(root).as_posix()
            text = strip_c_comments(src.read_text(encoding="utf-8"))
            for delim, inc in INCLUDE_DIRECTIVE_RE.findall(text):
                if delim == "<":
                    if inc.startswith(FORBIDDEN_INCLUDE_PREFIXES) or ".." in inc.split("/"):
                        errors.append(
                            f"pure_posix_targets: project-private include <{inc}> found in '{rel}'"
                        )
                else:
                    if target_prefix is not None and inc.startswith(target_prefix) and ".." not in inc.split("/"):
                        continue
                    if inc.startswith(FORBIDDEN_INCLUDE_PREFIXES) or ".." in inc.split("/"):
                        errors.append(
                            f"pure_posix_targets: project-private include \"{inc}\" found in '{rel}'"
                        )
            if TARGET_IFDEF_RE.search(text):
                errors.append(f"pure_posix_targets: __micros__ guard found in '{rel}'")

    # Check rendered Markdown synchronization and ASCII purity.
    if check_markdown_sync:
        md_path = root / MARKDOWN_RELATIVE_PATH
        expected_md = render_markdown(matrix, adr_index)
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
        adr_index = parse_adr_index(root)
        rendered = render_markdown(matrix, adr_index)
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
        f"validated POSIX.1-2024 conformance matrix ({matrix['conformance_scope']}): "
        f"{len(matrix['system_interfaces'])} system-interface rows, "
        f"{len(matrix['option_groups'])} claimed option groups, "
        f"{len(matrix['shell_and_utilities'])} shell/utility suites, "
        f"{len(matrix['unclaimed_and_conditional'])} NYI/optional/conditional entries, "
        f"{len(matrix['som_closure'])} SOM closures, "
        f"{len(matrix['pure_posix_targets'])} pure-POSIX targets"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

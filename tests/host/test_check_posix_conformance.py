import json
import sys
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools import check_posix_conformance


def build_minimal_repo(root: Path) -> dict:
    """Create a minimal synthetic repository that passes validate_repository()."""
    (root / "docs/adr").mkdir(parents=True)
    (root / "docs/adr/README.md").write_text(
        "| [0188](0188-test.md) | Test conformance ADR | Accepted |\n",
        encoding="ascii",
    )
    (root / "docs/research").mkdir(parents=True)
    (root / "docs/research/posix-staged-omission-manifest.md").write_text(
        "| SOM-01 | Test item | a | Complete (ADR-0188) | c | d | e |\n"
        "| SOM-28 | Conformance | a | Subprofile baseline verified (ADR-0188) | c | d | e |\n",
        encoding="ascii",
    )
    (root / "include/posix").mkdir(parents=True)
    (root / "include/posix/unistd.h").write_text(
        "#define _POSIX_VDISABLE 0\n"
        "#define _POSIX_VERSION 202405L\n"
        "#define _POSIX2_VERSION 202405L\n"
        "#define _POSIX_SHELL 1\n"
        "#define _POSIX_SPAWN (-1)\n"
        "#define _SC_VERSION 7\n"
        "#define _SC_2_VERSION 40\n"
        "#define _SC_SHELL 39\n"
        "#define _SC_SPAWN 47\n"
        "long sysconf(int name);\n",
        encoding="ascii",
    )
    (root / "lib/posix").mkdir(parents=True)
    (root / "lib/posix/posix_sysconf.c").write_text(
        "static long helper(int name) {\n"
        "    switch (name) {\n"
        "    case _SC_SHELL: return -99;\n"
        "    default: return -1;\n"
        "    }\n"
        "}\n"
        "long sysconf(int name) {\n"
        "    switch (name) {\n"
        "    case _SC_VERSION:\n"
        "        return _POSIX_VERSION;\n"
        "    case _SC_2_VERSION:\n"
        "        return _POSIX2_VERSION;\n"
        "    case _SC_SHELL:\n"
        "        return _POSIX_SHELL;\n"
        "    case _SC_SPAWN:\n"
        "        return -1;\n"
        "    default:\n"
        "        errno = EINVAL;\n"
        "        return -1;\n"
        "    }\n"
        "}\n",
        encoding="ascii",
    )
    (root / "user/posix_sh").mkdir(parents=True)
    (root / "user/posix_sh/sh.c").write_text(
        '#include <unistd.h>\nconst char *applet = "true";\nint main(void) { return 0; }\n',
        encoding="ascii",
    )
    (root / "CMakeLists.txt").write_text(
        "add_test(NAME posix-conformance-workload COMMAND workload)\n",
        encoding="ascii",
    )
    (root / "CMakePresets.json").write_text(
        json.dumps({"workflowPresets": [{"name": "test-qemu-posix-conformance"}]}),
        encoding="ascii",
    )
    (root / "tools").mkdir(parents=True)
    (root / "tools/validation_plan.py").write_text(
        'QEMU_WORKFLOWS = (\n    "test-qemu-posix-conformance",\n)\n',
        encoding="ascii",
    )
    matrix = {
        "schema_version": "1.0",
        "standard": "IEEE Std 1003.1-2024",
        "conformance_scope": "posix_2024_subprofile_baseline",
        "architecture": "riscv64",
        "conformance_adr": "0188",
        "profile": {
            "posix_version": 202405,
            "posix2_version": 202405,
            "xopen_unix_claimed": False,
            "claimed_macros": {
                "_POSIX_VERSION": {"value": 202405, "sysconf": "_SC_VERSION"},
                "_POSIX2_VERSION": {"value": 202405, "sysconf": "_SC_2_VERSION"},
                "_POSIX_SHELL": {"value": 1, "sysconf": "_SC_SHELL"},
            },
            "unclaimed_macros": {
                "_POSIX_SPAWN": {"value": -1, "sysconf": "_SC_SPAWN"},
            },
        },
        "pure_posix_targets": ["user/posix_sh"],
        "system_interfaces": [
            {
                "id": "POSIX-SI-01",
                "area": "Core sysconf",
                "category": "posix_mandatory",
                "status": "verified",
                "som_ids": ["SOM-01"],
                "adrs": ["0188"],
                "headers": ["include/posix/unistd.h"],
                "required_symbols": ["sysconf", "_POSIX_SHELL"],
                "implementations": ["lib/posix/posix_sysconf.c"],
                "native_tests": ["posix-conformance-workload"],
                "qemu_workflows": ["test-qemu-posix-conformance"],
            }
        ],
        "option_groups": [
            {
                "code": "SHELL",
                "macro": "_POSIX_SHELL",
                "sysconf": "_SC_SHELL",
                "conformance": "complete",
                "adrs": ["0188"],
                "headers": ["include/posix/unistd.h"],
                "required_symbols": ["_POSIX_SHELL"],
                "qemu_workflows": ["test-qemu-posix-conformance"],
            }
        ],
        "shell_and_utilities": [
            {
                "id": "POSIX-SH-01",
                "binary": "/bin/sh",
                "description": "Shell",
                "som_ids": ["SOM-01"],
                "adrs": ["0188"],
                "applets": ["sh", "true"],
                "implementations": ["user/posix_sh/"],
                "native_tests": ["posix-conformance-workload"],
                "qemu_workflows": ["test-qemu-posix-conformance"],
            }
        ],
        "unclaimed_and_conditional": [
            {
                "id": "NYI-01",
                "surface": "Async I/O",
                "posix_condition": "Mandatory Base",
                "classification": "not_yet_implemented",
            },
            {
                "id": "OPT-01",
                "surface": "POSIX Spawn",
                "posix_condition": "Optional group SPN (_POSIX_SPAWN = -1)",
                "classification": "unclaimed_optional",
            },
        ],
        "som_closure": [
            {
                "som_id": "SOM-01",
                "status": "complete",
                "adrs": ["0188"],
                "native_tests": ["posix-conformance-workload"],
                "qemu_workflows": ["test-qemu-posix-conformance"],
            },
            {
                "som_id": "SOM-28",
                "status": "subprofile_verified",
                "adrs": ["0188"],
                "native_tests": ["posix-conformance-workload"],
                "qemu_workflows": ["test-qemu-posix-conformance"],
            },
        ],
    }
    write_matrix_and_markdown(root, matrix)
    return matrix


def write_matrix_and_markdown(root: Path, matrix: dict) -> None:
    adr_index = check_posix_conformance.parse_adr_index(root)
    (root / "docs/conformance").mkdir(parents=True, exist_ok=True)
    (root / check_posix_conformance.MATRIX_RELATIVE_PATH).write_text(
        json.dumps(matrix, indent=2) + "\n",
        encoding="ascii",
    )
    (root / check_posix_conformance.MARKDOWN_RELATIVE_PATH).write_text(
        check_posix_conformance.render_markdown(matrix, adr_index),
        encoding="ascii",
    )


class PosixConformanceMatrixTest(unittest.TestCase):
    def test_repository_matrix_passes(self):
        errors = check_posix_conformance.validate_repository(ROOT)
        self.assertEqual([], errors)

    def test_synthetic_baseline_passes_with_helper_switch_above_sysconf(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build_minimal_repo(root)
            self.assertEqual([], check_posix_conformance.validate_repository(root))

    def test_detects_uncovered_posix_header(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build_minimal_repo(root)
            (root / "include/posix/orphan.h").write_text("int orphan(void);\n", encoding="ascii")
            errors = check_posix_conformance.validate_repository(root)
            self.assertTrue(any("uncovered headers" in e and "orphan.h" in e for e in errors))

    def test_detects_missing_header_symbol(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            matrix = build_minimal_repo(root)
            matrix["system_interfaces"][0]["required_symbols"].append("nonexistent_api")
            write_matrix_and_markdown(root, matrix)
            errors = check_posix_conformance.validate_repository(root)
            self.assertTrue(any("nonexistent_api" in e for e in errors))

    def test_detects_macro_and_sysconf_return_and_errno_mismatch(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build_minimal_repo(root)
            (root / "lib/posix/posix_sysconf.c").write_text(
                "long sysconf(int name) {\n"
                "    switch (name) {\n"
                "    case _SC_VERSION: return _POSIX_VERSION;\n"
                "    case _SC_2_VERSION: return _POSIX2_VERSION;\n"
                "    case _SC_SHELL: return -1;\n"
                "    case _SC_SPAWN: errno = ENOSYS; return -1;\n"
                "    default: return -1;\n"
                "    }\n"
                "}\n",
                encoding="ascii",
            )
            errors = check_posix_conformance.validate_repository(root)
            self.assertTrue(any("_SC_SHELL" in e for e in errors))
            self.assertTrue(any("_SC_SPAWN" in e and "must not modify errno" in e for e in errors))
            self.assertTrue(any("default branch must set errno = EINVAL" in e for e in errors))

    def test_detects_uncovered_unistd_posix_macro(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build_minimal_repo(root)
            unistd = root / "include/posix/unistd.h"
            unistd.write_text(
                unistd.read_text(encoding="ascii") + "#define _POSIX_UNTRACKED 1\n",
                encoding="ascii",
            )
            errors = check_posix_conformance.validate_repository(root)
            self.assertTrue(any("_POSIX_UNTRACKED" in e for e in errors))

    def test_validates_runtime_determined_zero_macros_and_rejects_static_return(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            matrix = build_minimal_repo(root)
            unistd = root / "include/posix/unistd.h"
            unistd.write_text(
                unistd.read_text(encoding="ascii")
                + "#define _POSIX_IPV6 0\n#define _SC_IPV6 46\n",
                encoding="ascii",
            )
            (root / "lib/posix/posix_sysconf.c").write_text(
                "static long query_ipv6(void) { return -1; }\n"
                "long sysconf(int name) {\n"
                "    switch (name) {\n"
                "    case _SC_VERSION: return _POSIX_VERSION;\n"
                "    case _SC_2_VERSION: return _POSIX2_VERSION;\n"
                "    case _SC_SHELL: return _POSIX_SHELL;\n"
                "    case _SC_IPV6: return query_ipv6();\n"
                "    case _SC_SPAWN: return -1;\n"
                "    default: errno = EINVAL; return -1;\n"
                "    }\n"
                "}\n",
                encoding="ascii",
            )
            matrix["profile"]["runtime_macros"] = {
                "_POSIX_IPV6": {"value": 0, "sysconf": "_SC_IPV6"},
            }
            write_matrix_and_markdown(root, matrix)
            self.assertEqual(check_posix_conformance.validate_repository(root), [])

            (root / "lib/posix/posix_sysconf.c").write_text(
                "long sysconf(int name) {\n"
                "    switch (name) {\n"
                "    case _SC_VERSION: return _POSIX_VERSION;\n"
                "    case _SC_2_VERSION: return _POSIX2_VERSION;\n"
                "    case _SC_SHELL: return _POSIX_SHELL;\n"
                "    case _SC_IPV6: return -1;\n"
                "    case _SC_SPAWN: return -1;\n"
                "    default: errno = EINVAL; return -1;\n"
                "    }\n"
                "}\n",
                encoding="ascii",
            )
            errors = check_posix_conformance.validate_repository(root)
            self.assertTrue(any("_SC_IPV6" in e and "runtime query call" in e for e in errors))

    def test_detects_premature_complete_claim_while_nyi_remains(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            matrix = build_minimal_repo(root)
            matrix["conformance_scope"] = "posix_2024_complete"
            matrix["som_closure"][1]["status"] = "complete"
            write_matrix_and_markdown(root, matrix)
            errors = check_posix_conformance.validate_repository(root)
            self.assertTrue(any("cannot be 'posix_2024_complete'" in e for e in errors))
            self.assertTrue(any("SOM-28" in e and "subprofile_verified" in e for e in errors))

    def test_detects_empty_evidence_lists(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            matrix = build_minimal_repo(root)
            matrix["system_interfaces"][0]["native_tests"] = []
            matrix["option_groups"][0]["qemu_workflows"] = []
            write_matrix_and_markdown(root, matrix)
            errors = check_posix_conformance.validate_repository(root)
            self.assertTrue(any("system_interfaces.POSIX-SI-01" in e and "native_tests" in e for e in errors))
            self.assertTrue(any("option_groups.SHELL" in e and "qemu_workflows" in e for e in errors))

    def test_detects_non_accepted_adr_and_missing_gate(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            matrix = build_minimal_repo(root)
            matrix["system_interfaces"][0]["adrs"].append("9999")
            matrix["system_interfaces"][0]["native_tests"].append("ghost-ctest")
            matrix["system_interfaces"][0]["qemu_workflows"].append("test-qemu-ghost")
            write_matrix_and_markdown(root, matrix)
            errors = check_posix_conformance.validate_repository(root)
            self.assertTrue(any("ADR-9999" in e for e in errors))
            self.assertTrue(any("ghost-ctest" in e for e in errors))
            self.assertTrue(any("test-qemu-ghost" in e for e in errors))

    def test_detects_private_header_and_target_ifdef_leak(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build_minimal_repo(root)
            (root / "user/posix_sh/sh.c").write_text(
                '#include "lib/posix/posix_internal.h"\n#include "../common.h"\n'
                '#ifdef __micros__\n#endif\nconst char *a = "true";\n',
                encoding="ascii",
            )
            errors = check_posix_conformance.validate_repository(root)
            self.assertTrue(any("project-private include" in e for e in errors))
            self.assertTrue(any("__micros__ guard" in e for e in errors))

    def test_detects_markdown_out_of_sync(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            build_minimal_repo(root)
            (root / check_posix_conformance.MARKDOWN_RELATIVE_PATH).write_text(
                "# Stale\n", encoding="ascii"
            )
            errors = check_posix_conformance.validate_repository(root)
            self.assertTrue(any("out of sync" in e for e in errors))

    def test_detects_missing_som_closure_and_missing_applet(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            matrix = build_minimal_repo(root)
            matrix["som_closure"] = []
            matrix["shell_and_utilities"][0]["applets"].append("missing_applet")
            write_matrix_and_markdown(root, matrix)
            errors = check_posix_conformance.validate_repository(root)
            self.assertTrue(any("som_closure mismatch" in e for e in errors))
            self.assertTrue(any("missing_applet" in e for e in errors))


if __name__ == "__main__":
    unittest.main()

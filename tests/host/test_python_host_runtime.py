import ast
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

from tools import python_host_runtime


ROOT = Path(__file__).resolve().parents[2]


class PythonHostRuntimeTests(unittest.TestCase):
    def environment(self):
        return {
            "OPENSSL_CONF": "/dev/null",
            "SSL_CERT_FILE": "/dev/null",
            "SSL_CERT_DIR": "/dev/null",
        }

    def metadata(self):
        prefix = Path("/runtime")
        stdlib = prefix / "lib/python3.15"
        return {
            "implementation": "cpython",
            "version": [3, 15, 0],
            "releaselevel": "final",
            "cache_tag": "cpython-315",
            "gil_enabled": True,
            "py_gil_disabled": 0,
            "flags": {
                "ignore_environment": 1,
                "no_site": 1,
                "dont_write_bytecode": 1,
                "isolated": 0,
                "safe_path": 0,
            },
            "executable": str(prefix / "bin/python3.15"),
            "base_executable": str(prefix / "bin/python3.15"),
            "prefix": str(prefix),
            "base_prefix": str(prefix),
            "stdlib": str(stdlib),
            "paths": [
                str(ROOT),
                str(prefix / "lib/python315.zip"),
                str(stdlib),
                str(stdlib / "lib-dynload"),
            ],
            "cafile": None,
            "capath": None,
            "certificate_count": 0,
        }

    def test_exact_runtime_metadata_accepts_only_supported_python(self):
        metadata = self.metadata()
        python_host_runtime.validate_runtime_metadata(
            metadata,
            metadata["executable"],
            repository_root=ROOT,
            system="Linux",
        )
        for key, value in (
            ("implementation", "pypy"),
            ("version", [3, 16, 0]),
            ("releaselevel", "candidate"),
            ("cache_tag", "cpython-316"),
            ("gil_enabled", False),
            ("py_gil_disabled", 1),
            ("prefix", "/virtual"),
            ("cafile", "/external/cert.pem"),
            ("certificate_count", 1),
        ):
            changed = {**metadata, key: value}
            with self.subTest(key=key), self.assertRaises(
                python_host_runtime.UnsupportedPythonRuntime
            ):
                python_host_runtime.validate_runtime_metadata(
                    changed,
                    metadata["executable"],
                    repository_root=ROOT,
                    system="Linux",
                )

    def test_current_process_satisfies_the_exact_runtime_contract(self):
        with mock.patch.dict(os.environ, self.environment(), clear=True):
            metadata = python_host_runtime.require_current_runtime()
        self.assertEqual([3, 15], metadata["version"][:2])
        self.assertGreaterEqual(metadata["version"], [3, 15, 0])
        self.assertEqual("cpython-315", metadata["cache_tag"])
        self.assertEqual(0, metadata["certificate_count"])

    def test_documented_reusable_commands_export_runtime_before_use(self):
        building = (ROOT / "docs/development/building.md").read_text(
            encoding="utf-8"
        )
        blocks = re.findall(r"```bash\n(.*?)\n```", building, flags=re.DOTALL)
        exports = (
            "export MICROS_PYTHON=/absolute/path/to/python3.15",
            "export OPENSSL_CONF=/dev/null",
            "export SSL_CERT_FILE=/dev/null",
            "export SSL_CERT_DIR=/dev/null",
            "export CLANG_NO_DEFAULT_CONFIG=1",
            "export MICROS_CLANG=/absolute/path/to/clang",
            "export MICROS_LD_LLD=/absolute/path/to/ld.lld",
        )
        setup = next((block for block in blocks if all(export in block for export in exports)), None)
        self.assertIsNotNone(setup)
        for marker in (
            "--execute --producer",
            "--execute --reuse",
            "--record-workflow test-unit",
        ):
            block = next((item for item in blocks if marker in item), None)
            with self.subTest(marker=marker):
                self.assertIsNotNone(block)
                self.assertIn('"${MICROS_PYTHON}" -E -S -B', block)
                for export in exports:
                    self.assertLess(building.index(export), building.index(marker))

    def test_environment_and_child_execution_fail_closed(self):
        python_host_runtime.validate_environment(self.environment())
        for name, value in (
            ("PYTHONPATH", "/external"),
            ("PYTHONEXECUTABLE", "/tmp/fake"),
            ("__PYVENV_LAUNCHER__", "/tmp/fake"),
            ("_PYTHON_SYSCONFIGDATA_NAME", "_sysconfigdata_external"),
            ("_PYTHON_SYSCONFIGDATA_PATH", "/external"),
            ("_PYTHON_PROJECT_BASE", "/external"),
            ("_PYTHON_HOST_PLATFORM", "external-platform"),
            ("OPENSSL_MODULES", "/external"),
            ("SSL_CERT_FILE", "/external"),
            ("RANDFILE", "/tmp/random"),
            ("CTLOG_FILE", "/tmp/ctlog"),
        ):
            environment = {**self.environment(), name: value}
            with self.subTest(name=name), self.assertRaises(
                python_host_runtime.UnsupportedPythonRuntime
            ):
                python_host_runtime.validate_environment(environment)
        self.assertEqual(
            (sys.executable, "-E", "-S", "-B", "-c", "pass"),
            python_host_runtime.python_command(
                sys.executable,
                "-c",
                "pass",
                environment=self.environment(),
            ),
        )

    def test_sysconfig_overrides_fail_before_external_module_import(self):
        with tempfile.TemporaryDirectory() as temporary_directory:
            temporary = Path(temporary_directory)
            marker = temporary / "imported"
            module_name = "_sysconfigdata_micros_external"
            (temporary / f"{module_name}.py").write_text(
                "from pathlib import Path\n"
                f"Path({str(marker)!r}).write_text("
                "'imported', encoding='utf-8')\n"
                "build_time_vars = {'Py_GIL_DISABLED': 0}\n",
                encoding="utf-8",
            )
            environment = {
                **os.environ,
                **self.environment(),
                "_PYTHON_SYSCONFIGDATA_NAME": module_name,
                "_PYTHON_SYSCONFIGDATA_PATH": str(temporary),
            }
            command = python_host_runtime.python_command(
                sys.executable,
                str(ROOT / "tools/python_host_runtime.py"),
                "--selected",
                sys.executable,
                "--metadata",
                environment=self.environment(),
            )
            result = subprocess.run(
                command,
                env=environment,
                capture_output=True,
                check=False,
                text=True,
            )
            imported = marker.exists()

        self.assertEqual(2, result.returncode)
        self.assertIn("_PYTHON_SYSCONFIGDATA_NAME", result.stderr)
        self.assertIn("_PYTHON_SYSCONFIGDATA_PATH", result.stderr)
        self.assertFalse(imported)

    def test_empty_sysconfig_controls_fail_before_runtime_imports(self):
        real_import = __import__

        def guarded_import(name, *arguments, **keywords):
            if name in {"ssl", "sysconfig"}:
                raise AssertionError(
                    f"{name} imported before environment rejection"
                )
            return real_import(name, *arguments, **keywords)

        for name in (
            "_PYTHON_SYSCONFIGDATA_NAME",
            "_PYTHON_SYSCONFIGDATA_PATH",
            "_PYTHON_PROJECT_BASE",
            "_PYTHON_HOST_PLATFORM",
        ):
            environment = {**self.environment(), name: ""}
            with self.subTest(name=name), mock.patch(
                "builtins.__import__",
                side_effect=guarded_import,
            ), self.assertRaisesRegex(
                python_host_runtime.UnsupportedPythonRuntime,
                name,
            ):
                python_host_runtime.current_metadata(environment)

    def test_darwin_framework_identity_is_platform_scoped(self):
        metadata = self.metadata()
        framework = Path("/runtime/Python.framework/Versions/3.15")
        darwin = {
            **metadata,
            "executable": str(framework.parents[3] / "bin/python3.15"),
            "base_executable": str(framework / "bin/python3.15"),
            "prefix": str(framework),
            "base_prefix": str(framework),
            "stdlib": str(framework / "lib/python3.15"),
            "paths": [
                str(ROOT),
                str(framework / "lib/python315.zip"),
                str(framework / "lib/python3.15"),
                str(framework / "lib/python3.15/lib-dynload"),
            ],
        }
        python_host_runtime.validate_runtime_metadata(
            darwin,
            darwin["executable"],
            repository_root=ROOT,
            system="Darwin",
        )
        with self.assertRaises(python_host_runtime.UnsupportedPythonRuntime):
            python_host_runtime.validate_runtime_metadata(
                {**darwin, "base_executable": "/tmp/fake"},
                darwin["executable"],
                repository_root=ROOT,
                system="Darwin",
            )

    def test_cmake_and_child_sites_use_the_exact_prefix(self):
        from tools.cmake_sources import read_all_cmake_sources

        cmake = read_all_cmake_sources(ROOT)
        markers = (
            "DEFINED CACHE{MICROS_PYTHON}",
            "ENV{MICROS_PYTHON}",
            "ENV{MICROS_PYTHON_ROOT}",
            "--prefix python@3.15",
            "NAMES python3.15",
        )
        positions = [cmake.index(marker) for marker in markers]
        self.assertEqual(sorted(positions), positions)
        commands = re.findall(
            r'COMMAND\s+"\$\{MICROS_PYTHON\}"\s+([^\s]+)',
            cmake,
        )
        self.assertGreater(len(commands), 50)
        self.assertEqual({"${MICROS_PYTHON_ARGS}"}, set(commands))
        for relative in (
            "tests/host/user_elf_cli_cases.py",
            "tests/host/test_check_application_elf.py",
            "tests/host/source_snapshot.py",
            "tests/host/qemu_smoke_execution_cases.py",
            "tests/host/test_validation_context.py",
        ):
            text = (ROOT / relative).read_text(encoding="utf-8")
            self.assertNotIn('environment["PYTHONPATH"]', text, relative)
            self.assertNotIn('[sys.executable, "-B"', text, relative)

    def test_python_process_construction_avoids_direct_sys_executable(self):
        direct_commands = []
        paths = (
            sorted((ROOT / "tools").glob("*.py"))
            + sorted((ROOT / "tests/host").glob("*.py"))
        )
        for path in paths:
            relative = str(path.relative_to(ROOT))
            tree = ast.parse(path.read_text(encoding="utf-8"))
            for node in ast.walk(tree):
                if (
                    relative != "tests/host/test_python_host_runtime.py"
                    and isinstance(node, (ast.List, ast.Tuple))
                    and node.elts
                    and isinstance(node.elts[0], ast.Attribute)
                    and isinstance(node.elts[0].value, ast.Name)
                    and node.elts[0].value.id == "sys"
                    and node.elts[0].attr == "executable"
                ):
                    direct_commands.append(relative)
        self.assertEqual([], direct_commands)

    def test_executable_tools_have_the_python_315_shebang(self):
        executable_tools = [
            path
            for path in sorted((ROOT / "tools").glob("*.py"))
            if path.read_text(encoding="utf-8").startswith("#!")
        ]
        self.assertGreater(len(executable_tools), 15)
        for path in executable_tools:
            with self.subTest(path=path.name):
                self.assertEqual(
                    "#!/usr/bin/env -S python3.15 -E -S -B",
                    path.read_text(encoding="utf-8").splitlines()[0],
                )

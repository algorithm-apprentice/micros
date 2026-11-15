from pathlib import Path
import unittest
from unittest.mock import patch

from tests.host.pm_target_evidence import forbidden_path
from tools.stack_bound_collect import compiler_dependencies
from tools.stack_bound_types import FunctionKey, StackEvidenceError


class PmTargetEvidenceTest(unittest.TestCase):
    def test_owned_dependency_query_does_not_borrow_retired_targets(self):
        directory = Path("/build/pm")
        target = "CMakeFiles/pm.dir/pm_core.c.obj"
        valid = (target + ": #deps 1, deps mtime 1 (VALID)\n    /src/pm_core.c\n").encode()
        stale = b"old-probe.obj: #deps 1, deps mtime 1 (STALE)\n    /src/old.c\n"

        def query(arguments):
            return valid if arguments[-1:] == (target,) else valid + stale

        with patch("tools.stack_bound_collect.ninja_path", return_value="/ninja"), patch(
            "tools.stack_bound_collect._run", side_effect=query
        ) as run:
            self.assertEqual({target: (Path("/src/pm_core.c"),)}, compiler_dependencies(directory, (target,)))
            run.assert_called_once_with(("/ninja", "-C", directory, "-t", "deps", target))
            with self.assertRaisesRegex(StackEvidenceError, "stale"):
                compiler_dependencies(directory)

    def test_owned_stale_dependency_and_escaping_target_still_fail(self):
        with patch("tools.stack_bound_collect.ninja_path", return_value="/ninja"), patch(
            "tools.stack_bound_collect._run",
            return_value=b"pm.obj: #deps 1, deps mtime 1 (STALE)\n    /src/pm.c\n",
        ):
            with self.assertRaisesRegex(StackEvidenceError, "stale"):
                compiler_dependencies(Path("/build/pm"), ("pm.obj",))
        for targets in (("../outside.obj",), ("-all",), ("pm.obj", "pm.obj")):
            with self.subTest(targets=targets), self.assertRaises(StackEvidenceError):
                compiler_dependencies(Path("/build/pm"), targets)

    def test_audit_reached_through_a_helper_or_backend_is_not_hidden(self):
        graph = {"request": ("helper",), "helper": ("backend",), "backend": ("audit",), "audit": ()}
        self.assertEqual(("request", "helper", "backend", "audit"),
                         forbidden_path(graph, ("request",), "audit"))
        graph["backend"] = ("helper",)
        self.assertEqual((), forbidden_path(graph, ("request",), "audit"))
        with self.assertRaisesRegex(ValueError, "unresolved"):
            forbidden_path({"request": ("missing",)}, ("request",), "audit")

    def test_current_pm_carrier_keeps_its_capacity_admission_and_arguments(self):
        from tools.stack_bound_bindings import anchored_function

        root = Path(__file__).resolve().parents[2]
        unit = "servers/pm/pm_coordinator_requests.c"
        key = FunctionKey("source", "source.elf", unit, "reserve_public_child")
        anchored_function(root, key)
        source = (root / unit).read_text()
        changed = source.replace("pm_spawn_check_capacity(spawn->coordinator->table)", "pm_spawn_check_capacity(NULL)", 1)
        self.assertNotEqual(source, changed)
        original = Path.read_text

        def read(path, *args, **kwargs):
            return changed if path == root / unit else original(path, *args, **kwargs)

        with patch.object(Path, "read_text", read), self.assertRaisesRegex(StackEvidenceError, "current PM callback"):
            anchored_function(root, key)


if __name__ == "__main__":
    unittest.main()

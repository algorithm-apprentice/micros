from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from tests.host.pm_target_evidence import check_target_product, forbidden_path, qualified_fatal_entry, require_rooted_path
from tests.host.c_source_records import function_records
from tests.host.selected_pm_source import validate_movement_helper, validate_snapshot_movement
from tools.stack_bound_collect import compiler_dependencies
from tools.stack_bound_types import FunctionKey, StackEvidenceError


class PmTargetEvidenceTest(unittest.TestCase):
    def test_kernel_scope_rejects_unowned_configurations(self):
        with self.assertRaisesRegex(ValueError, "unowned configuration"):
            check_target_product(Path("."), kernel_variant="foreign")
        for arguments in ({"service_variant": "foreign"}, {
            "kernel_variant": "riscv64-pm-service-test", "service_variant": "riscv64-pm-service-test",
        }):
            with self.subTest(arguments=arguments), self.assertRaisesRegex(ValueError, "unowned configuration"):
                check_target_product(Path("."), **arguments)

    def test_movement_helper_keeps_extent_and_nonzero_fill_value(self):
        cases = (
            ("void copy(void *destination, const void *source, size_t size)",
             "COPY_UNIT", "(void)micros_runtime_memcpy(destination, source, size);"),
            ("void clear(void *storage, size_t size)",
             "CLEAR_UNIT", "(void)micros_runtime_memset(storage, 0, size);"),
            ("void pm_service_fill_bytes(void *storage, size_t size, uint8_t value)",
             "CLEAR_UNIT", "(void)micros_runtime_memset(storage, value, size);"),
        )
        for signature, unit, body in cases:
            record, = function_records(signature + "{" + body + "}").values()
            validate_movement_helper(record, unit)
            for changed in (body.replace("size)", "0)"), body + body, "if (size) {" + body + "}",
                            body.replace("micros_runtime_mem", "mem")):
                record, = function_records(signature + "{" + changed + "}").values()
                with self.subTest(body=changed), self.assertRaisesRegex(ValueError, "exact arguments"):
                    validate_movement_helper(record, unit)
        record, = function_records(cases[2][0] + "{" + cases[2][2].replace("value,", "0,") + "}").values()
        with self.assertRaisesRegex(ValueError, "exact arguments"):
            validate_movement_helper(record, "CLEAR_UNIT")

    def test_snapshot_copy_requires_its_original_guard_and_validation_order(self):
        body = (
            "if (micros_spawn_request_decode(bytes, size, &request)) { return; }"
            "error = micros_spawn_stack_layout_plan(&request, layout);"
            "if (bytes != coordinator->request_bytes) {"
            "(void)micros_runtime_memcpy(coordinator->request_bytes, bytes, size); }"
            "pm_common_zero_bytes(&coordinator->request_bytes[size], sizeof(coordinator->request_bytes) - size);"
        )
        record, = function_records("void snapshot(void) {" + body + "}").values()
        validate_snapshot_movement(record)
        for changed in (
            body.replace("bytes !=", "bytes =="), body.replace("bytes, size);", "bytes, size - 1);"),
            body.replace(" - size);", ");"), body.replace("if (bytes != coordinator->request_bytes)", ""),
        ):
            record, = function_records("void snapshot(void) {" + changed + "}").values()
            with self.subTest(body=changed), self.assertRaisesRegex(ValueError, "movement order"):
                validate_snapshot_movement(record)

    def test_fatal_work_cut_requires_current_source_and_no_machine_return(self):
        root = Path(__file__).resolve().parents[2]
        unit = "kernel/pm/pm_control_syscall_runtime.c"
        key = FunctionKey("source", "kernel/micros.elf", unit, "micros_pm_control_syscall_fail")
        flow = SimpleNamespace(instructions={0: (4, 0x13)}, successors={0: ()})
        self.assertTrue(qualified_fatal_entry(root, key, flow))
        for width, word in ((4, 0x8067), (2, 0x8082), (4, 0x10200073)):
            flow.instructions[0] = (width, word)
            with self.subTest(word=word), self.assertRaisesRegex(ValueError, "returning machine"):
                qualified_fatal_entry(root, key, flow)
        flow.instructions[0] = (4, 0x13)
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / unit
            source.parent.mkdir(parents=True)
            text = (root / unit).read_text()
            changed = text.replace("runtime->state != NULL", "runtime->state == NULL", 1)
            self.assertNotEqual(text, changed)
            source.write_text(changed)
            with self.assertRaisesRegex(ValueError, "source qualification"):
                qualified_fatal_entry(Path(directory), key, flow)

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

    def test_callback_member_path_cannot_replace_the_counterexample_root(self):
        graph = {"request": ("output",), "output": ("translate",), "translate": ("audit",)}
        require_rooted_path(graph, ("request",), ("audit",), ("request", "output", "translate", "audit"))
        for path in ((), ("translate", "audit"), ("request", "audit"), ("request", "output")):
            with self.subTest(path=path), self.assertRaisesRegex(ValueError, "complete rooted"):
                require_rooted_path(graph, ("request",), ("audit",), path)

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

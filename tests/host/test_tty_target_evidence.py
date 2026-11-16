from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from tests.host.c_source_records import function_records
from tests.host.tty_target_evidence import (
    require_acknowledgment_order, require_bounded_output_start, require_completion_dispatch,
    require_one_transmit, require_test_drain_scope, terminal_entry,
)
from tools.stack_bound_types import FunctionKey


class TtyTargetEvidenceTest(unittest.TestCase):
    def test_foreground_start_is_one_armed_sample_and_one_transmit(self):
        body = (
            "uart->output_head = (uint16_t)cursor;"
            "uart->output_count = (uint16_t)(uart->output_count + committed.produced_bytes);"
            "update_transmit_interrupt(uart, bus);"
            "line_status = bus_read(bus, MICROS_TTY_UART_REGISTER_LSR);"
            "if ((line_status & UART_LSR_TRANSMIT_EMPTY) != 0) {(void)transmit_available(uart, bus);}"
        )
        record, = function_records("void start(void) {" + body + "}").values()
        flow = SimpleNamespace(
            instructions={offset: (4, 0x13) for offset in range(0, 32, 4)},
            successors={offset: (offset + 4,) if offset != 28 else () for offset in range(0, 32, 4)},
            calls=tuple(SimpleNamespace(target_symbol=name, offset=offset) for name, offset in (
                ("update_transmit_interrupt", 4), ("bus_read", 12), ("transmit_available", 20))),
            continuations={4: 8, 12: 16, 20: 24},
        )
        require_bounded_output_start(record, flow)
        for point, targets, message in ((16, (12, 20), "repeat"), (0, (4, 12), "bypasses"), (8, (12, 20), "bypasses")):
            before = flow.successors[point]
            flow.successors[point] = targets
            with self.subTest(point=point), self.assertRaisesRegex(ValueError, message):
                require_bounded_output_start(record, flow)
            flow.successors[point] = before
        changed, = function_records("void start(void) {" + body.replace("!= 0", "== 0") + "}").values()
        with self.assertRaisesRegex(ValueError, "sampled-ready"):
            require_bounded_output_start(changed, flow)

    def test_drain_support_is_confined_to_exact_fixture_images(self):
        symbols = [SimpleNamespace(name=name, size=size) for name, size in (
            ("tty_test_drain", 1), ("micros_tty_test_drain_handle", 64), ("micros_tty_test_drain_progress", 64))]
        image = SimpleNamespace(symbols=symbols)
        units = {"tests/qemu/tty_output_drain.c"}
        target = "bootstrap/micros-tty-service.elf"
        require_test_drain_scope("riscv64-tty-service-test", target, image, units)
        require_test_drain_scope("riscv64-tty-service-image", target, SimpleNamespace(symbols=[]), set())
        for variant, name, actual, sources in (
            ("riscv64-tty-service-image", target, image, units),
            ("riscv64-tty-service-test", "kernel/micros.elf", image, units),
            ("riscv64-tty-service-image", target, SimpleNamespace(symbols=[]), units),
            ("riscv64-tty-service-test", target, image, set()),
            ("riscv64-tty-service-test", target, SimpleNamespace(symbols=symbols[1:]), units),
            ("riscv64-tty-service-test", target, SimpleNamespace(symbols=[
                SimpleNamespace(name="tty_test_drain", size=2), *symbols[1:]]), units),
        ):
            with self.subTest(variant=variant, name=name), self.assertRaisesRegex(ValueError, "drain"):
                require_test_drain_scope(variant, name, actual, sources)

    def test_one_transmit_requires_real_nonrepeating_thr_call(self):
        body = "bus_write(bus, MICROS_TTY_UART_REGISTER_RBR_THR_DLL, byte);"
        record, = function_records("void transmit(void) {" + body + "}").values()
        flow = SimpleNamespace(
            instructions={0: (4, 0x13), 4: (4, 0x13), 8: (4, 0x13), 12: (4, 0x13)},
            successors={0: (4,), 4: (8,), 8: (12,), 12: ()},
            calls=(SimpleNamespace(target_symbol="bus_write", offset=4),),
            continuations={4: 8},
        )
        require_one_transmit(record, flow)
        flow.successors[8] = (4, 12)
        with self.assertRaisesRegex(ValueError, "repeat"):
            require_one_transmit(record, flow)
        flow.successors[8] = (12,)
        changed, = function_records("void transmit(void) {" + body.replace("RBR_THR_DLL", "IER_DLM") + "}").values()
        with self.assertRaisesRegex(ValueError, "source-qualified"):
            require_one_transmit(changed, flow)
        flow.calls = ()
        with self.assertRaisesRegex(ValueError, "actual unique"):
            require_one_transmit(record, flow)

    def test_current_tty_callback_and_layout_qualification(self):
        from tests.host.selected_tty_evidence import NATIVE_SOURCES
        from tools.stack_bound_bindings import require_callback_type_scope
        from tools.stack_bound_callback_contracts import GROUPS

        root = Path(__file__).resolve().parents[2]
        groups = tuple(group for group in GROUPS if group.identifier in ("tty-uart", "tty-copy"))
        for group in groups:
            require_callback_type_scope(root, group, NATIVE_SOURCES)
        read = Path.read_text
        for relative, old, new in (
            ("servers/tty/tty_uart.h", "uint8_t (*read)", "uint16_t (*read)"),
            ("servers/tty/tty_service_core.h", "micros_tty_service_copy_fn copy;", "uint64_t padding; micros_tty_service_copy_fn copy;"),
            ("servers/tty/tty_uart.c", "uart->raw_count - count", "uart->raw_count + count"),
            ("servers/tty/tty_service.c", "micros_tty_control_irq_complete() !=", "micros_tty_control_irq_complete() =="),
            ("servers/tty/tty_service.c", "value & (uint8_t)~UINT8_C(0x20)", "UINT8_C(0)"),
            ("servers/tty/tty_diagnostic.c", "service->pending_write.active", "false"),
        ):
            path = root / relative
            original = path.read_text()
            self.assertIn(old, original)
            changed = original.replace(old, new, 1)

            def content(requested, *args, **kwargs):
                return changed if requested == path else read(requested, *args, **kwargs)

            with self.subTest(path=relative), patch.object(Path, "read_text", content), self.assertRaisesRegex(ValueError, "callback"):
                for group in groups:
                    require_callback_type_scope(root, group, NATIVE_SOURCES)

    def test_current_vfs_callback_retains_exact_write_grant(self):
        from tools.stack_bound_bindings import require_callback_type_scope
        from tools.stack_bound_callback_contracts import GROUPS

        root = Path(__file__).resolve().parents[2]
        group, = (value for value in GROUPS if value.identifier == "vfs-io")
        units = ("servers/vfs/vfs_console.c", "servers/vfs/vfs_service.c")
        require_callback_type_scope(root, group, units)
        path = root / units[0]
        original = path.read_text()
        read = Path.read_text
        old = "vfs_revoke_backend_grant(io, pending.tty_grant)"
        self.assertIn(old, original)
        changed = original.replace(old, "vfs_revoke_backend_grant(io, 0)", 1)

        def content(requested, *args, **kwargs):
            return changed if requested == path else read(requested, *args, **kwargs)

        with patch.object(Path, "read_text", content), self.assertRaisesRegex(ValueError, "callback"):
            require_callback_type_scope(root, group, units)

    def test_acknowledgment_requires_success_guard_and_actual_domination(self):
        body = (
            "if (micros_tty_control_irq_complete() != MICROS_SYSCALL_ABI_OK) { return false; }"
            "micros_tty_service_complete_read(state, io, &events);"
        )
        record, = function_records("bool handle(void) {" + body + "}").values()
        flow = SimpleNamespace(
            instructions={0: (4, 0x13), 4: (4, 0x13), 8: (4, 0x13), 12: (4, 0x13)},
            successors={0: (4,), 4: (8,), 8: (12,), 12: ()},
            calls=(SimpleNamespace(target_symbol="micros_tty_control_irq_complete", offset=4),
                   SimpleNamespace(target_symbol="micros_tty_service_complete_read", offset=8)),
        )
        require_acknowledgment_order(record, flow)
        flow.successors[0] = (4, 8)
        with self.assertRaisesRegex(ValueError, "dominate"):
            require_acknowledgment_order(record, flow)
        flow.successors[0] = (4,)
        changed, = function_records("bool handle(void) {" + body.replace("!=", "==") + "}").values()
        with self.assertRaisesRegex(ValueError, "successful-completion"):
            require_acknowledgment_order(changed, flow)
        flow.calls += (flow.calls[0],)
        with self.assertRaisesRegex(ValueError, "actual acknowledgment"):
            require_acknowledgment_order(record, flow)

    def test_completion_branch_cannot_borrow_cold_gate_or_another_command(self):
        arguments = "hart, frame, &request, state, bootstrap, registry, context"
        body = (
            "if (authority == MICROS_TTY_CONTROL_AUTHORITY_AUTHORIZED && "
            "(request.command == MICROS_TTY_CONTROL_DIAGNOSTIC_REGISTER || "
            "request.command == MICROS_TTY_CONTROL_DIAGNOSTIC_READ)) {"
            "frame->a0 = micros_diagnostic_control_dispatch(hart, frame, context, &request, state, bootstrap, registry);"
            "return MICROS_SYSCALL_RETURN_NORMAL; }"
            "if (request.command == MICROS_TTY_CONTROL_COMMIT) { return handle_commit(" + arguments + "); }"
            "if (request.command == MICROS_TTY_CONTROL_IRQ_COMPLETE) { return handle_complete(" + arguments + "); }"
        )
        record, = function_records("void dispatch(void) {" + body + "}").values()
        flow = SimpleNamespace(
            instructions={0: (4, 0x13), 4: (4, 0x13), 8: (4, 0x13)},
            successors={0: (4,), 4: (8,), 8: ()},
            calls=tuple(SimpleNamespace(target_symbol=name, offset=index * 4) for index, name in enumerate(
                ("micros_diagnostic_control_dispatch", "handle_commit", "handle_complete"))),
        )
        self.assertEqual(require_completion_dispatch(record, flow), ("handle_complete",))
        for changed in (
            body.replace("request.command == MICROS_TTY_CONTROL_IRQ_COMPLETE", "request.command == MICROS_TTY_CONTROL_COMMIT"),
            "micros_bootstrap_runtime_validate();" + body,
        ):
            record, = function_records("void dispatch(void) {" + changed + "}").values()
            with self.subTest(body=changed), self.assertRaises(ValueError):
                require_completion_dispatch(record, flow)
        record, = function_records("void dispatch(void) {" + body + "}").values()
        flow.successors[4] = ()
        with self.assertRaisesRegex(ValueError, "source/machine"):
            require_completion_dispatch(record, flow)

    def test_fatal_work_cut_cannot_hide_a_returning_entry(self):
        root = Path(__file__).resolve().parents[2]
        key = FunctionKey("source", "kernel/micros.elf", "kernel/tty/tty_interrupt.c", "fail_tty_interrupt")
        flow = SimpleNamespace(instructions={0: (4, 0x13)}, successors={0: ()})
        self.assertTrue(terminal_entry(root, key, flow))
        for width, word in ((4, 0x8067), (2, 0x8082), (4, 0x10200073)):
            flow.instructions[0] = width, word
            with self.subTest(word=word), self.assertRaisesRegex(ValueError, "returning"):
                terminal_entry(root, key, flow)


if __name__ == "__main__":
    unittest.main()

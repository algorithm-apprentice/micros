from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from tests.host.c_source_records import function_records
from tests.host.tty_target_evidence import (
    require_acknowledgment_order, require_completion_dispatch, terminal_entry,
)
from tools.stack_bound_types import FunctionKey


class TtyTargetEvidenceTest(unittest.TestCase):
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
            ("servers/tty/tty_uart.c", "uart->raw_count - count", "uart->raw_count + count"),
            ("servers/tty/tty_service.c", "micros_tty_control_irq_complete() !=", "micros_tty_control_irq_complete() =="),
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

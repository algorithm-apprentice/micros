import contextlib

import io

import sys

import unittest

from tools import run_qemu_smoke

from tests.host.qemu_smoke_test_fixture import (
    OBJECTS_READY_RECORD,
    PANIC_OUTPUT,
    TRAP_RECOVERY_OUTPUT,
    TIMER_TEST_OUTPUT,
    FRAME_ALLOCATOR_READY_RECORD,
    FRAME_ALLOCATOR_TEST_PASS,
    MMU_READY_RECORD,
    MMU_TEST_PASS,
    FRAME_OWNERSHIP_READY_RECORD,
    FRAME_OWNERSHIP_TEST_PASS,
    USER_ADDRESS_SPACE_TEST_PASS,
    USER_EXECUTION_TEST_PASS,
    SCHEDULER_TEST_PASS,
    FRAME_ALLOCATOR_OUTPUT,
    FRAME_ALLOCATOR_TEST_OUTPUT,
    MMU_OUTPUT,
    MMU_TEST_OUTPUT,
    FRAME_OWNERSHIP_OUTPUT,
    FRAME_OWNERSHIP_TEST_OUTPUT,
    USER_ADDRESS_SPACE_TEST_OUTPUT,
    USER_EXECUTION_TEST_OUTPUT,
    SCHEDULER_TEST_OUTPUT,
    ENDPOINT_TEST_PASS,
    ENDPOINT_TEST_OUTPUT,
    IPC_TEST_PASS,
    IPC_ADDRESS_SPACES_PASS,
    IPC_TEST_OUTPUT,
    OBJECT_MODEL_TEST_PASS,
    NESTED_TRAP_TEST_PASS,
    OBJECT_MODEL_TEST_OUTPUT,
    NESTED_TRAP_TEST_OUTPUT,
    TRAP_CONTEXT_RECORD,
    TRAP_PANIC_OUTPUT,
    SCHEDULER_INVALID_DIAGNOSTIC,
    SCHEDULER_INVALID_CONTEXT_RECORD,
    SCHEDULER_INVALID_OUTPUT,
)

from tests.host.qemu_smoke_classification_cases import (
    SmokeClassificationCases,
)

from tests.host.qemu_smoke_panic_cases import (
    PanicReportCases,
)

from tests.host.qemu_smoke_platform_cases import (
    PlatformReportCases,
)

from tests.host.qemu_smoke_memory_cases import (
    MemoryReportCases,
)

from tests.host.qemu_smoke_object_cases import (
    ObjectReportCases,
)

from tests.host.qemu_smoke_execution_cases import (
    NmSymbolCases,
    QemuCommandCases,
    QemuSerialInputCases,
    TapOutputCases,
)


class SmokeClassificationTest(
    SmokeClassificationCases,
    unittest.TestCase,
):
    pass



class ExpectedOutcomeTest(
    PanicReportCases,
    PlatformReportCases,
    MemoryReportCases,
    ObjectReportCases,
    unittest.TestCase,
):
    pass



class NmSymbolTest(
    NmSymbolCases,
    unittest.TestCase,
):
    pass



class QemuCommandTest(
    QemuCommandCases,
    unittest.TestCase,
):
    pass



class QemuSerialInputTest(
    QemuSerialInputCases,
    unittest.TestCase,
):
    pass



class TapOutputTest(
    TapOutputCases,
    unittest.TestCase,
):
    pass


class SmpSmokeTest(unittest.TestCase):
    def test_build_qemu_command_supports_smp(self):
        cmd_default = run_qemu_smoke.build_qemu_command(
            qemu="qemu-system-riscv64",
            kernel="/tmp/micros.elf",
        )
        self.assertEqual(cmd_default[cmd_default.index("-smp") + 1], "1")
        cmd_smp4 = run_qemu_smoke.build_qemu_command(
            qemu="qemu-system-riscv64",
            kernel="/tmp/micros.elf",
            smp=4,
        )
        self.assertEqual(cmd_smp4[cmd_smp4.index("-smp") + 1], "4")
        cmd_sifive = run_qemu_smoke.build_qemu_command(
            qemu="qemu-system-riscv64",
            kernel="/tmp/micros.elf",
            smp=2,
            machine="sifive_u",
        )
        self.assertEqual(cmd_sifive[cmd_sifive.index("-machine") + 1], "sifive_u")
        self.assertNotIn("-cpu", cmd_sifive)
        self.assertEqual(cmd_sifive[cmd_sifive.index("-smp") + 1], "2")

    def test_objects_ready_allows_nonzero_boot_hart_for_smp(self):
        output = (
            "MICROS_BOOT 0.1.0\n"
            "MICROS_OBJECTS_READY processes=0x0000000000000000 threads=0x0000000000000000 "
            "harts=0x0000000000000001 max-threads=0x0000000000000001 max-harts=0x0000000000000001 "
            "boot-hart=0x0000000000000002\n"
            "MICROS_TRAP_READY\n"
        )
        self.assertFalse(run_qemu_smoke._has_complete_objects_ready(output, smp=1))
        self.assertTrue(run_qemu_smoke._has_complete_objects_ready(output, smp=4))
        self.assertFalse(run_qemu_smoke._has_complete_objects_ready(output, smp=2))


if __name__ == "__main__":
    unittest.main()

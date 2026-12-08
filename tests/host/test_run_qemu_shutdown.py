import unittest
from unittest import mock

from tools import run_qemu_shutdown
from tools.python_host_runtime import python_command, selected_executable


class ShutdownRunnerTests(unittest.TestCase):
    @mock.patch("tools.run_qemu_shutdown.qemu_smoke_cli.main", return_value=0)
    def test_phase1_poweroff_passes_required_markers_and_serial_step(self, smoke_main):
        args = run_qemu_shutdown.parse_args(
            ["--qemu", "qemu-system-riscv64", "--kernel", "/tmp/micros.elf", "--timeout", "90"]
        )
        status = run_qemu_shutdown.run_phase1_poweroff(args)
        self.assertEqual(0, status)
        (argv,), _ = smoke_main.call_args
        self.assertIn("MICROS_SHUTDOWN_AUTH_PASS", argv)
        self.assertIn("MICROS_SHUTDOWN_GRACEFUL_SIGTERM_PASS", argv)
        self.assertIn("MICROS_SYSTEM_SHUTDOWN mode=poweroff", argv)
        self.assertIn("--serial-input-step-trigger", argv)

    @mock.patch("tools.run_qemu_shutdown.build_qemu_command")
    def test_phase2_live_cold_reboot_validates_two_boots_and_clean_exit(self, build_cmd):
        script = (
            "import sys\n"
            "def read_cr():\n"
            "    buf = bytearray()\n"
            "    while True:\n"
            "        ch = sys.stdin.buffer.read(1)\n"
            "        if not ch or ch == b'\\r':\n"
            "            return buf.decode('ascii')\n"
            "        buf.extend(ch)\n"
            "print('MICROS_BOOT 0.1.0', flush=True)\n"
            "sys.stdout.write('micros$ '); sys.stdout.flush()\n"
            "assert 'reboot' in read_cr()\n"
            "print('MICROS_SHUTDOWN_REBOOT_BEGIN', flush=True)\n"
            "print('MICROS_SYSTEM_SHUTDOWN mode=reboot', flush=True)\n"
            "print('MICROS_BOOT 0.1.0', flush=True)\n"
            "sys.stdout.write('micros$ '); sys.stdout.flush()\n"
            "assert 'poweroff-now' in read_cr()\n"
            "print('MICROS_SHUTDOWN_SECOND_BOOT_PASS', flush=True)\n"
            "print('MICROS_SYSTEM_SHUTDOWN mode=poweroff', flush=True)\n"
        )
        build_cmd.return_value = list(python_command(selected_executable(), "-c", script)) + [
            "-no-reboot"
        ]
        args = run_qemu_shutdown.parse_args(
            ["--qemu", "qemu-system-riscv64", "--kernel", "/tmp/micros.elf", "--timeout", "10"]
        )
        self.assertEqual(0, run_qemu_shutdown.run_phase2_live_cold_reboot(args))

    @mock.patch("tools.run_qemu_shutdown.build_qemu_command")
    def test_phase2_rejects_single_boot_or_panic(self, build_cmd):
        script = (
            "import sys\n"
            "print('MICROS_BOOT 0.1.0', flush=True)\n"
            "sys.stdout.write('micros$ '); sys.stdout.flush()\n"
            "while sys.stdin.buffer.read(1) not in (b'', b'\\r'):\n"
            "    pass\n"
            "print('MICROS_PANIC', flush=True)\n"
        )
        build_cmd.return_value = list(python_command(selected_executable(), "-c", script))
        args = run_qemu_shutdown.parse_args(
            ["--qemu", "qemu-system-riscv64", "--kernel", "/tmp/micros.elf", "--timeout", "10"]
        )
        self.assertEqual(1, run_qemu_shutdown.run_phase2_live_cold_reboot(args))

    @mock.patch("tools.run_qemu_shutdown.build_qemu_command")
    def test_phase2_rejects_out_of_order_markers_or_test_failure(self, build_cmd):
        script = (
            "import sys\n"
            "def read_cr():\n"
            "    while sys.stdin.buffer.read(1) not in (b'', b'\\r'):\n"
            "        pass\n"
            "print('MICROS_BOOT 0.1.0', flush=True)\n"
            "print('MICROS_SYSTEM_SHUTDOWN mode=poweroff', flush=True)\n"
            "sys.stdout.write('micros$ '); sys.stdout.flush()\n"
            "read_cr()\n"
            "print('MICROS_SHUTDOWN_REBOOT_BEGIN', flush=True)\n"
            "print('MICROS_SYSTEM_SHUTDOWN mode=reboot', flush=True)\n"
            "print('MICROS_BOOT 0.1.0', flush=True)\n"
            "sys.stdout.write('micros$ '); sys.stdout.flush()\n"
            "read_cr()\n"
            "print('MICROS_SHUTDOWN_SECOND_BOOT_PASS', flush=True)\n"
        )
        build_cmd.return_value = list(python_command(selected_executable(), "-c", script))
        args = run_qemu_shutdown.parse_args(
            ["--qemu", "qemu-system-riscv64", "--kernel", "/tmp/micros.elf", "--timeout", "10"]
        )
        self.assertEqual(1, run_qemu_shutdown.run_phase2_live_cold_reboot(args))

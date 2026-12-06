import signal
import unittest
from pathlib import Path
from unittest import mock

from tools import qemu_smoke_command, run_qemu_blk_reboot
from tools.python_host_runtime import python_command, selected_executable


class BlkRebootRunnerTests(unittest.TestCase):
    def test_build_qemu_command_appends_virtio_blk_only_when_requested(self):
        base = qemu_smoke_command.build_qemu_command(
            qemu="qemu-system-riscv64",
            kernel="/tmp/kernel.elf",
        )
        self.assertNotIn("-drive", base)
        self.assertNotIn("virtio-blk-device,drive=hd0", base)

        with_drive = qemu_smoke_command.build_qemu_command(
            qemu="qemu-system-riscv64",
            kernel="/tmp/kernel.elf",
            virtio_blk_drive="/tmp/disk.img",
        )
        self.assertIn("file=/tmp/disk.img,if=none,format=raw,id=hd0", with_drive)
        self.assertIn("virtio-blk-device,drive=hd0", with_drive)

    @mock.patch("tools.run_qemu_blk_reboot.qemu_smoke_cli.main")
    def test_two_boot_runner_shares_one_disk_image_across_both_boots(self, smoke_main):
        observed_disks = []

        def fake_main(argv):
            idx = argv.index("--virtio-blk-drive")
            disk = Path(argv[idx + 1])
            observed_disks.append((disk, disk.stat().st_size, argv[-1]))
            if len(observed_disks) == 1:
                disk.write_bytes(b"PERSIST" + b"\x00" * (4096 - 7))
            else:
                self.assertTrue(disk.read_bytes().startswith(b"PERSIST"))
            return 0

        smoke_main.side_effect = fake_main
        status = run_qemu_blk_reboot.main(
            [
                "--kernel",
                "/tmp/kernel.elf",
                "--disk-bytes",
                "4096",
                "--marker",
                "MICROS_BOOT 0.1.0",
                "--boot1-marker",
                "BOOT1_OK",
                "--boot2-marker",
                "BOOT2_OK",
            ]
        )
        self.assertEqual(0, status)
        self.assertEqual(2, len(observed_disks))
        self.assertEqual(observed_disks[0][0], observed_disks[1][0])
        self.assertEqual(4096, observed_disks[0][1])
        self.assertEqual("BOOT1_OK", observed_disks[0][2])
        self.assertEqual("BOOT2_OK", observed_disks[1][2])
        self.assertFalse(observed_disks[0][0].exists())

    def test_rejects_unaligned_disk_size(self):
        status = run_qemu_blk_reboot.main(
            [
                "--kernel",
                "/tmp/kernel.elf",
                "--disk-bytes",
                "1000",
                "--boot1-marker",
                "B1",
                "--boot2-marker",
                "B2",
            ]
        )
        self.assertEqual(2, status)

    def test_power_cut_requires_an_exact_terminated_line(self):
        command = python_command(
            selected_executable(), "-c",
            "import sys; sys.stdout.write('prefix CUT\\nCUT'); sys.stdout.flush()",
        )
        result, cut = run_qemu_blk_reboot.run_until_cut(command, 5, "CUT")
        self.assertFalse(cut)
        self.assertFalse(result.timed_out)
        self.assertEqual(0, result.return_code)

    def test_power_cut_terminates_the_process_at_the_marker(self):
        command = python_command(
            selected_executable(), "-c", "import signal; print('CUT', flush=True); signal.pause()",
        )
        result, cut = run_qemu_blk_reboot.run_until_cut(command, 5, "CUT")
        self.assertTrue(cut)
        self.assertFalse(result.timed_out)
        self.assertEqual(-signal.SIGKILL, result.return_code)
        self.assertEqual("CUT\n", result.output)

    @mock.patch("tools.run_qemu_blk_reboot.qemu_smoke_cli.main")
    @mock.patch("tools.run_qemu_blk_reboot.run_crash_boot", return_value=0)
    def test_recovery_requires_exact_success_record(self, crash_boot, smoke_main):
        smoke_main.return_value = 0
        self.assertEqual(0, run_qemu_blk_reboot.main([
            "--kernel", "/tmp/kernel.elf", "--cut-at-boot1-marker",
            "--boot1-marker", "CUT", "--boot2-marker", "RECOVERED",
        ]))
        crash_boot.assert_called_once()
        (arguments,), _ = smoke_main.call_args
        self.assertEqual("RECOVERED", arguments[arguments.index("--exact-transcript-line") + 1])

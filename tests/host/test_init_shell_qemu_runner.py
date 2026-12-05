import contextlib
import io
from pathlib import Path
import sys
import tempfile
import unittest

from tools.python_host_runtime import python_command
from tools import run_qemu_smoke


class InitShellQemuRunnerTest(unittest.TestCase):
    def test_writes_prompt_paced_steps_after_each_new_trigger(self):
        command = list(python_command(
            sys.executable,
            "-c",
            (
                "import sys\n"
                "for index in range(3):\n"
                "    if index == 0:\n"
                "        sys.stdout.write('mic')\n"
                "        sys.stdout.flush()\n"
                "    sys.stdout.write('ros$ ' if index == 0 else 'micros$ ')\n"
                "    sys.stdout.flush()\n"
                "    data = bytearray()\n"
                "    while not data or data[-1] != 13:\n"
                "        byte = sys.stdin.buffer.read(1)\n"
                "        if not byte:\n"
                "            break\n"
                "        data.extend(byte)\n"
                "    sys.stdout.write('got:' + data.hex() + '\\n')\n"
                "    sys.stdout.flush()\n"
            ),
        ))

        result = run_qemu_smoke.run_qemu(
            command,
            2.0,
            serial_input_steps=[
                ("micros$ ", b"one\r"),
                ("micros$ ", b"two\r"),
                ("micros$ ", b"three\r"),
            ],
        )

        self.assertFalse(result.timed_out)
        self.assertEqual(0, result.return_code)
        self.assertTrue(result.serial_input_sent)
        self.assertEqual(3, result.serial_input_steps_sent)
        self.assertEqual(
            "micros$ got:6f6e650d\n"
            "micros$ got:74776f0d\n"
            "micros$ got:74687265650d\n",
            result.output,
        )

    def test_requires_every_input_step_to_arm(self):
        command = list(python_command(
            sys.executable,
            "-c",
            (
                "import sys\n"
                "sys.stdout.write('micros$ ')\n"
                "sys.stdout.flush()\n"
                "sys.stdin.buffer.read(2)\n"
            ),
        ))

        result = run_qemu_smoke.run_qemu(
            command,
            2.0,
            serial_input_steps=[
                ("micros$ ", b"x\r"),
                ("micros$ ", b"y\r"),
            ],
        )

        self.assertFalse(result.timed_out)
        self.assertEqual(0, result.return_code)
        self.assertFalse(result.serial_input_sent)
        self.assertEqual(1, result.serial_input_steps_sent)

    def test_parses_paired_steps_and_exact_transcript_lines(self):
        with tempfile.TemporaryDirectory() as temporary:
            kernel = Path(temporary) / "micros.elf"
            kernel.write_bytes(b"elf")
            arguments = run_qemu_smoke.parse_arguments([
                "--kernel", str(kernel),
                "--marker", "done",
                "--serial-input-step-trigger", "micros$ ",
                "--serial-input-step-hex", "780d",
                "--serial-input-step-trigger", "micros$ ",
                "--serial-input-step-hex", "790d",
                "--exact-transcript-line", "first",
                "--exact-transcript-line", "last",
            ])

            self.assertEqual(
                [
                    ("micros$ ", b"x\r"),
                    ("micros$ ", b"y\r"),
                ],
                arguments.serial_input_steps,
            )
            self.assertEqual(
                ["first", "last"],
                arguments.exact_transcript_line,
            )

    def test_rejects_unpaired_step_options(self):
        with tempfile.TemporaryDirectory() as temporary:
            kernel = Path(temporary) / "micros.elf"
            kernel.write_bytes(b"elf")
            with contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit):
                    run_qemu_smoke.parse_arguments([
                        "--kernel", str(kernel),
                        "--marker", "done",
                        "--serial-input-step-trigger", "micros$ ",
                    ])

    def test_requires_exact_unique_terminated_transcript_slice(self):
        expected = ["first", "middle", "last"]

        def accepted(output):
            result = run_qemu_smoke.QemuResult(
                output=output,
                return_code=0,
                timed_out=False,
            )
            return run_qemu_smoke.matches_expected_result(
                result=result,
                observed_outcome=run_qemu_smoke.SmokeOutcome.PASS,
                expected_outcome=run_qemu_smoke.SmokeOutcome.PASS,
                markers=[],
                patterns=[],
                exact_transcript_lines=expected,
            )

        self.assertTrue(accepted("foundation\nfirst\nmiddle\nlast\n"))
        self.assertFalse(
            accepted("foundation\nfirst\nextra\nmiddle\nlast\n"),
        )
        self.assertFalse(accepted("first\nmiddle\nlast\nfirst\n"))
        self.assertFalse(accepted("first\nmiddle\nlast"))

    def test_handles_multiple_triggers_in_single_chunk_and_stdout_eof_before_exit(self):
        command = list(python_command(
            sys.executable,
            "-c",
            (
                "import os, sys, time\n"
                "sys.stdout.write('micros$ micros$ ')\n"
                "sys.stdout.flush()\n"
                "first = sys.stdin.buffer.read(4)\n"
                "second = sys.stdin.buffer.read(4)\n"
                "sys.stdout.write('seen:' + first.decode() + second.decode() + '\\n')\n"
                "sys.stdout.flush()\n"
                "os.close(1)\n"
                "time.sleep(0.05)\n"
            ),
        ))

        result = run_qemu_smoke.run_qemu(
            command,
            2.0,
            serial_input_steps=[
                ("micros$ ", b"one\r"),
                ("micros$ ", b"two\r"),
            ],
        )

        self.assertFalse(result.timed_out)
        self.assertEqual(0, result.return_code)
        self.assertTrue(result.serial_input_sent)
        self.assertEqual(2, result.serial_input_steps_sent)
        self.assertEqual("micros$ micros$ seen:one\rtwo\r\n", result.output)


if __name__ == "__main__":
    unittest.main()

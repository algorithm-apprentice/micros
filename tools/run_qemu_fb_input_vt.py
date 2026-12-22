#!/usr/bin/env -S python3.15 -E -S -B
"""Drive the real 4-hart QEMU QMP gate for FB (/dev/fb0), INPUT (/dev/input/event0), and Multi-VT (ADR-0272).

Verifies end-to-end on real QEMU RISC-V64 virt hardware:
  1. PCIe bochs-display (1234:1111) BAR0 (250 pages) + BAR2 (1 page) delegated via /sbin/pcid -> /sbin/fbd.
  2. POSIX /dev/fb0 ioctl(FBIOGET_FSCREENINFO, FBIOGET_VSCREENINFO, FBIOPUT_VSCREENINFO) + pwrite/pread,
     verified against real host-side QEMU QMP screendump PPM RGB pixels (both 640x400 and 320x240 modes).
  3. VirtIO-MMIO virtio-keyboard-device (id=18) -> /sbin/inputd (polled eventq) -> real QMP send-key hardware events ->
     POSIX /dev/input/event0 (EVIOCGNAME + 24-byte struct input_event) + active /dev/tty1 canonical input.
  4. Real hardware Alt+F2 via QMP send-key -> active VT switch to VT2 -> /dev/tty2 input + VT_WAITACTIVE
     wakeup + host QMP screendump verifying VT2 green banner and rendered text pixels in bochs-display VRAM.
  5. Non-root permission enforcement (EPERM on chvt, fbctl fill, /dev/vtm0).
  6. Flicker-free SEF Live Update of both /sbin/fbd (VRAM pixels preserved, lu_transfers=1) and
     /sbin/inputd (lu_transfers=1, post-LU QMP keystrokes delivered).
  7. Clean shutdown with resources=baseline and host e2fsck -fn 0 errors.
"""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import selectors
import shutil
import socket
import subprocess
import sys
import tempfile
import time

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools.run_qemu_ext2_root import PASS, verify_host_ext2


def parse_ppm(path: Path) -> tuple[int, int, bytes]:
    """Parse a binary P6 PPM image produced by QEMU QMP screendump."""
    raw = path.read_bytes()
    idx = 0
    tokens: list[bytes] = []
    n = len(raw)
    while len(tokens) < 4:
        while idx < n and raw[idx] in b" \t\r\n":
            idx += 1
        if idx < n and raw[idx] == ord("#"):
            while idx < n and raw[idx] != ord("\n"):
                idx += 1
            continue
        start = idx
        while idx < n and raw[idx] not in b" \t\r\n#":
            idx += 1
        if start == idx:
            raise ValueError(f"malformed PPM header in {path}")
        tokens.append(raw[start:idx])
    if tokens[0] != b"P6":
        raise ValueError(f"expected P6 PPM, got {tokens[0]!r}")
    width = int(tokens[1])
    height = int(tokens[2])
    maxval = int(tokens[3])
    if maxval != 255:
        raise ValueError(f"expected PPM maxval 255, got {maxval}")
    if idx < n and raw[idx] in b" \t\r\n":
        idx += 1
    pixels = raw[idx:]
    expected = width * height * 3
    if len(pixels) != expected:
        raise ValueError(f"PPM pixel length {len(pixels)} != expected {expected} ({width}x{height}x3)")
    return width, height, pixels


def ppm_pixel(width: int, pixels: bytes, x: int, y: int) -> tuple[int, int, int]:
    off = (y * width + x) * 3
    return pixels[off], pixels[off + 1], pixels[off + 2]


class QmpClient:
    """Minimal synchronous QMP Unix-socket client."""

    def __init__(self, sock_path: Path, deadline: float, proc: subprocess.Popen[bytes] | None = None) -> None:
        self._sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        while True:
            try:
                self._sock.connect(str(sock_path))
                break
            except OSError:
                if proc is not None and proc.poll() is not None:
                    raise RuntimeError(f"QEMU exited early (rc={proc.returncode}) before QMP connect")
                if time.monotonic() >= deadline:
                    raise TimeoutError(f"timed out connecting to QMP socket {sock_path}")
                time.sleep(0.05)
        self._sock.settimeout(15.0)
        self._buf = bytearray()
        greeting = self._read_msg()
        if "QMP" not in greeting:
            raise RuntimeError(f"unexpected QMP greeting: {greeting!r}")
        self.cmd("qmp_capabilities")

    def _read_msg(self) -> dict:
        while True:
            nl = self._buf.find(b"\n")
            if nl >= 0:
                line = bytes(self._buf[:nl]).decode("utf-8", errors="replace").strip()
                del self._buf[: nl + 1]
                if not line:
                    continue
                return json.loads(line)
            chunk = self._sock.recv(4096)
            if not chunk:
                raise EOFError("QMP socket closed unexpectedly")
            self._buf.extend(chunk)

    def cmd(self, execute: str, arguments: dict | None = None) -> dict:
        payload: dict = {"execute": execute}
        if arguments is not None:
            payload["arguments"] = arguments
        self._sock.sendall((json.dumps(payload) + "\n").encode("utf-8"))
        while True:
            msg = self._read_msg()
            if "event" in msg:
                continue
            if "error" in msg:
                raise RuntimeError(f"QMP {execute} failed: {msg['error']}")
            return msg

    def send_keys(self, *qcodes: str) -> None:
        for qc in qcodes:
            self.cmd("send-key", {"keys": [{"type": "qcode", "data": qc}]})

    def send_chord(self, *qcodes: str) -> None:
        self.cmd(
            "send-key",
            {"keys": [{"type": "qcode", "data": qc} for qc in qcodes]},
        )

    def screendump(self, out_ppm: Path) -> tuple[int, int, bytes]:
        self.cmd("screendump", {"filename": str(out_ppm)})
        return parse_ppm(out_ppm)

    def close(self) -> None:
        try:
            self._sock.close()
        except OSError:
            pass


class SerialSession:
    """Line-oriented serial driver over QEMU stdio (immune to command-echo false matches)."""

    def __init__(self, proc: subprocess.Popen[bytes], deadline: float) -> None:
        self.proc = proc
        self.deadline = deadline
        self.sel = selectors.DefaultSelector()
        assert proc.stdout is not None and proc.stdin is not None
        self.sel.register(proc.stdout, selectors.EVENT_READ)
        self.transcript = bytearray()

    def _read_some(self) -> None:
        assert self.proc.stdout is not None
        rem = self.deadline - time.monotonic()
        if rem <= 0:
            tail = self.transcript[-2048:].decode("utf-8", errors="replace")
            raise TimeoutError(f"serial session timed out; tail:\n{tail}")
        events = self.sel.select(min(rem, 0.25))
        if not events:
            if self.proc.poll() is not None:
                tail = self.transcript[-2048:].decode("utf-8", errors="replace")
                raise RuntimeError(f"QEMU exited early (rc={self.proc.returncode}); tail:\n{tail}")
            return
        chunk = os.read(self.proc.stdout.fileno(), 4096)
        if not chunk:
            tail = self.transcript[-2048:].decode("utf-8", errors="replace")
            raise EOFError(f"QEMU stdout EOF; tail:\n{tail}")
        self.transcript.extend(chunk)

    def wait_substrings(self, needles: tuple[str, ...], start_pos: int) -> None:
        encoded = [n.encode("utf-8") for n in needles]
        while True:
            hay = bytes(self.transcript[start_pos:])
            if all(n in hay for n in encoded):
                return
            self._read_some()

    def wait_lines_and_prompt(
        self,
        expected_lines: tuple[str, ...],
        start_pos: int,
        prompt: bytes | None = b"micros# ",
    ) -> None:
        targets = [ln.encode("utf-8") for ln in expected_lines]
        while True:
            seg = bytes(self.transcript[start_pos:])
            raw_lines = seg.split(b"\n")
            complete_lines = [ln.rstrip(b"\r") for ln in raw_lines[:-1]]
            tail_line = raw_lines[-1].rstrip(b"\r")
            all_matched = all(t in complete_lines for t in targets)
            if all_matched:
                if prompt is None:
                    return
                if tail_line.endswith(prompt):
                    return
            self._read_some()

    def send_cmd(
        self,
        cmd: str,
        expect_lines: tuple[str, ...],
        *,
        prompt: bytes | None = b"micros# ",
    ) -> None:
        assert self.proc.stdin is not None
        if len(cmd) >= 220:
            raise ValueError(f"serial command exceeds canonical line budget ({len(cmd)} >= 220): {cmd!r}")
        start_pos = len(self.transcript)
        self.proc.stdin.write((cmd + "\r").encode("utf-8"))
        self.proc.stdin.flush()
        self.wait_lines_and_prompt(expect_lines, start_pos, prompt=prompt)

    def close(self) -> None:
        self.sel.close()


def run_gate(args: argparse.Namespace) -> int:
    with tempfile.TemporaryDirectory(prefix="micros-fb-input-vt-") as td:
        tmp = Path(td)
        disk = tmp / "root.ext2.img"
        qmp_sock = tmp / "qmp.sock"
        shutil.copy2(args.os_image, disk)

        cmd = [
            args.qemu,
            "-machine", "virt,aia=none",
            "-cpu", "rv64",
            "-smp", "4",
            "-m", "256M",
            "-display", "none",
            "-monitor", "none",
            "-serial", "stdio",
            "-nic", "none",
            "-bios", "default",
            "-kernel", str(args.kernel),
            "-no-reboot",
            "-global", "virtio-mmio.force-legacy=false",
            "-drive", f"file={disk},if=none,format=raw,id=hd0",
            "-device", "virtio-blk-device,drive=hd0",
            "-device", "bochs-display,romfile=",
            "-device", "virtio-keyboard-device",
            "-qmp", f"unix:{qmp_sock},server=on,wait=off",
        ]

        deadline = time.monotonic() + args.timeout
        proc = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        qmp: QmpClient | None = None
        sess = SerialSession(proc, deadline)
        try:
            qmp = QmpClient(qmp_sock, deadline, proc=proc)

            boot_needles = tuple(args.marker) + ("MICROS_INIT_TEST_READY pid=1", "# ")
            sess.wait_substrings(boot_needles, 0)
            sess.send_cmd("PS1='micros''# '", ())

            # 1. Start /sbin/pcid, discover bochs-display (1234:1111), enable BAR0 + BAR2, start /sbin/fbd.
            sess.send_cmd(
                'PB=$(awk \'/^pcie/{sub(/base=/,"",$4);sub(/size=/,"",$5);print $4":"$5}\' /proc/platform)',
                (),
            )
            sess.send_cmd(
                '/sbin/service up -r 2 -M $PB pci /sbin/pcid -P /tmp/p.p -S /tmp/p.s >/dev/null && '
                'while [ ! -f /tmp/p.p ]; do :; done && echo PCI_UP_OK',
                ("PCI_UP_OK",),
            )
            sess.send_cmd(
                'FB=$(/sbin/lspci -n | awk \'/1234:1111/{print $1; exit}\')',
                (),
            )
            sess.send_cmd(
                'B0=$(/sbin/lspci --enable-bar "$FB" 0 | awk \'{sub(/bar0=/,"",$3);print $3}\') && '
                '[ -n "$B0" ] && echo B0_OK',
                ("B0_OK",),
            )
            sess.send_cmd(
                'B2=$(/sbin/lspci --enable-bar "$FB" 2 | awk \'{sub(/bar2=/,"",$3);print $3}\') && '
                '[ -n "$B2" ] && echo B2_OK',
                ("B2_OK",),
            )
            sess.send_cmd(
                '/sbin/service up -r 2 -M "${B0}:0xfa000" -M "${B2}:0x1000" fb '
                '/sbin/fbd -b "$FB" -P /tmp/f.p -S /tmp/f.s >/dev/null && echo FB_SVC_OK',
                ("FB_SVC_OK",),
            )
            sess.send_cmd(
                'while [ ! -f /tmp/f.p ]; do :; done && '
                '/sbin/lspci -v | grep -q "Driver in use: fbd" && '
                '/sbin/fbctl info | grep -q "id=bochs-display mode=640x400x32" && echo FB_UP_OK',
                ("FB_UP_OK",),
            )

            # 2. POSIX /dev/fb0 pwrite/pread + fbctl fill + host QMP screendump PPM verification.
            sess.send_cmd(
                '/sbin/fbctl fill 0 200 640 200 0x11aa44 && '
                '/sbin/fbctl pixel 100 250 | grep -q "0x11aa44" && echo FB_FILL_OK',
                ("FB_FILL_OK",),
            )
            sess.send_cmd(
                '/usr/libexec/osfull/fbinputprobe fbpwrite 0 00adbeef | grep -q "FB_PWRITE_OK" && '
                'echo FB_DRAW_OK',
                ("FB_DRAW_OK",),
            )
            w1, h1, px1 = qmp.screendump(tmp / "shot1.ppm")
            if (w1, h1) != (640, 400):
                raise AssertionError(f"shot1 expected 640x400, got {w1}x{h1}")
            p00 = ppm_pixel(w1, px1, 0, 0)
            p_rect = ppm_pixel(w1, px1, 100, 250)
            p_vt1 = ppm_pixel(w1, px1, 500, 8)
            if p00 != (0xAD, 0xBE, 0xEF):
                raise AssertionError(f"shot1 pixel(0,0)={p00}, expected (0xad,0xbe,0xef) from /dev/fb0 pwrite")
            if p_rect != (0x11, 0xAA, 0x44):
                raise AssertionError(f"shot1 pixel(100,250)={p_rect}, expected (0x11,0xaa,0x44) from fbctl fill")
            if p_vt1 != (0x00, 0x00, 0xAA):
                raise AssertionError(f"shot1 VT1 banner pixel(500,8)={p_vt1}, expected blue (0,0,0xaa)")

            # 3. Mode switch via POSIX FBIOPUT_VSCREENINFO (640x400 -> 320x240 -> 640x400) verified via QMP!
            sess.send_cmd(
                '/sbin/fbctl mode 320 240 32 | grep -q "mode=320x240x32" && '
                '/sbin/fbctl fill 10 10 20 20 0x3366cc && echo FB_MODE_320_OK',
                ("FB_MODE_320_OK",),
            )
            w_m, h_m, px_m = qmp.screendump(tmp / "shot_mode.ppm")
            if (w_m, h_m) != (320, 240):
                raise AssertionError(f"mode switch expected 320x240, got {w_m}x{h_m}")
            if ppm_pixel(w_m, px_m, 15, 15) != (0x33, 0x66, 0xCC):
                raise AssertionError(f"320x240 pixel(15,15) mismatch: {ppm_pixel(w_m, px_m, 15, 15)}")
            sess.send_cmd(
                '/sbin/fbctl mode 640 400 32 | grep -q "mode=640x400x32" && echo FB_MODE_640_OK',
                ("FB_MODE_640_OK",),
            )

            # 4. Start /sbin/inputd on real VirtIO-MMIO virtio-keyboard-device (id=18) + EVIOCGNAME check.
            sess.send_cmd(
                'INP=$(awk \'/id=18 /{sub(/base=/,"",$3);print $3":0x1000:0x70:0"}\' /proc/platform)',
                (),
            )
            sess.send_cmd(
                '/sbin/service up -r 2 -M "$INP" -D 1 input /sbin/inputd -P /tmp/i.p -S /tmp/i.s >/dev/null',
                (),
            )
            sess.send_cmd(
                'while [ ! -f /tmp/i.p ]; do :; done && '
                '/usr/libexec/osfull/fbinputprobe evname | grep -q "EVNAME=QEMU Virtio Keyboard" && '
                'echo INPUT_UP_OK',
                ("INPUT_UP_OK",),
            )

            # 5. Real QMP send-key hardware interrupts -> /dev/input/event0 + active /dev/tty1!
            sess.send_cmd(
                '/usr/libexec/osfull/fbinputprobe evread 4 > /tmp/ev.out & '
                'head -n 1 /dev/tty1 > /tmp/tty1.out & echo READY_KEYS_VT1',
                ("READY_KEYS_VT1",),
            )
            qmp.send_keys("h", "i", "ret")
            sess.send_cmd(
                'wait && grep -q "^hi$" /tmp/tty1.out && '
                'grep -q "EV type=1 code=35 val=1" /tmp/ev.out && echo INPUT_VT1_OK',
                ("INPUT_VT1_OK",),
            )

            # 6. Real hardware Alt+F2 VT switch via QMP -> VT_WAITACTIVE wakes + /dev/tty2 gets "vt2"!
            sess.send_cmd(
                '/usr/libexec/osfull/fbinputprobe vtwait 2 > /tmp/vtwait.out & '
                'head -n 1 /dev/tty2 > /tmp/tty2.out & echo READY_ALT_F2',
                ("READY_ALT_F2",),
            )
            qmp.send_chord("alt", "f2")
            qmp.send_keys("v", "t", "2", "ret")
            sess.send_cmd(
                'wait && grep -q "VT_WAIT_OK 2" /tmp/vtwait.out && grep -q "^vt2$" /tmp/tty2.out && '
                '[ "$(/sbin/chvt)" = "2" ] && grep -q "active=2" /proc/vt && echo INPUT_ALT_F2_OK',
                ("INPUT_ALT_F2_OK",),
            )
            # Wait deterministically until fbd observes vt=2 and flushes VT2 banner+glyphs before replying to stats.
            sess.send_cmd(
                'while ! /sbin/fbctl stats | grep -q "vt=2 "; do :; done && echo VT2_REDRAW_OK',
                ("VT2_REDRAW_OK",),
            )
            w2, h2, px2 = qmp.screendump(tmp / "shot2.ppm")
            if (w2, h2) != (640, 400):
                raise AssertionError(f"shot2 expected 640x400, got {w2}x{h2}")
            p_vt2_banner = ppm_pixel(w2, px2, 500, 8)
            if p_vt2_banner != (0x00, 0xAA, 0x00):
                raise AssertionError(f"shot2 VT2 banner pixel(500,8)={p_vt2_banner}, expected green (0,0xaa,0)")
            # Verify VT2 text row 1 (y in 16..31, x in 0..24) has non-black rendered glyph pixels from "vt2"!
            vt2_glyph_lit = any(
                ppm_pixel(w2, px2, x, y) != (0, 0, 0)
                for y in range(16, 32)
                for x in range(0, 24)
            )
            if not vt2_glyph_lit:
                raise AssertionError("shot2 VT2 row 1 has zero lit glyph pixels for echoed 'vt2'")

            # 7. Non-root permission checks (chvt, fbctl fill/pixel, /dev/vtm0, /dev/fb0 O_RDONLY, /dev/input/event0 O_RDONLY).
            sess.send_cmd(
                'useradd -m u1 && { su u1 -c "/sbin/chvt 3" 2>/dev/null && exit 1 || true; } && '
                '[ "$(/sbin/chvt)" = "2" ] && echo PERM_VT_OK',
                ("PERM_VT_OK",),
            )
            sess.send_cmd(
                'su u1 -c "/sbin/fbctl fill 0 0 10 10 0xff0000" 2>&1 | grep -q "fill failed (-1)" && '
                '{ su u1 -c "/sbin/fbctl pixel 10 10" 2>/dev/null && exit 1 || true; } && echo PERM_FB_SOCK_OK',
                ("PERM_FB_SOCK_OK",),
            )
            sess.send_cmd(
                '{ su u1 -c "cat /dev/vtm0" 2>/dev/null && exit 1 || true; } && '
                '{ su u1 -c "dd if=/dev/fb0 bs=4 count=1" 2>/dev/null && exit 1 || true; } && '
                'echo PERM_DEV1_OK',
                ("PERM_DEV1_OK",),
            )
            sess.send_cmd(
                '{ su u1 -c "dd if=/dev/input/event0 bs=24 count=1" 2>/dev/null && exit 1 || true; } && '
                'userdel -r u1 && echo PERM_OK',
                ("PERM_OK",),
            )

            # 8. Flicker-free SEF Live Update of /sbin/fbd (VRAM pixel preserved + lu_transfers=1) and /sbin/inputd!
            sess.send_cmd(
                '/sbin/fbctl fill 40 40 40 40 0xdd5522 && rm -f /tmp/f.p && '
                '/sbin/service update fb /sbin/fbd -b "$FB" -P /tmp/f.p -S /tmp/f.s | grep -q updates=1 && echo FB_LU_CMD_OK',
                ("FB_LU_CMD_OK",),
            )
            sess.send_cmd(
                'while [ ! -f /tmp/f.p ]; do :; done && '
                '/sbin/fbctl stats | grep -q "lu_transfers=1" && '
                '/sbin/fbctl pixel 50 50 | grep -q "0xdd5522" && echo FB_LU_OK',
                ("FB_LU_OK",),
            )
            w3, h3, px3 = qmp.screendump(tmp / "shot3.ppm")
            if ppm_pixel(w3, px3, 50, 50) != (0xDD, 0x55, 0x22):
                raise AssertionError(
                    f"shot3 post-LU pixel(50,50)={ppm_pixel(w3, px3, 50, 50)}, expected (0xdd,0x55,0x22)"
                )

            sess.send_cmd(
                'rm -f /tmp/i.p && '
                '/sbin/service update input /sbin/inputd -P /tmp/i.p -S /tmp/i.s | grep -q updates=1 && echo IN_LU_CMD_OK',
                ("IN_LU_CMD_OK",),
            )
            sess.send_cmd(
                'while [ ! -f /tmp/i.p ]; do :; done && '
                '/usr/libexec/osfull/fbinputprobe inputstats | grep -q "lu_transfers=1" && '
                'head -n 1 /dev/tty2 > /tmp/tty2_lu.out & echo READY_POST_LU_KEY',
                ("READY_POST_LU_KEY",),
            )
            qmp.send_keys("z", "ret")
            sess.send_cmd(
                'wait && grep -q "^z$" /tmp/tty2_lu.out && echo INPUT_LU_OK',
                ("INPUT_LU_OK",),
            )

            # 9. Clean teardown, /run unmount, exit -> resources=baseline!
            sess.send_cmd(
                '/sbin/service down input >/dev/null && /sbin/service down fb >/dev/null && '
                '/sbin/service down pci >/dev/null && echo SVC_DN_OK',
                ("SVC_DN_OK",),
            )
            sess.send_cmd(
                'rm -f /tmp/p.p /tmp/p.s /tmp/f.p /tmp/f.s /tmp/i.p /tmp/i.s /tmp/ev.out '
                '/tmp/tty1.out /tmp/tty2.out /tmp/tty2_lu.out /tmp/vtwait.out',
                (),
            )
            sess.send_cmd(
                'rm -f /var/run/fb.sock /var/run/input.sock /var/run/pci.sock && '
                'umount /run && echo CLEAN_OK',
                ("CLEAN_OK",),
            )
            sess.send_cmd("exit", (PASS,), prompt=None)
            proc.wait(timeout=max(5.0, deadline - time.monotonic()))
        except Exception:
            tail = sess.transcript[-4096:].decode("utf-8", errors="replace")
            print("=== QEMU SERIAL TRANSCRIPT TAIL ===", file=sys.stderr)
            print(tail, file=sys.stderr)
            raise
        finally:
            if qmp is not None:
                qmp.close()
            sess.close()
            if proc.poll() is None:
                proc.kill()
                proc.wait()

        # 10. Host e2fsck -fn clean check on ext2 root image.
        verify_host_ext2(disk, {})

    print("ok 1 - qemu-fb-input-vt (bochs-display QMP screendump, virtio-keyboard QMP send-key, multi-VT Alt+F2, EPERM, flicker-free SEF LU, e2fsck=0)")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Run real 4-hart QEMU QMP FB + INPUT + Multi-VT gate")
    parser.add_argument("--qemu", default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"))
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--os-image", required=True, type=Path)
    parser.add_argument("--timeout", type=int, default=240)
    parser.add_argument("--marker", action="append", default=[])
    return run_gate(parser.parse_args(argv))


if __name__ == "__main__":
    raise SystemExit(main())

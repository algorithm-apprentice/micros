import hashlib
import json
from pathlib import Path
import struct
import tempfile
import unittest

from tools import package_board_image as pbi


def _make_booti_header(
    *,
    code0: int = 0x0400006F,
    code1: int = 0,
    text_offset: int = 0x200000,
    image_size: int = 0x10000,
    flags: int = 0,
    version: int = 0x00000002,
    res1: int = 0,
    res2: int = 0,
    magic: bytes = b"RISCV\x00\x00\x00",
    magic2: bytes = b"RSC\x05",
    res3: int = 0,
) -> bytes:
    return struct.pack(
        "<IIQQQIIQ8s4sI",
        code0,
        code1,
        text_offset,
        image_size,
        flags,
        version,
        res1,
        res2,
        magic,
        magic2,
        res3,
    )


def _make_riscv_elf(
    *,
    link_addr: int = 0x80200000,
    vaddr_base: int | None = None,
    entry: int | None = None,
    text_body: bytes | None = None,
    data_offset: int = 0x2000,
    data_body: bytes = b"\xaa\xbb\xcc\xdd",
    bss_size: int = 0x4000,
) -> bytes:
    if vaddr_base is None:
        vaddr_base = link_addr
    if entry is None:
        entry = vaddr_base
    if text_body is None:
        text_body = _make_booti_header(image_size=0x10000) + b"\x13\x00\x00\x00" * 16

    e_ehsize = 64
    e_phentsize = 56
    e_phnum = 2
    ph_end = e_ehsize + e_phentsize * e_phnum
    seg0_off = 0x1000
    seg1_off = seg0_off + data_offset

    buf = bytearray(seg1_off + len(data_body))
    struct.pack_into(
        "<4sBBBBB7sHHIQQQIHHHHHH",
        buf,
        0,
        b"\x7fELF",
        2,
        1,
        1,
        0,
        0,
        bytes(7),
        2,
        243,
        1,
        entry,
        e_ehsize,
        0,
        0,
        e_ehsize,
        e_phentsize,
        e_phnum,
        0,
        0,
        0,
    )
    assert ph_end <= seg0_off
    # PT_LOAD 0: .text starting at link_addr
    struct.pack_into(
        "<IIQQQQQQ",
        buf,
        e_ehsize,
        1,
        5,
        seg0_off,
        vaddr_base,
        link_addr,
        len(text_body),
        len(text_body),
        0x1000,
    )
    # PT_LOAD 1: .data + .bss starting at link_addr + data_offset
    struct.pack_into(
        "<IIQQQQQQ",
        buf,
        e_ehsize + e_phentsize,
        1,
        6,
        seg1_off,
        vaddr_base + data_offset,
        link_addr + data_offset,
        len(data_body),
        len(data_body) + bss_size,
        0x1000,
    )
    buf[seg0_off : seg0_off + len(text_body)] = text_body
    buf[seg1_off : seg1_off + len(data_body)] = data_body
    return bytes(buf)


class PackageBoardImageTest(unittest.TestCase):
    def test_packages_reproducibly_with_valid_header_and_sha256sums(self):
        elf_bytes = _make_riscv_elf()
        disk_bytes = b"MFS_ROOT_DEMO" * 32
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            elf_path = root / "micros.elf"
            disk_path = root / "rootfs.img"
            elf_path.write_bytes(elf_bytes)
            disk_path.write_bytes(disk_bytes)

            out1 = root / "bundle1"
            out2 = root / "bundle2"
            m1 = pbi.package_board_image(
                elf_path=elf_path,
                output_dir=out1,
                profile="riscv64-os-full",
                disk_image=disk_path,
                fdt_name="jh7110-visionfive-2.dtb",
            )
            m2 = pbi.package_board_image(
                elf_path=elf_path,
                output_dir=out2,
                profile="riscv64-os-full",
                disk_image=disk_path,
                fdt_name="jh7110-visionfive-2.dtb",
            )
            self.assertEqual(m1, m2)

            expected_files = (
                "SHA256SUMS",
                "extlinux/extlinux.conf",
                "manifest.json",
                "micros.Image",
                "micros.elf",
                "rootfs.img",
                "uEnv.txt",
            )
            for rel in expected_files:
                b1 = (out1 / rel).read_bytes()
                b2 = (out2 / rel).read_bytes()
                self.assertEqual(b1, b2, f"non-deterministic artifact: {rel}")

            img = (out1 / "micros.Image").read_bytes()
            self.assertEqual(len(img), 0x2004)
            self.assertEqual(img[0x30:0x38], b"RISCV\x00\x00\x00")
            self.assertEqual(img[0x38:0x3C], b"RSC\x05")
            self.assertEqual(img[0x2000:0x2004], b"\xaa\xbb\xcc\xdd")

            extlinux = (out1 / "extlinux/extlinux.conf").read_text(encoding="ascii")
            self.assertIn("LINUX /micros.Image", extlinux)
            self.assertIn("FDT /jh7110-visionfive-2.dtb", extlinux)

            uenv = (out1 / "uEnv.txt").read_text(encoding="ascii")
            self.assertIn("kernel_addr_r=0x80200000", uenv)
            self.assertIn("booti ${kernel_addr_r} - ${fdt_addr_r}", uenv)

            # Verify every SHA256SUMS entry matches the on-disk file exactly.
            sums = (out1 / "SHA256SUMS").read_text(encoding="ascii").splitlines()
            parsed_sums = dict(line.split("  ", 1)[::-1] for line in sums)
            self.assertEqual(
                sorted(parsed_sums.keys()),
                [
                    "extlinux/extlinux.conf",
                    "manifest.json",
                    "micros.Image",
                    "micros.elf",
                    "rootfs.img",
                    "uEnv.txt",
                ],
            )
            for rel, digest in parsed_sums.items():
                self.assertEqual(
                    hashlib.sha256((out1 / rel).read_bytes()).hexdigest(),
                    digest,
                )

            manifest = json.loads((out1 / "manifest.json").read_text(encoding="ascii"))
            self.assertEqual(manifest["header"]["link_address"], "0x80200000")
            self.assertEqual(manifest["header"]["text_offset"], "0x200000")
            self.assertEqual(manifest["header"]["image_size"], 0x10000)

    def test_flattens_higher_half_elf_by_physical_load_address(self):
        elf_bytes = _make_riscv_elf(
            link_addr=0x80200000,
            vaddr_base=0xFFFFFFFF80000000,
            entry=0xFFFFFFFF80000000,
        )
        image_bytes, link_addr, mem_span = pbi.flatten_elf_to_image(elf_bytes)
        self.assertEqual(link_addr, 0x80200000)
        self.assertEqual(mem_span, 0x7000)
        header = pbi.parse_and_validate_booti_header(image_bytes, expected_min_size=mem_span)
        self.assertEqual(header["magic2"], "RSC\\x05")

    def test_default_uenv_and_extlinux_use_firmware_fdt(self):
        elf_bytes = _make_riscv_elf()
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            elf_path = root / "micros.elf"
            elf_path.write_bytes(elf_bytes)
            out = root / "bundle"
            pbi.package_board_image(elf_path=elf_path, output_dir=out)
            extlinux = (out / "extlinux/extlinux.conf").read_text(encoding="ascii")
            self.assertNotIn("FDT /", extlinux)
            uenv = (out / "uEnv.txt").read_text(encoding="ascii")
            self.assertIn("booti ${kernel_addr_r} - ${fdtcontroladdr}", uenv)

    def test_rejects_corrupt_header_and_unsafe_inputs(self):
        valid_body = _make_booti_header(image_size=0x10000) + b"\x13\x00\x00\x00" * 16
        cases = (
            ("bad_magic2", _make_booti_header(magic2=b"BAD!") + valid_body[64:]),
            ("bad_version", _make_booti_header(version=0x00000001) + valid_body[64:]),
            ("bad_code0_compressed", _make_booti_header(code0=0xA001) + valid_body[64:]),
            ("bad_text_offset", _make_booti_header(text_offset=0x100000) + valid_body[64:]),
            ("truncated_image_size", _make_booti_header(image_size=0x1000) + valid_body[64:]),
            ("unaligned_image_size", _make_booti_header(image_size=0x10001) + valid_body[64:]),
            ("nonzero_flags", _make_booti_header(flags=1) + valid_body[64:]),
        )
        for label, bad_text in cases:
            with self.subTest(case=label), tempfile.TemporaryDirectory() as tmp:
                elf_path = Path(tmp) / "bad.elf"
                elf_path.write_bytes(_make_riscv_elf(text_body=bad_text))
                with self.assertRaises(pbi.BoardImageError):
                    pbi.package_board_image(elf_path=elf_path, output_dir=Path(tmp) / "out")

        with tempfile.TemporaryDirectory() as tmp:
            elf_path = Path(tmp) / "bad_entry.elf"
            elf_path.write_bytes(_make_riscv_elf(entry=0x80200040))
            with self.assertRaises(pbi.BoardImageError):
                pbi.package_board_image(elf_path=elf_path, output_dir=Path(tmp) / "out")

            ok_elf = Path(tmp) / "ok.elf"
            ok_elf.write_bytes(_make_riscv_elf())
            with self.assertRaises(pbi.BoardImageError):
                pbi.package_board_image(
                    elf_path=ok_elf,
                    output_dir=Path(tmp) / "out2",
                    fdt_name="../escape.dtb",
                )
            with self.assertRaises(pbi.BoardImageError):
                pbi.package_board_image(
                    elf_path=ok_elf,
                    output_dir=Path(tmp) / "out2",
                    profile="bad\nLABEL inject",
                )

            # Re-packaging without disk_image removes any stale rootfs.img.
            disk_path = Path(tmp) / "disk.img"
            disk_path.write_bytes(b"DISK" * 16)
            reuse_dir = Path(tmp) / "reuse"
            pbi.package_board_image(
                elf_path=ok_elf, output_dir=reuse_dir, disk_image=disk_path
            )
            self.assertTrue((reuse_dir / "rootfs.img").is_file())
            pbi.package_board_image(elf_path=ok_elf, output_dir=reuse_dir)
            self.assertFalse((reuse_dir / "rootfs.img").exists())


if __name__ == "__main__":
    unittest.main()

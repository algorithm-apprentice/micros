from contextlib import redirect_stderr
import io
from pathlib import Path
import tempfile
import unittest

from tests.host.application_elf_test_fixture import build_application_elf
from tools import generate_ramfs_seed
from tools import generate_userland_seed
from tools.user_elf_format import ElfFormatError
from tools.user_elf_parse import parse_elf


def seed_files(seed):
    header = generate_ramfs_seed.HEADER.unpack_from(seed)
    paths = {}
    files = {}
    for index in range(header[5]):
        entry = generate_ramfs_seed.ENTRY.unpack_from(
            seed,
            generate_ramfs_seed.HEADER_SIZE
            + index * generate_ramfs_seed.ENTRY_SIZE,
        )
        parent, name_size, mode, offset, size, name = entry[:6]
        path = "/" if index == 0 else (
            paths[parent].rstrip("/")
            + "/"
            + name[:name_size].decode("ascii")
        )
        paths[index] = path
        if mode & generate_ramfs_seed.MODE_REGULAR:
            files[path] = (
                mode,
                seed[
                    generate_ramfs_seed.DATA_OFFSET + offset:
                    generate_ramfs_seed.DATA_OFFSET + offset + size
                ],
            )
    return files


class UserlandSeedTest(unittest.TestCase):
    def images(self):
        base = bytes(build_application_elf())
        images = {}
        for index, (role, _) in enumerate(
            generate_userland_seed.APPLICATION_PATHS,
        ):
            data = bytearray(base)
            data[0x2000] ^= index
            images[role] = parse_elf(bytes(data))
        return images

    def test_encodes_checked_userland_and_motd(self):
        images = self.images()
        seed = generate_userland_seed.build_userland_seed(images)
        files = seed_files(seed)
        expected = {
            path: (0x8000 | 0o555, images[role].data)
            for role, path in generate_userland_seed.APPLICATION_PATHS
        }
        expected["/etc/motd"] = (
            0x8000 | 0o444,
            b"micros ramfs\n",
        )
        self.assertEqual(expected, files)
        self.assertEqual(11, generate_ramfs_seed.HEADER.unpack_from(seed)[5])
        self.assertEqual(
            generate_ramfs_seed.image_digest(seed),
            generate_ramfs_seed.HEADER.unpack_from(seed)[9],
        )
        self.assertEqual(
            seed,
            generate_userland_seed.build_userland_seed(images),
        )

    def test_rejects_incomplete_or_invalid_application_set(self):
        images = self.images()
        del images["ps"]
        with self.assertRaises(ElfFormatError):
            generate_userland_seed.build_userland_seed(images)

        images = self.images()
        malformed = bytearray(images["ls"].data)
        malformed[24] ^= 4
        images["ls"] = parse_elf(bytes(malformed))
        with self.assertRaises(ElfFormatError):
            generate_userland_seed.build_userland_seed(images)

    def test_cli_preserves_previous_output_on_failure(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            output = root / "generated" / "userland-seed.bin"
            arguments = []
            for role, _ in generate_userland_seed.APPLICATION_PATHS:
                path = root / f"{role}.elf"
                path.write_bytes(build_application_elf())
                arguments.extend([f"--{role}-elf", str(path)])
            arguments.extend(["--output", str(output)])
            self.assertEqual(0, generate_userland_seed.main(arguments))
            before = output.read_bytes()
            (root / "ps.elf").write_bytes(b"not ELF")
            errors = io.StringIO()
            with redirect_stderr(errors):
                self.assertEqual(
                    1,
                    generate_userland_seed.main(arguments),
                )
            self.assertIn(
                "userland seed generation failed:",
                errors.getvalue(),
            )
            self.assertEqual(before, output.read_bytes())

    def test_posix_utils_minimal_seed_set(self):
        minimal = {
            "init": parse_elf(build_application_elf()),
            "shell": parse_elf(build_application_elf()),
            "posix_utils": parse_elf(build_application_elf()),
        }
        seed = generate_userland_seed.build_userland_seed(minimal)
        files = seed_files(seed)
        self.assertEqual(
            {"/sbin/init", "/bin/sh", "/bin/putils", "/etc/motd"},
            set(files),
        )
        self.assertEqual(8, generate_ramfs_seed.HEADER.unpack_from(seed)[5])
        self.assertEqual(
            generate_ramfs_seed.image_digest(seed),
            generate_ramfs_seed.HEADER.unpack_from(seed)[9],
        )
        del minimal["shell"]
        with self.assertRaises(ElfFormatError):
            generate_userland_seed.build_userland_seed(minimal)

    def test_posix_shell_minimal_seed_set(self):
        minimal = {
            "init": parse_elf(build_application_elf()),
            "shell": parse_elf(build_application_elf()),
            "cat": parse_elf(build_application_elf()),
            "posix_shell_unlink": parse_elf(build_application_elf()),
        }
        seed = generate_userland_seed.build_userland_seed(minimal)
        files = seed_files(seed)
        self.assertEqual(
            {"/sbin/init", "/bin/sh", "/bin/cat", "/sbin/rmtmp", "/etc/motd"},
            set(files),
        )

    def test_posix_ext_utils_minimal_seed_set(self):
        minimal = {
            "init": parse_elf(build_application_elf()),
            "shell": parse_elf(build_application_elf()),
            "posix_ext_utils": parse_elf(build_application_elf()),
            "posix_ext_utils_probe": parse_elf(build_application_elf()),
        }
        seed = generate_userland_seed.build_userland_seed(minimal)
        files = seed_files(seed)
        self.assertEqual(
            {"/sbin/init", "/bin/sh", "/bin/xutils", "/sbin/xutilstest", "/etc/motd"},
            set(files),
        )

    def test_posix_conformance_minimal_seed_set(self):
        minimal = {
            "init": parse_elf(build_application_elf()),
            "shell": parse_elf(build_application_elf()),
            "posix_conformance": parse_elf(build_application_elf()),
        }
        seed = generate_userland_seed.build_userland_seed(minimal)
        files = seed_files(seed)
        self.assertEqual(
            {"/sbin/init", "/bin/sh", "/sbin/conftest", "/etc/motd"},
            set(files),
        )

    def test_dlfcn_minimal_seed_set_with_shared_libs(self):
        minimal = {
            "init": parse_elf(build_application_elf()),
            "shell": parse_elf(build_application_elf()),
            "dlfcn": parse_elf(build_application_elf()),
        }
        fake_so = bytearray(64)
        fake_so[0:7] = b"\x7fELF\x02\x01\x01"
        fake_so[16:20] = b"\x03\x00\xf3\x00"  # ET_DYN, EM_RISCV
        seed = generate_userland_seed.build_userland_seed(
            minimal, shared_libs={"/lib/libdemo.so": bytes(fake_so)}
        )
        files = seed_files(seed)
        self.assertEqual(
            {"/sbin/init", "/bin/sh", "/sbin/dltest", "/lib/libdemo.so", "/etc/motd"},
            set(files),
        )

    def test_math_minimal_seed_set(self):
        minimal = {
            "init": parse_elf(build_application_elf()),
            "shell": parse_elf(build_application_elf()),
            "math": parse_elf(build_application_elf()),
        }
        seed = generate_userland_seed.build_userland_seed(minimal)
        files = seed_files(seed)
        self.assertEqual(
            {"/sbin/init", "/bin/sh", "/sbin/mathtest", "/etc/motd"},
            set(files),
        )

    def test_rt_signals_minimal_seed_set(self):
        minimal = {
            "init": parse_elf(build_application_elf()),
            "shell": parse_elf(build_application_elf()),
            "rt_signals": parse_elf(build_application_elf()),
        }
        seed = generate_userland_seed.build_userland_seed(minimal)
        files = seed_files(seed)
        self.assertEqual(
            {"/sbin/init", "/bin/sh", "/sbin/rttest", "/etc/motd"},
            set(files),
        )

    def test_aio_minimal_seed_set(self):
        minimal = {
            "init": parse_elf(build_application_elf()),
            "shell": parse_elf(build_application_elf()),
            "aio": parse_elf(build_application_elf()),
        }
        seed = generate_userland_seed.build_userland_seed(minimal)
        files = seed_files(seed)
        self.assertEqual(
            {"/sbin/init", "/bin/sh", "/sbin/aiotest", "/etc/motd"},
            set(files),
        )

    def test_posix_libc_minimal_seed_set(self):
        minimal = {
            "init": parse_elf(build_application_elf()),
            "shell": parse_elf(build_application_elf()),
            "posix_libc_probe": parse_elf(build_application_elf()),
            "posix_sysdb_probe": parse_elf(build_application_elf()),
        }
        seed = generate_userland_seed.build_userland_seed(minimal)
        files = seed_files(seed)
        self.assertEqual(
            {"/sbin/init", "/bin/sh", "/sbin/posixtest", "/sbin/sysdbtest", "/etc/motd"},
            set(files),
        )

    def test_full_os_seed_set_uses_mfs_motd_and_compact_base(self):
        minimal = {
            "init": parse_elf(build_application_elf()),
            "shell": parse_elf(build_application_elf()),
            "ps": parse_elf(build_application_elf()),
        }
        seed = generate_userland_seed.build_userland_seed(minimal, full_os=True)
        files = seed_files(seed)
        self.assertEqual({"/sbin/init", "/bin/sh", "/bin/ps", "/etc/motd"}, set(files))
        self.assertEqual((0o100444, b"micros mfs\n"), files["/etc/motd"])


if __name__ == "__main__":
    unittest.main()

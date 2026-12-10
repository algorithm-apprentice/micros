from dataclasses import replace
import json
from pathlib import Path
import struct
import tempfile
import unittest

from tests.host.test_generate_bootstrap_fixture import bootstrap_image
from tests.host.test_generate_vm_handoff_fixture import vm_image
from tools import generate_init_shell_fixture
from tools import generate_mfs_root_image
from tools import generate_ramfs_seed
from tools.user_elf_format import ElfFormatError, ElfSymbol, USER_BASE


def _with_writable_objects(image, names):
    objects = tuple(
        ElfSymbol(name, 0, 1, 4, USER_BASE + 0x2200 + index * 256, 128)
        for index, name in enumerate(names)
    )
    return replace(image, symbols=image.symbols + objects)


class StageCFullOsGeneratorsTest(unittest.TestCase):
    def _full_os_images(self):
        return {
            "launcher": bootstrap_image(),
            "vm": _with_writable_objects(vm_image(), ("service_context",)),
            "pm": _with_writable_objects(bootstrap_image(), ("service_context",)),
            "tty": _with_writable_objects(bootstrap_image(), ("tty_service", "tty_uart")),
            "blk": bootstrap_image(),
            "vfs": _with_writable_objects(bootstrap_image(), ("vfs_state",)),
            "mfs": _with_writable_objects(bootstrap_image(), ("service_state",)),
            "net": bootstrap_image(),
        }

    def test_renders_eight_service_full_os_topology(self):
        output = generate_init_shell_fixture.render_fixture(self._full_os_images())
        self.assertIn(".entry_count = 8,", output)
        self.assertIn(".service_id = 7,", output)
        self.assertIn('.service_name = "mfs",', output)
        self.assertIn(".service_id = 8,", output)
        self.assertIn(".image_id = 108,", output)
        self.assertIn(".process_slot = 7,", output)
        self.assertIn('.service_name = "net",', output)
        self.assertIn(".prerequisites = UINT64_C(32),", output)
        self.assertIn(".prerequisites = UINT64_C(64),", output)

    def test_rejects_mixed_ramfs_and_mfs_topology(self):
        images = self._full_os_images()
        images["ramfs"] = bootstrap_image()
        with self.assertRaises(ElfFormatError):
            generate_init_shell_fixture.render_fixture(images)

    def _minimal_seed(self):
        manifest = {
            "version": 1,
            "entries": [
                {"path": "/", "type": "directory", "mode": "0755"},
                {"path": "/etc", "type": "directory", "mode": "0755"},
            ],
        }
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest_path = root / "manifest.json"
            manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
            return generate_ramfs_seed.build_seed(manifest_path, root)

    def test_mfs_root_image_supports_extra_large_files_and_disk_blocks(self):
        seed = self._minimal_seed()
        large_blob = bytes([0x5a]) * (180 * 1024)
        disk = generate_mfs_root_image.build_image(
            seed,
            extra_entries=(
                ("/persist", 0o40755, b"", True),
                ("/etc/resolv.conf", 0o100644, b"nameserver 10.0.2.3\n", False),
                ("/sbin/largebin", 0o100755, large_blob, False),
            ),
            disk_blocks=1024,
        )
        self.assertEqual(1024 * 4096, len(disk))
        magic, version, block_size, total_blocks, inode_count = struct.unpack_from("<5I", disk, 0)
        self.assertEqual((0x3153464D, 1, 4096, 1024, 128), (magic, version, block_size, total_blocks, inode_count))
        stored_checksum = struct.unpack_from("<Q", disk, 4096 - 8)[0]
        self.assertEqual(generate_mfs_root_image.checksum(disk[:4096 - 8]), stored_checksum)

    def test_mfs_root_image_rejects_duplicate_path_and_bad_disk_blocks(self):
        seed = self._minimal_seed()
        with self.assertRaises(ValueError):
            generate_mfs_root_image.build_image(
                seed,
                extra_entries=(
                    ("/etc/a", 0o100644, b"1", False),
                    ("/etc/a", 0o100644, b"2", False),
                ),
            )
        with self.assertRaises(ValueError):
            generate_mfs_root_image.build_image(seed, disk_blocks=8)
        with self.assertRaises(ValueError):
            generate_mfs_root_image.build_image(
                seed,
                extra_entries=(("/etc/bad\0name", 0o100644, b"x", False),),
            )
        with self.assertRaises(ValueError):
            generate_mfs_root_image.build_image(
                seed,
                extra_entries=(("/etc/trailing/", 0o100644, b"x", False),),
            )
        with self.assertRaises(ValueError):
            generate_mfs_root_image.build_image(
                seed,
                extra_entries=(
                    ("/sbin/huge", 0o100755, bytes(1033 * 4096), False),
                ),
                disk_blocks=2048,
            )


if __name__ == "__main__":
    unittest.main()

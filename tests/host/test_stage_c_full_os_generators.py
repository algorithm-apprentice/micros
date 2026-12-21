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
            "ds": bootstrap_image(),
            "sched": bootstrap_image(),
            "rs": bootstrap_image(),
        }

    def test_renders_eleven_service_full_os_topology(self):
        output = generate_init_shell_fixture.render_fixture(self._full_os_images())
        self.assertIn(".entry_count = 11,", output)
        self.assertIn(".service_id = 7,", output)
        self.assertIn('.service_name = "mfs",', output)
        self.assertIn(".service_id = 8,", output)
        self.assertIn(".image_id = 108,", output)
        self.assertIn(".process_slot = 7,", output)
        self.assertIn('.service_name = "net",', output)
        self.assertIn(".service_id = 9,", output)
        self.assertIn('.service_name = "ds",', output)
        self.assertIn(".service_id = 10,", output)
        self.assertIn('.service_name = "sched",', output)
        self.assertIn(".service_id = 11,", output)
        self.assertIn('.service_name = "rs",', output)
        self.assertIn(".prerequisites = UINT64_C(32),", output)
        self.assertIn(".prerequisites = UINT64_C(64),", output)
        self.assertIn(".prerequisites = UINT64_C(128),", output)
        self.assertIn(".prerequisites = UINT64_C(256),", output)
        self.assertIn(".prerequisites = UINT64_C(768),", output)
        # VFS needs multi-page stack headroom for PIE spawn + async MFS drain chains.
        self.assertIn(".stack_page_count = 4,", output)
        self.assertIn(".stack_page_count = 2,", output)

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
        self.assertEqual((0x3153464D, 2, 4096, 1024, 1024), (magic, version, block_size, total_blocks, inode_count))
        stored_checksum = struct.unpack_from("<Q", disk, 4096 - 8)[0]
        self.assertEqual(generate_mfs_root_image.checksum(disk[:4096 - 8]), stored_checksum)

    def test_mfs_root_image_supports_double_indirect_and_add_tree_over_128_inodes(self):
        seed = self._minimal_seed()
        # 1033 blocks = 8 direct + 1024 single-indirect + 1 double-indirect block.
        disk = generate_mfs_root_image.build_image(
            seed,
            extra_entries=(
                ("/sbin/huge", 0o100755, bytes(1033 * 4096), False),
            ),
            disk_blocks=1200,
        )
        inode_table = 3 * 4096
        # ino 1=/, 2=/etc, 3=/sbin, 4=/sbin/huge
        huge_inode = generate_mfs_root_image.INODE.unpack_from(
            disk, inode_table + 4 * generate_mfs_root_image.INODE.size
        )
        self.assertEqual(1033 * 4096, huge_inode[6])
        self.assertNotEqual(0, huge_inode[18])  # indirect
        self.assertNotEqual(0, huge_inode[19])  # dindirect

        # Test --add-tree with > 128 files (verifying 1024-inode capacity).
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "hdrs"
            (root / "sys").mkdir(parents=True)
            for i in range(140):
                (root / f"h{i:03d}.h").write_text(f"#define H{i} {i}\n", encoding="ascii")
            (root / "sys" / "types.h").write_text("typedef int my_t;\n", encoding="ascii")

            class _Args:
                add_dir = []
                add_elf = []
                add_text = []
                add_file = []
                add_tree = [f"/usr/include={root}"]

            entries = generate_mfs_root_image._parse_extra_entries(_Args())
            tree_disk = generate_mfs_root_image.build_image(
                seed, extra_entries=entries, disk_blocks=512
            )
            self.assertEqual(512 * 4096, len(tree_disk))
            stored_checksum = struct.unpack_from("<Q", tree_disk, 4096 - 8)[0]
            self.assertEqual(generate_mfs_root_image.checksum(tree_disk[:4096 - 8]), stored_checksum)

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
            generate_mfs_root_image.build_image(seed, disk_blocks=63)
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
                    ("/sbin/too_big_for_disk", 0o100755, bytes(200 * 4096), False),
                ),
                disk_blocks=128,
            )

    def test_mfs_root_image_supports_hardlinks_and_multiblock_directories(self):
        seed = self._minimal_seed()
        link_names = tuple(f"/bin/cmd{i:03d}" for i in range(95))
        hardlinks = tuple((link, "/bin/suite") for link in link_names)
        disk = generate_mfs_root_image.build_image(
            seed,
            extra_entries=(("/bin/suite", 0o100755, b"\x7fELF" + b"\0" * 60, False),),
            extra_hardlinks=hardlinks,
            disk_blocks=512,
        )
        # Verify superblock checksum and inode count stays tiny (only 4 inodes: /, /etc, /bin, /bin/suite).
        stored_checksum = struct.unpack_from("<Q", disk, 4096 - 8)[0]
        self.assertEqual(generate_mfs_root_image.checksum(disk[:4096 - 8]), stored_checksum)
        # Find /bin (inode 3) and /bin/suite (inode 4) in inode table (block 3).
        inode_table = 3 * 4096
        bin_inode = generate_mfs_root_image.INODE.unpack_from(
            disk, inode_table + 3 * generate_mfs_root_image.INODE.size
        )
        suite_inode = generate_mfs_root_image.INODE.unpack_from(
            disk, inode_table + 4 * generate_mfs_root_image.INODE.size
        )
        # /bin has '.', '..', 'suite', plus 95 hardlinks = 98 entries -> 2 directory blocks (8192 bytes).
        self.assertEqual(8192, bin_inode[6])
        self.assertNotEqual(0, bin_inode[10])  # direct[0]
        self.assertNotEqual(0, bin_inode[11])  # direct[1]
        self.assertEqual(0, bin_inode[12])     # direct[2]
        # /bin/suite inode has nlink == 1 + 95 == 96.
        self.assertEqual(96, suite_inode[4])
        # Verify all 95 hardlinks + 'suite' point to inode 4 across both directory blocks.
        seen = {}
        for blk in (bin_inode[10], bin_inode[11]):
            for slot in range(64):
                ino, nlen, dtype, raw_name = generate_mfs_root_image.DIRENT.unpack_from(
                    disk, blk * 4096 + slot * 64
                )
                if ino != 0:
                    seen[raw_name[:nlen].decode("ascii")] = (ino, dtype)
        self.assertEqual(98, len(seen))
        self.assertEqual((4, 1), seen["suite"])
        for i in range(95):
            self.assertEqual((4, 1), seen[f"cmd{i:03d}"])

    def test_mfs_root_image_rejects_invalid_hardlinks(self):
        seed = self._minimal_seed()
        # Missing target
        with self.assertRaises(ValueError):
            generate_mfs_root_image.build_image(
                seed,
                extra_hardlinks=(("/bin/a", "/bin/missing"),),
            )
        # Hardlink to directory is forbidden
        with self.assertRaises(ValueError):
            generate_mfs_root_image.build_image(
                seed,
                extra_hardlinks=(("/bin/etc_link", "/etc"),),
            )
        # Duplicate hardlink path
        with self.assertRaises(ValueError):
            generate_mfs_root_image.build_image(
                seed,
                extra_entries=(("/bin/suite", 0o100755, b"x", False),),
                extra_hardlinks=(("/bin/a", "/bin/suite"), ("/bin/a", "/bin/suite")),
            )
        # Hardlink colliding with existing regular file
        with self.assertRaises(ValueError):
            generate_mfs_root_image.build_image(
                seed,
                extra_entries=(("/bin/suite", 0o100755, b"x", False),),
                extra_hardlinks=(("/bin/suite", "/bin/suite"),),
            )
        # Invalid hardlink path
        with self.assertRaises(ValueError):
            generate_mfs_root_image.build_image(
                seed,
                extra_entries=(("/bin/suite", 0o100755, b"x", False),),
                extra_hardlinks=(("/bin/bad/", "/bin/suite"),),
            )
        # Hardlink whose parent component is an earlier hardlink
        with self.assertRaises(ValueError):
            generate_mfs_root_image.build_image(
                seed,
                extra_entries=(("/bin/suite", 0o100755, b"x", False),),
                extra_hardlinks=(("/bin/a", "/bin/suite"), ("/bin/a/sub", "/bin/suite")),
            )

    def test_parse_extra_hardlinks_cli_helpers(self):
        class _Args:
            add_hardlink = ["/bin/ls=/bin/putils"]
            add_hardlinks = ["/bin/dutils=/bin/make,/bin/vi,/bin/ex"]

        parsed = generate_mfs_root_image._parse_extra_hardlinks(_Args())
        self.assertEqual(
            [
                ("/bin/ls", "/bin/putils"),
                ("/bin/make", "/bin/dutils"),
                ("/bin/vi", "/bin/dutils"),
                ("/bin/ex", "/bin/dutils"),
            ],
            parsed,
        )
        _Args.add_hardlinks = ["/bin/dutils=/bin/make,"]
        with self.assertRaises(ValueError):
            generate_mfs_root_image._parse_extra_hardlinks(_Args())
        _Args.add_hardlinks = ["/bin/dutils=/bin/make;--add-elf"]
        with self.assertRaises(ValueError):
            generate_mfs_root_image._parse_extra_hardlinks(_Args())

    def test_set_mode_overrides_preserve_file_type_and_validate_inputs(self):
        seed = self._minimal_seed()
        disk = generate_mfs_root_image.build_image(
            seed,
            extra_entries=(
                ("/tmp", 0o40755, b"", True),
                ("/etc/shadow", 0o100644, b"root:!:::::::\n", False),
                ("/bin/autils", 0o100755, b"elf", False),
            ),
            mode_overrides=(
                ("/tmp", 0o1777),
                ("/etc/shadow", 0o600),
                ("/bin/autils", 0o4755),
            ),
            disk_blocks=128,
        )
        inode_table = generate_mfs_root_image.INODE_TABLE * 4096
        # inodes: 1=/, 2=/etc, 3=/tmp, 4=/etc/shadow, 5=/bin, 6=/bin/autils
        tmp_mode = generate_mfs_root_image.INODE.unpack_from(
            disk, inode_table + 3 * generate_mfs_root_image.INODE.size
        )[0]
        shadow_mode = generate_mfs_root_image.INODE.unpack_from(
            disk, inode_table + 4 * generate_mfs_root_image.INODE.size
        )[0]
        autils_mode = generate_mfs_root_image.INODE.unpack_from(
            disk, inode_table + 6 * generate_mfs_root_image.INODE.size
        )[0]
        self.assertEqual(0o41777, tmp_mode)
        self.assertEqual(0o100600, shadow_mode)
        self.assertEqual(0o104755, autils_mode)

        with self.assertRaises(ValueError):
            generate_mfs_root_image.build_image(
                seed, mode_overrides=(("/missing", 0o600),), disk_blocks=128
            )
        with self.assertRaisesRegex(ValueError, "hardlink"):
            generate_mfs_root_image.build_image(
                seed,
                extra_entries=(("/bin/autils", 0o100755, b"elf", False),),
                extra_hardlinks=(("/bin/su", "/bin/autils"),),
                mode_overrides=(("/bin/su", 0o4755),),
                disk_blocks=128,
            )
        with self.assertRaises(ValueError):
            generate_mfs_root_image.build_image(
                seed,
                extra_entries=(("/bin/autils", 0o100755, b"elf", False),),
                mode_overrides=(("/bin/autils", True),),
                disk_blocks=128,
            )

        class _ModeArgs:
            set_mode = ["/etc/shadow=0600", "/bin/autils=4755"]

        self.assertEqual(
            [("/etc/shadow", 0o600), ("/bin/autils", 0o4755)],
            generate_mfs_root_image._parse_mode_overrides(_ModeArgs()),
        )
        _ModeArgs.set_mode = ["/etc/shadow=0888"]
        with self.assertRaises(ValueError):
            generate_mfs_root_image._parse_mode_overrides(_ModeArgs())


if __name__ == "__main__":
    unittest.main()

from contextlib import redirect_stderr, redirect_stdout
import io
from pathlib import Path
import tempfile
import unittest
from unittest import mock

from tools import check_no_libcalls


class ParseForbiddenLibcallsTest(unittest.TestCase):
    def test_detects_call_and_call_plt_memory_libcalls(self):
        sample = """
0000000000000000 <my_func>:
   0: 00000097      auipc ra, 0x0
                    0000000000000000:  R_RISCV_CALL_PLT\tmemcpy
   8: 00000097      auipc ra, 0x0
                    0000000000000008:  R_RISCV_CALL\tmemset
  10: 00000097      auipc ra, 0x0
                    0000000000000010:  R_RISCV_CALL_PLT\tmicros_runtime_memcpy
  18: 00000097      auipc ra, 0x0
                    0000000000000018:  R_RISCV_CALL_PLT\tmemmove
0000000000000040 <.LBB0_1>:
  40: 00000097      auipc ra, 0x0
                    0000000000000040:  R_RISCV_CALL_PLT\tmemcmp
"""
        hits = check_no_libcalls.parse_forbidden_libcalls(sample)
        self.assertEqual(
            hits,
            [
                ("my_func", "memcpy"),
                ("my_func", "memset"),
                ("my_func", "memmove"),
                ("my_func", "memcmp"),
            ],
        )

    def test_ignores_clean_runtime_and_regular_calls(self):
        sample = """
0000000000000000 <clean_func>:
   0: 00000097      auipc ra, 0x0
                    0000000000000000:  R_RISCV_CALL_PLT\tmicros_runtime_memcpy
   8: 00000097      auipc ra, 0x0
                    0000000000000008:  R_RISCV_CALL_PLT\tmicros_runtime_memset
  10: 00000097      auipc ra, 0x0
                    0000000000000010:  R_RISCV_CALL_PLT\tnet_copy
"""
        self.assertEqual(check_no_libcalls.parse_forbidden_libcalls(sample), [])


class CollectTargetObjectsTest(unittest.TestCase):
    def test_collects_live_kernel_and_service_objects_and_skips_stale(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            build = Path(tmp) / "build"
            (root / "kernel" / "trap").mkdir(parents=True)
            (root / "servers" / "vfs").mkdir(parents=True)
            (root / "servers" / "vm").mkdir(parents=True)
            (root / "lib" / "virtio").mkdir(parents=True)
            (root / "lib" / "pcie").mkdir(parents=True)
            (root / "lib" / "nvme").mkdir(parents=True)
            (root / "lib" / "ahci").mkdir(parents=True)
            (root / "lib" / "spi").mkdir(parents=True)
            (root / "lib" / "net_hw").mkdir(parents=True)
            (root / "lib" / "xhci").mkdir(parents=True)
            (root / "lib" / "fb").mkdir(parents=True)
            (root / "lib" / "fs").mkdir(parents=True)
            (root / "lib" / "p9").mkdir(parents=True)
            (root / "user" / "drivers").mkdir(parents=True)
            (root / "kernel" / "trap" / "trap.c").write_text("", encoding="ascii")
            (root / "servers" / "vfs" / "vfs_core.c").write_text("", encoding="ascii")
            (root / "servers" / "vm" / "vm_core.c").write_text("", encoding="ascii")
            (root / "lib" / "virtio" / "virtio_blk.c").write_text("", encoding="ascii")
            (root / "lib" / "virtio" / "virtio_rng.c").write_text("", encoding="ascii")
            (root / "lib" / "virtio" / "virtio_input.c").write_text("", encoding="ascii")
            (root / "lib" / "virtio" / "virtio_9p.c").write_text("", encoding="ascii")
            (root / "lib" / "pcie" / "pcie.c").write_text("", encoding="ascii")
            (root / "lib" / "nvme" / "nvme.c").write_text("", encoding="ascii")
            (root / "lib" / "ahci" / "ahci.c").write_text("", encoding="ascii")
            (root / "lib" / "spi" / "sd_spi.c").write_text("", encoding="ascii")
            (root / "lib" / "net_hw" / "cadence_gem.c").write_text("", encoding="ascii")
            (root / "lib" / "xhci" / "xhci.c").write_text("", encoding="ascii")
            (root / "lib" / "fb" / "bochs_fb.c").write_text("", encoding="ascii")
            (root / "lib" / "fs" / "iso9660.c").write_text("", encoding="ascii")
            (root / "lib" / "fs" / "memfs.c").write_text("", encoding="ascii")
            (root / "lib" / "fs" / "ext2_fs.c").write_text("", encoding="ascii")
            (root / "lib" / "fs" / "vfat_fs.c").write_text("", encoding="ascii")
            (root / "lib" / "fs" / "p9_fs.c").write_text("", encoding="ascii")
            (root / "lib" / "p9" / "p9_wire.c").write_text("", encoding="ascii")
            (root / "user" / "drivers" / "virtio_rngd.c").write_text("", encoding="ascii")
            (root / "user" / "drivers" / "xhcid.c").write_text("", encoding="ascii")

            k_obj = build / "CMakeFiles" / "micros.dir" / "kernel" / "trap" / "trap.c.obj"
            s_obj = build / "CMakeFiles" / "micros_vfs_service.dir" / "servers" / "vfs" / "vfs_core.c.obj"
            vm_obj = build / "CMakeFiles" / "micros_vm_server.dir" / "servers" / "vm" / "vm_core.c.obj"
            v_obj = build / "CMakeFiles" / "micros_blk_service.dir" / "lib" / "virtio" / "virtio_blk.c.obj"
            pcie_obj = build / "CMakeFiles" / "micros_blk_service.dir" / "lib" / "pcie" / "pcie.c.obj"
            nvme_obj = build / "CMakeFiles" / "micros_blk_service.dir" / "lib" / "nvme" / "nvme.c.obj"
            ahci_obj = build / "CMakeFiles" / "micros_blk_service.dir" / "lib" / "ahci" / "ahci.c.obj"
            spi_obj = build / "CMakeFiles" / "micros_blk_service.dir" / "lib" / "spi" / "sd_spi.c.obj"
            gem_obj = build / "CMakeFiles" / "micros_net_service.dir" / "lib" / "net_hw" / "cadence_gem.c.obj"
            rng_lib_obj = build / "CMakeFiles" / "micros_virtio_rngd.dir" / "lib" / "virtio" / "virtio_rng.c.obj"
            rng_hosted_obj = build / "CMakeFiles" / "micros_virtio_rngd.dir" / "user" / "drivers" / "virtio_rngd.c.obj"
            xhci_lib_obj = build / "CMakeFiles" / "micros_xhcid.dir" / "lib" / "xhci" / "xhci.c.obj"
            xhci_hosted_obj = build / "CMakeFiles" / "micros_xhcid.dir" / "user" / "drivers" / "xhcid.c.obj"
            fb_lib_obj = build / "CMakeFiles" / "micros_fbd.dir" / "lib" / "fb" / "bochs_fb.c.obj"
            in_lib_obj = build / "CMakeFiles" / "micros_inputd.dir" / "lib" / "virtio" / "virtio_input.c.obj"
            iso_lib_obj = build / "CMakeFiles" / "micros_iso9660d.dir" / "lib" / "fs" / "iso9660.c.obj"
            mem_lib_obj = build / "CMakeFiles" / "micros_memfsd.dir" / "lib" / "fs" / "memfs.c.obj"
            e2_lib_obj = build / "CMakeFiles" / "micros_ext2fsd.dir" / "lib" / "fs" / "ext2_fs.c.obj"
            vfat_lib_obj = build / "CMakeFiles" / "micros_vfatd.dir" / "lib" / "fs" / "vfat_fs.c.obj"
            p9_fs_obj = build / "CMakeFiles" / "micros_p9fsd.dir" / "lib" / "fs" / "p9_fs.c.obj"
            p9_wire_obj = build / "CMakeFiles" / "micros_p9fsd.dir" / "lib" / "p9" / "p9_wire.c.obj"
            p9_v9p_obj = build / "CMakeFiles" / "micros_p9fsd.dir" / "lib" / "virtio" / "virtio_9p.c.obj"
            stale_obj = build / "CMakeFiles" / "micros_vfs_service.dir" / "servers" / "vfs" / "deleted.c.obj"
            app_obj = build / "CMakeFiles" / "micros_posix_net_utils.dir" / "user" / "posix_net_utils" / "u.c.obj"
            for path in (
                k_obj,
                s_obj,
                vm_obj,
                v_obj,
                pcie_obj,
                nvme_obj,
                ahci_obj,
                spi_obj,
                gem_obj,
                rng_lib_obj,
                rng_hosted_obj,
                xhci_lib_obj,
                xhci_hosted_obj,
                fb_lib_obj,
                in_lib_obj,
                iso_lib_obj,
                mem_lib_obj,
                e2_lib_obj,
                vfat_lib_obj,
                p9_fs_obj,
                p9_wire_obj,
                p9_v9p_obj,
                stale_obj,
                app_obj,
            ):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"")

            found = check_no_libcalls.collect_target_objects(build, root)
            self.assertEqual(
                found,
                [
                    k_obj,
                    v_obj,
                    pcie_obj,
                    nvme_obj,
                    ahci_obj,
                    spi_obj,
                    gem_obj,
                    s_obj,
                    vm_obj,
                    rng_lib_obj,
                    xhci_lib_obj,
                    fb_lib_obj,
                    in_lib_obj,
                    iso_lib_obj,
                    mem_lib_obj,
                    e2_lib_obj,
                    vfat_lib_obj,
                    p9_fs_obj,
                    p9_wire_obj,
                    p9_v9p_obj,
                ],
            )


class MainFailClosedTest(unittest.TestCase):
    def test_fails_closed_when_fewer_than_min_objects_found(self):
        with tempfile.TemporaryDirectory() as tmp:
            err = io.StringIO()
            with redirect_stderr(err):
                rc = check_no_libcalls.main(
                    ["--objdump", "llvm-objdump", "--build-dir", tmp, "--min-objects", "1"]
                )
            self.assertEqual(rc, 1)
            self.assertIn("expected at least 1", err.getvalue())

    def test_fails_closed_on_missing_objdump_and_violations(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "repo"
            build = Path(tmp) / "build"
            (root / "kernel").mkdir(parents=True)
            (root / "kernel" / "a.c").write_text("", encoding="ascii")
            obj = build / "CMakeFiles" / "micros.dir" / "kernel" / "a.c.obj"
            obj.parent.mkdir(parents=True)
            obj.write_bytes(b"")

            err = io.StringIO()
            with redirect_stderr(err):
                rc = check_no_libcalls.main(
                    [
                        "--objdump",
                        str(Path(tmp) / "nonexistent-objdump"),
                        "--build-dir",
                        str(build),
                        "--repo-root",
                        str(root),
                    ]
                )
            self.assertEqual(rc, 1)
            self.assertIn("error:", err.getvalue())

            err2 = io.StringIO()
            out2 = io.StringIO()
            with (
                mock.patch.object(
                    check_no_libcalls,
                    "inspect_object",
                    return_value=[("bad_fn", "memcpy")],
                ),
                redirect_stdout(out2),
                redirect_stderr(err2),
            ):
                rc2 = check_no_libcalls.main(
                    [
                        "--objdump",
                        "llvm-objdump",
                        "--build-dir",
                        str(build),
                        "--repo-root",
                        str(root),
                    ]
                )
            self.assertEqual(rc2, 1)
            self.assertIn("bad_fn -> memcpy", err2.getvalue())


if __name__ == "__main__":
    unittest.main()

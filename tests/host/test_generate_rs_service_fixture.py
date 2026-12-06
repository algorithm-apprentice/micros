from dataclasses import replace
import unittest

from tests.host.test_generate_bootstrap_fixture import bootstrap_image
from tests.host.test_generate_ramfs_service_fixture import image_with_page_count
from tests.host.test_generate_vm_handoff_fixture import vm_image
from tools import check_user_elf
from tools import generate_rs_service_fixture


def controller_image():
    image = bootstrap_image()
    report = check_user_elf.ElfSymbol(
        name="micros_rs_service_test_report",
        binding=check_user_elf.SYMBOL_BIND_GLOBAL,
        symbol_type=0,
        section_index=1,
        value=check_user_elf.USER_BASE + 60,
        size=8,
    )
    return replace(image, symbols=image.symbols + (report,))


class RsServiceFixtureGeneratorTest(unittest.TestCase):
    def _images(self, **overrides):
        images = {
            "launcher": bootstrap_image(),
            "vm": vm_image(),
            "controller": controller_image(),
            "ds": bootstrap_image(),
            "sched": bootstrap_image(),
            "dependency": bootstrap_image(),
            "rs": bootstrap_image(),
        }
        images.update(overrides)
        return images

    def test_renders_seven_service_topology_and_rs_budget(self):
        output = generate_rs_service_fixture.render_fixture(self._images())

        self.assertIn("micros_rs_service_test_images", output)
        self.assertIn(".entry_count = MICROS_RS_TEST_SERVICE_COUNT", output)
        self.assertIn(".profile_id = MICROS_PRIVILEGE_PROFILE_DS", output)
        self.assertIn(".profile_id = MICROS_PRIVILEGE_PROFILE_SCHED", output)
        self.assertIn(".profile_id = MICROS_PRIVILEGE_PROFILE_RS", output)
        self.assertIn("micros_rs_service_test_report_address", output)

    def test_renders_embedded_worker_bytes(self):
        output = generate_rs_service_fixture.render_embedded_worker(b"\x7fELF")

        self.assertIn("micros_rs_test_worker_elf[]", output)
        self.assertIn("0x7f, 0x45, 0x4c, 0x46,", output)
        self.assertIn("micros_rs_test_worker_elf_size = 4;", output)

    def test_rejects_missing_report_symbol(self):
        with self.assertRaises(check_user_elf.ElfFormatError):
            generate_rs_service_fixture.render_fixture(
                self._images(controller=bootstrap_image())
            )

    def test_rejects_rs_over_resident_budget(self):
        with self.assertRaises(check_user_elf.ElfFormatError):
            generate_rs_service_fixture.render_fixture(
                self._images(rs=image_with_page_count(bootstrap_image(), 48))
            )


if __name__ == "__main__":
    unittest.main()

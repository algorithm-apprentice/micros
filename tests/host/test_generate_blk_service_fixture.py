from dataclasses import replace
import unittest

from tests.host.test_generate_bootstrap_fixture import bootstrap_image
from tests.host.test_generate_ramfs_service_fixture import image_with_page_count
from tests.host.test_generate_vm_handoff_fixture import vm_image
from tools import check_user_elf
from tools import generate_blk_service_fixture


def client_image():
    image = bootstrap_image()
    report = check_user_elf.ElfSymbol(
        name="micros_blk_service_test_report",
        binding=check_user_elf.SYMBOL_BIND_GLOBAL,
        symbol_type=0,
        section_index=1,
        value=check_user_elf.USER_BASE + 60,
        size=8,
    )
    return replace(image, symbols=image.symbols + (report,))


class BlkServiceFixtureGeneratorTest(unittest.TestCase):
    def _images(self, **overrides):
        images = {
            "launcher": bootstrap_image(),
            "vm": vm_image(),
            "client": client_image(),
            "ds": bootstrap_image(),
            "blk": bootstrap_image(),
        }
        images.update(overrides)
        return images

    def test_renders_five_service_topology_and_blk_budget(self):
        output = generate_blk_service_fixture.render_fixture(self._images())

        self.assertIn("micros_blk_service_test_images", output)
        self.assertIn(".entry_count = MICROS_BLK_TEST_SERVICE_COUNT", output)
        self.assertIn(".profile_id = MICROS_PRIVILEGE_PROFILE_DS", output)
        self.assertIn(".profile_id = MICROS_PRIVILEGE_PROFILE_BLK", output)
        self.assertIn("micros_blk_service_test_report_address", output)

    def test_rejects_missing_report_symbol(self):
        with self.assertRaises(check_user_elf.ElfFormatError):
            generate_blk_service_fixture.render_fixture(
                self._images(client=bootstrap_image())
            )

    def test_rejects_blk_over_resident_budget(self):
        with self.assertRaises(check_user_elf.ElfFormatError):
            generate_blk_service_fixture.render_fixture(
                self._images(blk=image_with_page_count(bootstrap_image(), 48))
            )


if __name__ == "__main__":
    unittest.main()

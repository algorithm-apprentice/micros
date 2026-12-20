import unittest

from tools import run_qemu_os_full as os_full


class RunQemuOsFullShardingTest(unittest.TestCase):
    def test_domain_slices_partition_both_boots_completely_and_without_overlap(self):
        for boot_number, slices in (
            (1, os_full.BOOT1_DOMAIN_SLICES),
            (2, os_full.BOOT2_DOMAIN_SLICES),
        ):
            steps = os_full._all_boot_steps(boot_number)
            cursor = 0
            seen_domains = set()
            for start, end, domain in slices:
                self.assertEqual(
                    start,
                    cursor,
                    f"boot {boot_number}: gap or overlap before ({start}, {end}, {domain})",
                )
                self.assertGreater(end, start, f"boot {boot_number}: empty slice")
                self.assertIn(domain, ("common", *os_full.SHARD_SUITES))
                seen_domains.add(domain)
                cursor = end
            self.assertEqual(
                cursor,
                len(steps),
                f"boot {boot_number}: slices cover {cursor} != {len(steps)} steps",
            )
            self.assertEqual(seen_domains, {"common", *os_full.SHARD_SUITES})

    def test_every_command_fits_within_tty_canonical_input_budget(self):
        for suite in os_full.SUITE_NAMES:
            for boot_number in (1, 2):
                commands = os_full.build_boot_commands(boot_number, suite)
                self.assertGreater(len(commands), 10)
                self.assertEqual(commands[0][0], "uname -s")
                self.assertEqual(commands[-2], os_full.PS_CHECK_STEP)
                self.assertEqual(commands[-1], ("exit", (os_full.PASS,)))
                for idx, (cmd, expected_lines) in enumerate(commands):
                    raw = (cmd + "\r").encode("ascii")
                    self.assertLessEqual(
                        len(cmd),
                        os_full.MAX_TTY_COMMAND_BYTES,
                        f"suite={suite} boot={boot_number} step={idx} ({len(cmd)} B): {cmd}",
                    )
                    self.assertLess(len(raw), 256)
                    self.assertIsInstance(expected_lines, tuple)
                    for expected in expected_lines:
                        self.assertIsInstance(expected, str)

    def test_etc_inventory_union_matches_full_suite(self):
        boot2_all = os_full._all_boot_steps(2)
        all_etc = set(boot2_all[os_full.BOOT2_ETC_STEP_INDEX][1])
        core_etc = set(os_full._BOOT2_ETC_CORE_STEP[1])
        net_etc = set(os_full._BOOT2_ETC_NET_STEP[1])
        self.assertEqual(core_etc | net_etc, all_etc)
        self.assertEqual(core_etc & net_etc, set())

    def test_shards_cover_all_unique_non_etc_steps_and_reject_unknown_suite(self):
        for boot_number in (1, 2):
            all_steps = os_full._all_boot_steps(boot_number)
            slices = os_full.BOOT1_DOMAIN_SLICES if boot_number == 1 else os_full.BOOT2_DOMAIN_SLICES
            by_suite = {
                suite: set(os_full.build_boot_commands(boot_number, suite))
                for suite in os_full.SHARD_SUITES
            }
            for start, end, domain in slices:
                if (
                    boot_number == 2
                    and start == os_full.BOOT2_ETC_STEP_INDEX
                    and end == os_full.BOOT2_ETC_STEP_INDEX + 1
                ):
                    continue
                if domain == "common":
                    for suite in os_full.SHARD_SUITES:
                        for step in all_steps[start:end]:
                            self.assertIn(step, by_suite[suite])
                else:
                    for step in all_steps[start:end]:
                        self.assertIn(step, by_suite[domain])
        with self.assertRaises(ValueError):
            os_full.build_boot_commands(1, "unknown")

    def test_every_suite_unmounts_run_before_exit_and_uses_sysroot_probes(self):
        for suite in os_full.SUITE_NAMES:
            for boot_number in (1, 2):
                cmds = [cmd for cmd, _ in os_full.build_boot_commands(boot_number, suite)]
                self.assertTrue(
                    any("umount /run" in cmd for cmd in cmds[:-2]),
                    f"suite={suite} boot={boot_number} must unmount /run before baseline check",
                )
        for suite in os_full.SHARD_SUITES:
            b1 = "\n".join(cmd for cmd, _ in os_full.build_boot_commands(1, suite))
            self.assertIn("/usr/libexec/osfull/", b1)
            self.assertNotIn("c17 ", b1)


if __name__ == "__main__":
    unittest.main()

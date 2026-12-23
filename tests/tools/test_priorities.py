############################################################################
# pnut-os/tests/tools/test_priorities.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""A background job runs below every program (RFC 0023): each program is
built with NuttX's default priority, 100, and libpnut's setting of a
background job's priority stays under it. The priorities a target sets for
NuttX's own threads are no lower either."""

import glob
import os
import re
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
DEFAULT = 100                   # SCHED_PRIORITY_DEFAULT, sys/types.h


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


class TestPriorities(unittest.TestCase):
    def test_programs_at_the_default(self):
        programs = 0
        for path in sorted(glob.glob(os.path.join(ROOT, "src", "**",
                                                  "Makefile"),
                                     recursive=True)):
            text = read(path)
            if not re.search(r"^PROGNAME\b", text, re.M):
                continue
            programs += 1
            with self.subTest(makefile=os.path.relpath(path, ROOT)):
                self.assertEqual(re.findall(r"^PRIORITY\s*=\s*(\S+)", text,
                                            re.M),
                                 ["SCHED_PRIORITY_DEFAULT"])
        self.assertGreater(programs, 10)

    def test_background_below_them(self):
        text = read(os.path.join(ROOT, "src", "lib", "Kconfig"))
        entry = re.search(r"^config PNUT_LIB_BACKGROUND_PRIORITY\n"
                          r"((?:\t.*\n)+)", text, re.M).group(1)
        low, high = map(int, re.search(r"range (\d+) (\d+)",
                                       entry).groups())
        default = int(re.search(r"default (\d+)", entry).group(1))
        self.assertGreater(low, 0)      # The idle task's
        self.assertLess(high, DEFAULT)
        self.assertTrue(low <= default <= high)

    def test_kernel_threads_above_it(self):
        found = 0
        for path in sorted(glob.glob(os.path.join(ROOT, "configs", "*",
                                                  "fragment.config"))):
            for name, value in re.findall(r"^CONFIG_(\w*PRIORITY)=(\d+)$",
                                          read(path), re.M):
                if name == "PNUT_LIB_BACKGROUND_PRIORITY":
                    continue
                found += 1
                with self.subTest(option=name):
                    self.assertGreaterEqual(int(value), DEFAULT)
        self.assertGreater(found, 0)


if __name__ == "__main__":
    unittest.main()

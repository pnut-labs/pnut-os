############################################################################
# pnut-os/tests/tools/test_screens.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""tools/screens.py's pbm: a kept image made a PBM (P4), as the build
makes the boot screen's picture for the device's /etc from
tests/screens/boot.png (tools/stage-etc.sh), the way the screens' tests
write theirs, which the boot program reads (src/boot)."""

import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
TOOL = os.path.join(ROOT, "tools", "screens.py")

sys.path.insert(0, os.path.join(ROOT, "tools"))
import screens  # noqa: E402


def pbm(png, out):
    return subprocess.run([sys.executable, TOOL, "pbm", png, out],
                          capture_output=True, text=True)


class TestPbm(unittest.TestCase):
    def test_round_trip(self):
        """A width short of a byte, a pixel in each corner: the PBM the
        PNG was made from, byte for byte"""
        w, h = 12, 3
        rows = [[0] * w for _ in range(h)]
        rows[0][0] = rows[0][w - 1] = rows[h - 1][0] = 1
        rows[h - 1][w - 1] = rows[1][8] = 1
        with tempfile.TemporaryDirectory() as tmp:
            drawn = os.path.join(tmp, "drawn.pbm")
            png = os.path.join(tmp, "kept.png")
            out = os.path.join(tmp, "out.pbm")
            screens.write_pbm(drawn, w, h, rows)
            screens.write_png(png, w, h, rows)
            r = pbm(png, out)
            self.assertEqual(r.returncode, 0, r.stderr)
            with open(out, "rb") as f:
                data = f.read()
            with open(drawn, "rb") as f:
                self.assertEqual(data, f.read())
        self.assertEqual(data, b"P4\n12 3\n" +
                         bytes([0x80, 0x10, 0x00, 0x80, 0x80, 0x10]))

    def test_boot_picture(self):
        """The kept boot.png: the screen's size, its PBM as long as the
        boot program reads for it (a header, 30 bytes a row)"""
        png = os.path.join(ROOT, "tests", "screens", "boot.png")
        with tempfile.TemporaryDirectory() as tmp:
            out = os.path.join(tmp, "boot.pbm")
            r = pbm(png, out)
            self.assertEqual(r.returncode, 0, r.stderr)
            with open(out, "rb") as f:
                data = f.read()
        self.assertTrue(data.startswith(b"P4\n240 320\n"))
        self.assertEqual(len(data), len(b"P4\n240 320\n") + 30 * 320)

    def test_not_a_png(self):
        with tempfile.TemporaryDirectory() as tmp:
            png = os.path.join(tmp, "x.png")
            out = os.path.join(tmp, "x.pbm")
            with open(png, "wb") as f:
                f.write(b"P4\n1 1\n\0")
            r = pbm(png, out)
            self.assertNotEqual(r.returncode, 0)
            self.assertFalse(os.path.exists(out))


if __name__ == "__main__":
    unittest.main()

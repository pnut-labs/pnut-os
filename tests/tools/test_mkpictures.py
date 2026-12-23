############################################################################
# pnut-os/tests/tools/test_mkpictures.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""tools/mkpictures.py: a set of pictures for a Board (RFC 0037), from a
drawing in text to the file the system UI reads (src/ui/pictures.c, whose
own test reads what this tool made of tests/unit/pictures)."""

import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
TOOL = os.path.join(ROOT, "tools", "mkpictures.py")

DRAWING = """; Made up
k a king
#o.#o
.....
..#..
.....
#####

p a pawn ; the letter o and rows of o alone are told apart
.....
.....
ooooo
.....
.....
"""

MANIFEST = """id = "org.example.games"
icon = "twofold"
templates = ["ui_template_board"]

[[pictures]]
name = "men"
file = "men.pic"
size = %d
letters = "%s"
"""


def tool(*args):
    return subprocess.run([sys.executable, TOOL, *args],
                          capture_output=True, text=True)


class TestMkpictures(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def path(self, name):
        return os.path.join(self.tmp.name, name)

    def draw(self, text):
        with open(self.path("men.txt"), "w", encoding="utf-8") as f:
            f.write(text)
        return tool(self.path("men.txt"), self.path("men.pic"))

    def data(self, name="men.pic"):
        with open(self.path(name), "rb") as f:
            return f.read()

    def test_file(self):
        """A picture of 5 px: 2 bytes a row, the last pixel in the second
        one's top bits; the entry the manifest wants"""
        r = self.draw(DRAWING)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout,
                         'file = "men.pic"\nsize = 5\nletters = "kp"\n')
        king = [0b10010010, 0b01000000, 0, 0, 0b00001000, 0, 0, 0,
                0b10101010, 0b10000000]
        pawn = [0, 0, 0, 0, 0b01010101, 0b01000000, 0, 0, 0, 0]
        self.assertEqual(self.data(),
                         b"PIC1" + bytes([5, 2, 0, 0] + king + pawn))

    def test_edge(self):
        """A pixel of paper round the shape, corners too, where it was
        clear; the picture two pixels wider"""
        r = self.draw("edge\nx\n...\n.#.\n..#\n")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("size = 5", r.stdout)
        rows = [".....", ".ooo.", ".o#oo", ".oo#o", "..ooo"]
        bits = {".": "00", "o": "01", "#": "10"}
        want = b"".join(
            int("".join(bits[c] for c in row).ljust(16, "0"), 2)
            .to_bytes(2, "big") for row in rows)
        self.assertEqual(self.data()[8:], want)

    def test_refused(self):
        """Each with its line or its letter: a row short, one missing, a
        letter twice, pictures of two sizes, a character of none, a row
        first, nothing at all, too large; no file is left"""
        square = "\n".join(["#" * 65] * 65)
        cases = [
            ("x\n##\n#\n", "x: not a square"),
            ("x\n###\n###\n", "x: not a square"),
            ("x\n##\n##\nx\n##\n##\n", "men.txt:4: x is drawn twice"),
            ("x\n##\n##\ny\n###\n###\n###\n", "different sizes"),
            ("x\n#-\n##\n", "men.txt:2: neither"),
            ("##\n##\n", "men.txt:1: a row before"),
            ("; only words\n", "no picture"),
            ("x\n" + square, "x: not a square"),
            ("edge\nx\n" + "\n".join(["#" * 63] * 63), "more than 64"),
        ]
        for text, want in cases:
            with self.subTest(want=want, text=text[:20]):
                r = self.draw(text)
                self.assertNotEqual(r.returncode, 0)
                self.assertIn(want, r.stderr)
                self.assertFalse(os.path.exists(self.path("men.pic")))

    def test_manifest(self):
        """A built-in app's sets, in a folder of its id; a manifest that
        does not say what is drawn is refused, naming both"""
        self.draw(DRAWING)
        want = self.data()
        for size, letters, good in ((5, "kp", True), (6, "kp", False),
                                    (5, "pk", False)):
            with open(self.path("manifest.toml"), "w",
                      encoding="utf-8") as f:
                f.write(MANIFEST % (size, letters))
            out = self.path(f"out-{size}-{letters}")
            r = tool("--manifest", self.path("manifest.toml"), out)
            if good:
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertEqual(
                    self.data(os.path.join(out, "org.example.games",
                                           "men.pic")), want)
            else:
                self.assertNotEqual(r.returncode, 0)
                self.assertIn("draws size 5 and letters 'kp'", r.stderr)
                self.assertFalse(os.path.exists(out))

    def test_no_pictures(self):
        """An app with none makes nothing"""
        with open(self.path("manifest.toml"), "w", encoding="utf-8") as f:
            f.write('id = "org.example.plain"\n')
        r = tool("--manifest", self.path("manifest.toml"), self.path("out"))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertFalse(os.path.exists(self.path("out")))


if __name__ == "__main__":
    unittest.main()

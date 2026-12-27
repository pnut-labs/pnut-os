############################################################################
# pnut-os/tests/tools/test_generator.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""tools/protoc-gen-pnut: keep_on_reset (options.proto), which says that a
reset leaves a secret as it is, reaches the code and the reference of a
secret, and is refused for a setting of another type. protoc runs the
generator on one made-up setting at a time, as tools/generate.sh does on
every interface."""

import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
PROTO = os.path.join(ROOT, "proto")
TOOL = os.path.join(ROOT, "tools", "protoc-gen-pnut")

# A setting of each type that is no secret: the field, and its options

OTHERS = {
    "boolean": ("bool", ""),
    "integer": ("int32", ""),
    "string": ("string", ""),
    "choice": ("string", 'choices: ["red", "green"] '),
}


class TestKeepOnReset(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = tmp.name

        # The generator reads its options through a module made from them

        subprocess.run(["protoc", "-I", PROTO, "--python_out", self.tmp,
                        os.path.join(PROTO, "pnut", "options.proto")],
                       check=True)
        self.write("pnut/__init__.py", "")

        # The generator under this Python, not the first on the PATH

        self.write("plugin", f'#!/bin/sh\nPYTHONPATH="{self.tmp}" '
                             f'exec "{sys.executable}" "{TOOL}" "$@"\n')
        os.chmod(os.path.join(self.tmp, "plugin"), 0o755)

    def write(self, name, text):
        with open(os.path.join(self.tmp, name), "w",
                  encoding="utf-8") as f:
            f.write(text)

    def read(self, name):
        with open(os.path.join(self.tmp, name), encoding="utf-8") as f:
            return f.read()

    def generate(self, kind, options):
        self.write("one.proto",
                   'syntax = "proto3";\n'
                   'package example;\n'
                   'import "pnut/options.proto";\n'
                   'message One {\n'
                   '  option (pnut.settings) = "example";\n'
                   f'  {kind} seal = 1 [(pnut.setting) = '
                   f'{{ {options}}}];\n'
                   '}\n')
        return subprocess.run(
            ["protoc", "-I", self.tmp, "-I", PROTO,
             "--plugin=protoc-gen-pnut=" + os.path.join(self.tmp, "plugin"),
             "--pnut_out", self.tmp, os.path.join(self.tmp, "one.proto")],
            capture_output=True, text=True)

    def test_a_secret_kept(self):
        r = self.generate("string", "secret: true keep_on_reset: true ")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn(".keep_on_reset = true,", self.read("one.settings.c"))
        self.assertIn("| `seal` | secret, kept on a reset |",
                      self.read("one.md"))

    def test_a_secret_like_any_other(self):
        r = self.generate("string", "secret: true ")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertNotIn("keep_on_reset", self.read("one.settings.c"))
        self.assertIn("| `seal` | secret |", self.read("one.md"))

    def test_refused_for_what_is_no_secret(self):
        for name, (kind, options) in OTHERS.items():
            with self.subTest(setting=name):
                r = self.generate(kind, options)
                self.assertEqual(r.returncode, 0, r.stderr)
                r = self.generate(kind, options + "keep_on_reset: true ")
                self.assertNotEqual(r.returncode, 0)
                self.assertIn("example.One.seal: keep_on_reset is a "
                              "secret's", r.stderr)


if __name__ == "__main__":
    unittest.main()

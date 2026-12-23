############################################################################
# pnut-os/tests/tools/test_app_manifest.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""tools/app-manifest: a built-in app's manifest, from TOML to the
encoded pnut.AppManifest, its notification channels with it (RFC 0020)
and its Boards' pictures (RFC 0037)."""

import importlib.machinery
import importlib.util
import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
GEN = os.environ.get("PNUT_GEN", os.path.join(ROOT, "build", "gen"))
DESCRIPTORS = os.path.join(GEN, "descriptors.pb")


class TestAppManifest(unittest.TestCase):
    def test_messages_channels(self):
        with tempfile.TemporaryDirectory() as out:
            subprocess.run([sys.executable,
                            os.path.join(ROOT, "tools", "app-manifest"),
                            DESCRIPTORS,
                            os.path.join(ROOT, "src", "apps", "messages",
                                         "manifest.toml"), out],
                           check=True,
                           env=dict(os.environ,
                                    PYTHONPATH=os.path.join(GEN, "py")))
            with open(os.path.join(out, "org.pnut.messages.manifest"),
                      "rb") as f:
                encoded = f.read()
        text = subprocess.run(
            ["protoc", f"--descriptor_set_in={DESCRIPTORS}",
             "--decode=pnut.AppManifest", "pnut/manifest.proto"],
            input=encoded, capture_output=True, check=True).stdout.decode()
        blocks = text.split("channels {")[1:]
        self.assertEqual(len(blocks), 3)
        want = [("new", "New messages"), ("failed", "Couldn't send"),
                ("full", "Storage full")]
        for block, (cid, name) in zip(blocks, want):
            self.assertIn(f'id: "{cid}"', block)
            # protoc's text format escapes an apostrophe
            self.assertIn('name: "%s"' % name.replace("'", "\\'"), block)
            self.assertIn("level: NOTIFICATION_LEVEL_NORMAL", block)

    def encode(self, toml):
        """The tool run on a manifest; its result, and the message as
        text if it made one"""
        with tempfile.TemporaryDirectory() as out:
            source = os.path.join(out, "manifest.toml")
            with open(source, "w", encoding="utf-8") as f:
                f.write(toml)
            r = subprocess.run([sys.executable,
                                os.path.join(ROOT, "tools", "app-manifest"),
                                DESCRIPTORS, source, out],
                               capture_output=True, text=True, check=False,
                               env=dict(os.environ,
                                        PYTHONPATH=os.path.join(GEN, "py")))
            made = os.path.join(out, "org.example.games.manifest")
            if not os.path.exists(made):
                return r, None
            with open(made, "rb") as f:
                encoded = f.read()
        return r, subprocess.run(
            ["protoc", f"--descriptor_set_in={DESCRIPTORS}",
             "--decode=pnut.AppManifest", "pnut/manifest.proto"],
            input=encoded, capture_output=True, check=True).stdout.decode()

    GAMES = """id = "org.example.games"
icon = "twofold"
name = "Games"
templates = ["ui_template_board"]
"""

    PICTURES = """
[[pictures]]
name = "%s"
file = "%s"
size = %d
letters = "%s"
"""

    def test_pictures(self):
        """A Board's sets of pictures"""
        r, text = self.encode(self.GAMES +
                              self.PICTURES % ("men", "men.pic", 22, "wWbB") +
                              self.PICTURES % ("lamps", "lamps.pic", 18,
                                               "xX"))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('pictures {\n  name: "men"\n  file: "men.pic"\n'
                      '  size: 22\n  letters: "wWbB"\n}', text)
        self.assertEqual(text.count("pictures {"), 2)

    def test_pictures_refused(self):
        """Each field against what the system UI takes, the message says
        which; a fifth set; sets with no Board to draw them"""
        good = ("men", "men.pic", 22, "wWbB")
        for bad, want in (
                (("Men", *good[1:]), "pictures[0].name"),
                (("", *good[1:]), "pictures[0].name"),
                (("a-name-too-long-for", *good[1:]), "pictures[0].name"),
                ((good[0], "../men.pic", *good[2:]), "pictures[0].file"),
                ((good[0], ".pic", *good[2:]), "pictures[0].file"),
                ((*good[:2], 0, good[3]), "pictures[0].size"),
                ((*good[:2], 65, good[3]), "pictures[0].size"),
                ((*good[:3], ""), "pictures[0].letters"),
                ((*good[:3], "wWw"), "pictures[0].letters"),
                ((*good[:3], "w.b"), "pictures[0].letters")):
            with self.subTest(bad=bad):
                r, text = self.encode(self.GAMES + self.PICTURES % bad)
                self.assertNotEqual(r.returncode, 0)
                self.assertIn(want, r.stderr)
                self.assertIsNone(text)
        r, text = self.encode(self.GAMES + 2 * (self.PICTURES % good))
        self.assertIn("another set is named 'men'", r.stderr)
        r, text = self.encode(self.GAMES + "".join(
            self.PICTURES % (f"men-{i}", *good[1:]) for i in range(5)))
        self.assertIn("pictures: more than 4", r.stderr)
        r, text = self.encode(self.GAMES.replace("board", "grid") +
                              self.PICTURES % good)
        self.assertIn("only a Board draws them", r.stderr)

    def test_too_long(self):
        """A manifest longer than the system UI reads is refused: no app's
        reaches it so far, so the limit is lowered here"""
        sys.path.insert(0, os.path.join(GEN, "py"))
        self.addCleanup(sys.path.remove, os.path.join(GEN, "py"))
        path = os.path.join(ROOT, "tools", "app-manifest")
        loader = importlib.machinery.SourceFileLoader("app_manifest", path)
        spec = importlib.util.spec_from_loader("app_manifest", loader)
        tool = importlib.util.module_from_spec(spec)
        loader.exec_module(tool)
        with tempfile.TemporaryDirectory() as out:
            source = os.path.join(out, "manifest.toml")
            with open(source, "w", encoding="utf-8") as f:
                f.write(self.GAMES)
            tool.SIZE_MAX = 10
            with self.assertRaises(SystemExit) as raised:
                tool.main(["app-manifest", DESCRIPTORS, source, out])
            self.assertIn("10 at most", str(raised.exception))
            tool.SIZE_MAX = 2048
            tool.main(["app-manifest", DESCRIPTORS, source, out])


if __name__ == "__main__":
    unittest.main()

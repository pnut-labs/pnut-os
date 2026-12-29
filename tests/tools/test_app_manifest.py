############################################################################
# pnut-os/tests/tools/test_app_manifest.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""tools/app-manifest: a built-in app's manifest, from TOML to the
encoded pnut.AppManifest, its notification channels with it (RFC 0020),
its hosts, location and scheduled runs (RFC 0008, RFC 0015, RFC 0035) and
its Boards' pictures (RFC 0037)."""

import os
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
GEN = os.environ.get("PNUT_GEN", os.path.join(ROOT, "build", "gen"))
DESCRIPTORS = os.path.join(GEN, "descriptors.pb")


TOOL = os.path.join(ROOT, "tools", "app-manifest")

# A manifest of a made-up app, with every entry of the network's

NETWORKED = """\
id = "org.example.forecast"
icon = "netradio"
name = "Forecast"
templates = ["ui_template_detail"]

[internet]
reasons = ["fetching the forecast", "finding a place by name"]
hosts = ["api.example.com", "example.org"]

[location]
approximate = ["the forecast where you are"]
precise = ["the forecast at your height"]

[notifications]
reasons = ["storm warnings"]

[schedule]
every = 180
needs_link = true
reason = "Keeps the forecast fresh"
"""


def encode(toml):
    """The tool run on a manifest's text: its exit status, its errors and
    the message it wrote, decoded into protoc's text format."""
    with tempfile.TemporaryDirectory() as out:
        source = os.path.join(out, "manifest.toml")
        with open(source, "w", encoding="utf-8") as f:
            f.write(toml)
        run = subprocess.run([sys.executable, TOOL, DESCRIPTORS, source, out],
                             capture_output=True, check=False,
                             env=dict(os.environ,
                                      PYTHONPATH=os.path.join(GEN, "py")))
        text = ""
        path = os.path.join(out, "org.example.forecast.manifest")
        if run.returncode == 0:
            with open(path, "rb") as f:
                text = subprocess.run(
                    ["protoc", f"--descriptor_set_in={DESCRIPTORS}",
                     "--decode=pnut.AppManifest", "pnut/manifest.proto"],
                    input=f.read(), capture_output=True,
                    check=True).stdout.decode()
        return run.returncode, run.stderr.decode(), text


class TestAppManifest(unittest.TestCase):
    def test_networked(self):
        status, err, text = encode(NETWORKED)
        self.assertEqual(status, 0, err)
        self.assertIn('reasons: "fetching the forecast"\n'
                      '  reasons: "finding a place by name"', text)
        self.assertIn('hosts: "api.example.com"', text)
        self.assertIn('hosts: "example.org"', text)
        self.assertIn('approximate: "the forecast where you are"', text)
        self.assertIn('precise: "the forecast at your height"', text)
        self.assertIn('reasons: "storm warnings"', text)
        self.assertIn("every: 180", text)
        self.assertIn("needs_link: true", text)

    def test_any_host(self):
        status, err, text = encode(NETWORKED.replace(
            '["api.example.com", "example.org"]', '["any"]'))
        self.assertEqual(status, 0, err)
        self.assertIn('hosts: "any"', text)

    def test_limits(self):
        """Eight hosts, three reasons of 40 characters: as much as an app
        may name."""
        hosts = ", ".join(f'"{c * 3}.example.com"' for c in "abcdefgh")
        reasons = ", ".join(f'"{c * 40}"' for c in "abc")
        status, err, text = encode(NETWORKED.replace(
            '"api.example.com", "example.org"', hosts).replace(
            '"fetching the forecast", "finding a place by name"', reasons))
        self.assertEqual(status, 0, err)
        self.assertEqual(text.count("hosts:"), 8)
        self.assertEqual(text.count("reasons:"), 4)

    def test_channels_without_reasons(self):
        channel = ('[[channels]]\nid = "storms"\nname = "Storms"\n'
                   'level = "notification_level_normal"\n')
        status, err, _ = encode(NETWORKED + channel)
        self.assertEqual(status, 0, err)
        status, err, _ = encode(NETWORKED.replace(
            '[notifications]\nreasons = ["storm warnings"]\n', "") + channel)
        self.assertNotEqual(status, 0)
        self.assertIn("notifications.reasons", err)

    def test_bad_entries(self):
        cases = [
            ('["api.example.com", "example.org"]', '["any", "example.org"]',
             "any"),
            ('["api.example.com", "example.org"]', '["API.example.com"]',
             "internet.hosts[0]"),
            ('["api.example.com", "example.org"]', '["http://example.com"]',
             "internet.hosts[0]"),
            ('["api.example.com", "example.org"]', '["-a.example.com"]',
             "internet.hosts[0]"),
            ('["api.example.com", "example.org"]', '["example..com"]',
             "internet.hosts[0]"),
            ('["api.example.com", "example.org"]', "[]", "internet.hosts"),
            ('["api.example.com", "example.org"]', '["com"]',
             "internet.hosts[0]"),
            ('["api.example.com", "example.org"]', '["localhost"]',
             "internet.hosts[0]"),
            ('["api.example.com", "example.org"]', '["127.0.0.1"]',
             "internet.hosts[0]"),
            ('["api.example.com", "example.org"]', '["2130706433"]',
             "internet.hosts[0]"),
            ('["api.example.com", "example.org"]',
             '["example.org", "example.org"]', "internet.hosts[1]"),
            ('["api.example.com", "example.org"]',
             '["' + "a" * 64 + '.example"]', "internet.hosts[0]"),
            ('["api.example.com", "example.org"]',
             '["a.example", "b.example", "c.example", "d.example", '
             '"e.example", "f.example", "g.example", "h.example", '
             '"i.example"]', "internet.hosts: more than 8"),
            ('reasons = ["fetching the forecast", '
             '"finding a place by name"]\n', "", "internet.reasons"),
            ('["fetching the forecast", "finding a place by name"]',
             '"fetching the forecast"', "internet.reasons"),
            ('"finding a place by name"]', '"a", "b", "c"]',
             "internet.reasons: more than 3"),
            ('"finding a place by name"', '"Finding a place by name"',
             "internet.reasons[1]: a small letter"),
            ('"finding a place by name"', '"24 hours of weather"',
             "internet.reasons[1]: a small letter"),
            ('"finding a place by name"', '"finding a place by name."',
             "internet.reasons[1]: no full stop"),
            ('"finding a place by name"', '"finding a place\\nby name"',
             "internet.reasons[1]: no line break"),
            ('"finding a place by name"', '"' + "a" * 41 + '"',
             "internet.reasons[1]: up to 40"),
            ('"finding a place by name"', '"fetching the forecast"',
             "internet.reasons[1]: given twice"),
            ('"finding a place by name"', "7", "internet.reasons"),
            ('["storm warnings"]', '[""]', "notifications.reasons[0]"),
            ("every = 180", "every = 14", "schedule.every"),
            ("every = 180", 'every = "180"', "schedule.every"),
            ('reason = "Keeps the forecast fresh"\n', "",
             "schedule.reason"),
            ('approximate = ["the forecast where you are"]\n'
             'precise = ["the forecast at your height"]\n', "", "location"),
            ("needs_link = true", "needs_link = 1", "schedule.needs_link"),
        ]
        for old, new, where in cases:
            with self.subTest(new=new):
                self.assertIn(old, NETWORKED)
                status, err, _ = encode(NETWORKED.replace(old, new))
                self.assertNotEqual(status, 0)
                self.assertIn(where, err)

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
        self.assertEqual(len(blocks), 4)
        want = [("new", "New messages", "NORMAL"),
                ("groups", "LoRa channels", "QUIET"),
                ("failed", "Couldn't send", "NORMAL"),
                ("full", "Storage full", "NORMAL")]
        for block, (cid, name, level) in zip(blocks, want):
            self.assertIn(f'id: "{cid}"', block)
            # protoc's text format escapes an apostrophe
            self.assertIn('name: "%s"' % name.replace("'", "\\'"), block)
            self.assertIn("level: NOTIFICATION_LEVEL_" + level, block)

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
        self.assertNotIn("keep_colours", text)

    def test_pictures_keep(self):
        """A set that keeps its colours, and one that does not; the mark is
        true or false, no other"""
        men = self.PICTURES % ("men", "men.pic", 22, "wWbB")
        lamps = self.PICTURES % ("lamps", "lamps.pic", 18, "xX")
        r, text = self.encode(self.GAMES + men + "keep_colours = true\n" +
                              lamps + "keep_colours = false\n")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('  letters: "wWbB"\n  keep_colours: true\n}', text)
        self.assertEqual(text.count("keep_colours"), 1)
        r, text = self.encode(self.GAMES + men + "keep_colours = 1\n")
        self.assertIn("pictures[0].keep_colours", r.stderr)
        self.assertIsNone(text)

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


if __name__ == "__main__":
    unittest.main()

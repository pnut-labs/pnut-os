############################################################################
# pnut-os/tests/tools/test_app_manifest.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""tools/app-manifest: a built-in app's manifest, from TOML to the
encoded pnut.AppManifest, its notification channels with it (RFC 0020)."""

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


if __name__ == "__main__":
    unittest.main()

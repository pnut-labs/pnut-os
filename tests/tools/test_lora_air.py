############################################################################
# pnut-os/tests/tools/test_lora_air.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""tools/lora-air.py: the lines it adds to the simulated air's file, the
time a packet lasts, what it prints; and that the simulated radio is the
simulator's alone (RFC 0022). What the simulator makes of the tool's lines
is tools/sim-lora-test.py's."""

import fcntl
import glob
import importlib.util
import os
import re
import select
import subprocess
import sys
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
TOOL = os.path.join(ROOT, "tools", "lora-air.py")

_spec = importlib.util.spec_from_file_location("lora_air", TOOL)
air = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(air)


def read(*path):
    with open(os.path.join(ROOT, *path), encoding="utf-8") as f:
        return f.read()


class TestPacket(unittest.TestCase):
    def test_line(self):
        p = air.packet("869.618", "62.5", "8", "hello", [])
        self.assertEqual(
            air.packet_line(p, 1000, 3),
            "packet at=1000 from=0 n=3 hz=869618000 bw=62500 sf=8 cr=5"
            " sync=0x12 pre=16 dbm=14 crc=1 iq=0 data=68656c6c6f\n")

    def test_options(self):
        p = air.packet("868", "7.81", "12", "hex:00 ff",
                       ["cr=8", "sync=0x34", "pre=32", "power=-9", "crc=off",
                        "iq=inverted", "from=100"])
        self.assertEqual(
            air.packet_line(p, 1, 1),
            "packet at=1 from=100 n=1 hz=868000000 bw=7812 sf=12 cr=8"
            " sync=0x34 pre=32 dbm=-9 crc=0 iq=1 data=00ff\n")

    def test_refused(self):
        for asked in (["869.6180001", "125", "8", "x", []],
                      ["869,618", "125", "8", "x", []],
                      ["869.618", "100", "8", "x", []],
                      ["869.618", "125", "13", "x", []],
                      ["869.618", "125", "8", "", []],
                      ["869.618", "125", "8", 256 * "x", []],
                      ["869.618", "125", "8", "hex:0", []],
                      ["869.618", "125", "8", "x", ["cr=9"]],
                      ["869.618", "125", "8", "x", ["sync=x"]],
                      ["869.618", "125", "8", "x", ["loud=1"]]):
            with self.subTest(asked=asked), self.assertRaises(air.Refused):
                air.packet(*asked)

    def test_airtime(self):
        """As Radio counts it: tests/unit/test_radio.c's packets"""
        for khz, sf, size, ms in (("250", "11", 50, 642),
                                  ("125", "12", 255, 9282),
                                  ("125", "7", 10, 50),
                                  ("62.5", "8", 5, 157)):
            with self.subTest(khz=khz, sf=sf):
                p = air.packet("868.1", khz, sf, size * "x", [])
                self.assertEqual(air.airtime_ms(p), ms)

        # Past 32 bits of microseconds, as much as Radio tells

        p = air.packet("868.1", "7.8", "12", "x", ["pre=65535"])
        self.assertEqual(air.airtime_ms(p), 4294968)


class TestRule(unittest.TestCase):
    def test_line(self):
        self.assertEqual(
            air.rule_line(["from=1", "to=2", "path=120", "lose=30",
                           "seed=5"]),
            "rule from=1 to=2 path=120 lose=30 seed=5\n")

    def test_refused(self):
        for asked in (["from=1"], ["lose=101"], ["to=0", "lose=1"],
                      ["path"], ["loose=1"]):
            with self.subTest(asked=asked), self.assertRaises(air.Refused):
                air.rule_line(asked)

    def test_the_file_takes_what_the_tool_does(self):
        """The rules' words and their limits, in sim_air.c too"""
        table = re.search(r"g_rule_keys\[RULE_KEYS\] =\n\{\n(.*?)\n\};",
                          read("src", "radios", "sim_air.c"), re.S).group(1)
        names = {"SIM_AIR_ANY - 1": 2 ** 32 - 2, "INT64_MAX": 2 ** 63 - 1}
        found = {name: (int(low), names.get(high) or int(high))
                 for name, low, high in
                 re.findall(r'\{ "(\w+)", (\d+), ([^,]+),', table)}
        self.assertEqual(found, air.RULES)


class TestFile(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = os.path.join(self.dir.name, "air")

    def run_tool(self, *words):
        return subprocess.run([sys.executable, TOOL, "--air", self.path,
                               *words], capture_output=True, text=True,
                              check=False)

    def test_sends_count(self):
        for _ in range(2):
            out = self.run_tool("send", "868.1", "500", "7", "x")
            self.assertEqual((out.returncode, out.stdout),
                             (0, "Sent 1 bytes, 9 ms on the air\n"))
        self.run_tool("send", "868.1", "500", "7", "x", "from=9")
        with open(self.path, encoding="utf-8") as f:
            self.assertEqual(re.findall(r"from=\d+ n=\d+", f.read()),
                             ["from=0 n=1", "from=0 n=2", "from=9 n=1"])

    def test_two_at_once(self):
        """One waits for the other's line, and counts it"""
        with open(self.path, "a", encoding="utf-8") as f:
            fcntl.flock(f, fcntl.LOCK_EX)
            p = subprocess.Popen([sys.executable, TOOL, "--air", self.path,
                                  "send", "868.1", "500", "7", "x"],
                                 stdout=subprocess.DEVNULL)
            time.sleep(1)
            f.write("packet at=0 from=0 n=1 hz=1 bw=500000 sf=7 data=00\n")
        self.assertEqual(p.wait(30), 0)
        with open(self.path, encoding="utf-8") as f:
            self.assertEqual(re.findall(r"n=\d+", f.read()),
                             ["n=1", "n=2"])

    def test_refused(self):
        out = self.run_tool("rule", "lose=200")
        self.assertEqual(out.returncode, 1)
        self.assertIn("from 0 to 100", out.stderr)
        self.assertFalse(os.path.exists(self.path))

    def watch(self, *words):
        p = subprocess.Popen([sys.executable, TOOL, "--air", self.path,
                              "watch", *words], stdout=subprocess.PIPE,
                             text=True)
        self.addCleanup(p.stdout.close)
        self.addCleanup(p.wait)
        self.addCleanup(p.kill)
        return p.stdout

    def add(self, text):
        with open(self.path, "a", encoding="utf-8") as f:
            f.write(text)

    def test_watch_all(self):
        self.add("rule lose=1\non\n")
        out = self.watch("--all")
        self.assertEqual(out.readline(), "rule lose=1\n")
        self.assertEqual(out.readline(), "radio 1 joined\n")
        self.add("packet at=0 from=1 n=1 hz=869618000 bw=62500 sf=8 cr=5"
                 " sync=0x12 pre=16 dbm=14 crc=1 iq=0 da")
        self.add("ta=680a\non\n")
        line = out.readline()
        self.assertIn("radio 1, packet 1: 869.618 MHz, 62.5 kHz, SF8", line)
        self.assertTrue(line.endswith("2 bytes: 68 0a  h.\n"), line)
        self.assertEqual(out.readline(), "radio 2 joined\n")

    def test_watch_from_now(self):
        """What was there before is counted, not printed"""
        self.add("on\n")
        out = self.watch()
        ready = []
        while not ready:
            self.add("on\n")
            ready, _, _ = select.select([out], [], [], 0.2)
        number = int(re.fullmatch(r"radio (\d+) joined\n",
                                  out.readline()).group(1))
        self.assertGreater(number, 1)


class TestSimulatorAlone(unittest.TestCase):
    """A device's build cannot have the simulated radio"""

    def test_not_a_choice(self):
        text = read("src", "radios", "Kconfig")
        entry = re.search(r"^config PNUT_RADIOS_SIM\n((?:\t.*\n)+)", text,
                          re.M).group(1)
        self.assertEqual(entry, "\tdef_bool ARCH_SIM\n")

    def test_nothing_turns_it_on(self):
        for path in (glob.glob(os.path.join(ROOT, "src", "**", "Kconfig"),
                               recursive=True) +
                     glob.glob(os.path.join(ROOT, "configs", "*", "*"))):
            with self.subTest(path=path), \
                    open(path, encoding="utf-8") as f:
                self.assertNotRegex(f.read(),
                                    r"(select|imply)\s+PNUT_RADIOS_SIM|"
                                    r"CONFIG_PNUT_RADIOS_SIM")

    def test_the_sources_refuse(self):
        sources = glob.glob(os.path.join(ROOT, "src", "radios", "sim_*.c"))
        self.assertEqual(len(sources), 2)
        for path in sources:
            with self.subTest(path=path), \
                    open(path, encoding="utf-8") as f:
                self.assertIn("#if defined(__NuttX__) && "
                              "!defined(CONFIG_ARCH_SIM)\n#  error ",
                              f.read())

    def test_no_device_describes_it(self):
        found = {}
        for path in glob.glob(os.path.join(ROOT, "configs", "*",
                                           "board.toml")):
            with open(path, encoding="utf-8") as f:
                target = os.path.basename(os.path.dirname(path))
                found[target] = '"simulated"' in f.read()
        self.assertTrue(found.pop("sim"))
        self.assertEqual(set(found.values()), {False})


if __name__ == "__main__":
    unittest.main()

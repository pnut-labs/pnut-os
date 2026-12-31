#!/usr/bin/env python3
############################################################################
# pnut-os/tools/sim-lora-test.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""Two simulators hear each other's LoRa packets (RFC 0022).

    tools/sim-lora-test.py <nuttx-binary>

Starts two copies in a folder of their own, so that they share an air, and
types the radio command on their consoles: each opens the radio through its
whole radios program. tools/lora-air.py makes the air bad, and sends too.
The exit status is 0 when each packet was heard, or not, as it should be.
"""

import importlib.util
import os
import re
import signal
import subprocess
import sys
import tempfile
import time
import traceback

TOOLS = os.path.dirname(os.path.abspath(__file__))
AIR = os.path.join(TOOLS, "lora-air.py")
CHANNEL = "869.618 62.5 8"
WAIT = 30

_spec = importlib.util.spec_from_file_location(
    "sim_test", os.path.join(TOOLS, "sim-test.py"))
sim = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sim)

# A packet as `radio listen` prints it

HEARD = re.compile(r"\d+ ms: \d+ bytes, (-?\d+) dBm, SNR (-?[\d.]+) dB:"
                   r"((?: [0-9a-f]{2})+)")


class Copy:
    """A running simulator, its console kept"""

    def __init__(self, binary, folder):
        self.binary = binary
        self.folder = folder
        self.console = ""
        self.start()

    def start(self):
        self.proc = subprocess.Popen([self.binary], cwd=self.folder,
                                     stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE,
                                     stderr=subprocess.STDOUT)
        try:
            self.until(b"nsh> ")
        except AssertionError:
            print(self.console)
            self.kill()
            raise

    def kill(self):
        self.proc.kill()
        self.proc.wait()

    def until(self, marker):
        """The console's text up to a marker; what was printed so far is
        kept when it does not come"""
        try:
            out = sim.read_until(self.proc, marker, WAIT)
        except (TimeoutError, EOFError) as e:
            self.console += e.args[0].decode(errors="replace")
            raise AssertionError(f"no {marker.decode()!r}") from None
        text = out.decode(errors="replace").replace("\r", "")
        self.console += text
        return text

    def type(self, line, marker=b"nsh> "):
        assert sim.send(self.proc, line), "the simulator has gone"
        return self.until(marker)


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def packets(text):
    """What a console says it heard: [(text, dBm)]"""
    return [(bytes.fromhex(m[3]).decode(), int(m[1]))
            for m in HEARD.finditer(text)]


def check(got, wanted, what):
    assert got == wanted, f"{what}: {got}, not {wanted}"


def eventually(what, true):
    end = time.monotonic() + WAIT
    while not true():
        assert time.monotonic() < end, what
        time.sleep(0.02)


def talk(first, second, air, path):
    """The test: air(...) runs the tool, path is the air's file"""
    for copy in (first, second):
        eventually("no Radio", lambda: "Region: none" in copy.type("radio"))
        copy.type("settings set radio region EU868")
        eventually("no region", lambda: "Region: EU868" in copy.type("radio"))

    # The second listens for a while, the first sends

    second.type(f"radio listen {CHANNEL} time=5", b"Listening")
    out = first.type(f"radio send {CHANNEL} hello")
    assert "Sent 5 bytes, 156.672 ms on the air" in out, "not sent"
    check(packets(second.until(b"nsh> ")), [("hello", -96)],
          "the second heard")

    # Then the first listens for good, and the second sends: another
    # configuration, from too far, near again

    first.type(f"radio listen {CHANNEL} time=0", b"Listening")
    second.type(f"radio send {CHANNEL} ping")
    second.type("radio send 869.618 62.5 9 other-sf")
    second.type(f"radio send {CHANNEL} other-sync sync=0x34")

    # The second radio joined first: it is number 1. The first simulator is
    # stopped until the next rule is there, as on a busy computer: a packet
    # goes by the rules before it all the same

    air("rule", "from=1", "to=2", "path=160")
    first.proc.send_signal(signal.SIGSTOP)
    second.type(f"radio send {CHANNEL} far")
    air("rule", "from=1", "to=2", "path=120")
    first.proc.send_signal(signal.SIGCONT)
    second.type(f"radio send {CHANNEL} near")

    # Two of the tool's on the air at once, for more than a second

    both = [air("send", *CHANNEL.split(), 200 * c, wait=False) for c in "ab"]
    assert [p.wait(WAIT) for p in both] == [0, 0], "the tool did not send"

    # While the tool sends, the second waits, then sends

    long = air("send", *CHANNEL.split(), 200 * "c", "power=20", wait=False)
    eventually("the tool did not send", lambda: 200 * "63" in read(path))
    out = second.type(f"radio send {CHANNEL} end")
    assert "Sent 3 bytes" in out, "not sent after the tool's"
    assert long.wait(WAIT) == 0, "the tool did not send"

    check(packets(first.until(b" 65 6e 64")),
          [("ping", -96), ("near", -106), (200 * "c", -90), ("end", -106)],
          "the first heard")


def run(binary, test, kind=Copy):
    """Run test(first, second, air, path) with two copies in a folder of
    their own; its exit status.  When it fails, all they said is printed"""
    binary = os.path.abspath(binary)
    copies = []
    failure = None

    with tempfile.TemporaryDirectory(prefix="pnut-air-") as folder:
        os.mkdir(os.path.join(folder, "build"))
        path = os.path.join(folder, "build", "lora-air")

        def air(*words, wait=True):
            p = subprocess.Popen([sys.executable, AIR, "--air", path,
                                  *words], stdout=subprocess.PIPE)
            assert not wait or p.wait(WAIT) == 0, f"the tool: {words}"
            return p

        try:
            for _ in range(2):
                copies.append(kind(binary, folder))
            test(*copies, air, path)
        except Exception:       # Whatever it is, all they said is wanted
            failure = traceback.format_exc()
        finally:
            for copy in copies:
                copy.kill()

        if failure is not None:
            for i, copy in enumerate(copies):
                print(f"--- simulator {i + 1}'s console\n{copy.console}")
            if os.path.exists(path):
                print(f"--- the air\n{read(path)}")
            print(f"failed: {failure}", end="")
            return 1

    return 0


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    if run(sys.argv[1], talk) != 0:
        return 1

    print("passed: two simulators hear each other")
    return 0


if __name__ == "__main__":
    sys.exit(main())

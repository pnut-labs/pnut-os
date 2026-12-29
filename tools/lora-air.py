#!/usr/bin/env python3
############################################################################
# pnut-os/tools/lora-air.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""See and send packets on the simulated LoRa radio's air (RFC 0022).

    tools/lora-air.py [--air FILE] watch [--all]
        Print the packets as they are sent, the radios that join and the
        rules; with --all, those already in the file first.

    tools/lora-air.py [--air FILE] send <MHz> <kHz> <sf> <text>|hex:<bytes>
                                   [<option>...]
        Send one packet, and wait until it has gone out. Two sent at once
        collide. The options are the radio command's: cr=<5-8> (5),
        sync=<byte> (0x12), pre=<symbols> (16), power=<dBm> (14),
        crc=on|off (on), iq=normal|inverted; and from=<number> (0), to
        play a radio of that number. The region's rules and the look at
        the channel are Radio's: nothing is checked here.

    tools/lora-air.py [--air FILE] rule [from=<radio>] [to=<radio>]
                                   [path=<dB>] [noise=<dB>] [lose=<percent>]
                                   [damage=<percent>] [seed=<number>]
        Say what the way from one radio to another is like, for the
        packets sent after this (those whose lines come after it in the
        file); without from or to, from or to any. path: what it takes off the
        power (110 dB without a rule). noise: how far the noise is over
        the receiver's own (0). lose, damage: how many packets of a
        hundred are lost, or arrive with a wrong bit; which ones follows
        from the seed, the same each time.

The air is a file: build/lora-air of the folder the simulators were started
in, without --air this clone's. src/radios/sim_air.c says what its lines
mean. Radios are numbered as they first open their radio, from 1 in a new
file; a simulator's log says its own.
"""

import argparse
import fcntl
import os
import re
import sys
import time

ROOT = os.path.normpath(os.path.join(os.path.dirname(
    os.path.abspath(__file__)), ".."))
AIR = os.path.join(ROOT, "build", "lora-air")

BANDWIDTHS = (7812, 10416, 15625, 20833, 31250, 41666, 62500, 125000,
              250000, 500000)

# A rule's words, and the least and the most of each

RULES = {"from": (0, 2 ** 32 - 2), "to": (1, 2 ** 32 - 2),
         "path": (0, 300), "noise": (0, 100), "lose": (0, 100),
         "damage": (0, 100), "seed": (0, 2 ** 63 - 1)}


class Refused(Exception):
    """What was asked is not something the air's file can say"""


def number(name, text, low, high):
    try:
        value = int(text, 0)
    except ValueError:
        raise Refused(f"{name}={text}: not a number") from None
    if not low <= value <= high:
        raise Refused(f"{name}={text}: from {low} to {high}")
    return value


def scaled(name, text, by):
    """A decimal number times by, whole: "869.618" MHz in Hz"""
    if not re.fullmatch(r"\d+(\.\d+)?", text):
        raise Refused(f"{name} {text}: not a number")
    whole, _, part = text.partition(".")
    digits = len(str(by)) - 1
    if len(part) > digits:
        raise Refused(f"{name} {text}: too many decimals")
    return int(whole) * by + int(part.ljust(digits, "0") or 0)


def bandwidth(hz):
    """The radio's bandwidth within 1 % of the one asked, as Radio does"""
    for known in BANDWIDTHS:
        if abs(hz - known) * 100 <= known:
            return known
    raise Refused(f"no bandwidth of {hz} Hz")


def airtime_ms(p):
    """A packet's time on the air, rounded up to ms: radio_airtime_us()
    of src/radios/rules.c"""
    sf, bw = p["sf"], p["bw"]
    low = sf <= 6
    slow = (1000000 << sf) >= 16000 * bw
    bits = (8 * len(p["data"]) + (16 if p["crc"] else 0) - 4 * sf +
            (0 if low else 8) + 20)
    div = 4 * (sf - 2 if slow else sf)
    blocks = (bits + div - 1) // div if bits > 0 else 0
    quarters = 4 * p["pre"] + (25 if low else 17) + 4 * (8 + blocks * p["cr"])
    us = min(-(-quarters * (1000000 << sf) // (4 * bw)), 0xffffffff)
    return -(-us // 1000)


def packet(mhz, khz, sf, text, options):
    """The packet asked for, its options as the radio command's"""
    p = {"from": 0, "hz": scaled("MHz", mhz, 1000000),
         "bw": bandwidth(scaled("kHz", khz, 1000)),
         "sf": number("sf", sf, 5, 12), "cr": 5, "sync": 0x12, "pre": 16,
         "dbm": 14, "crc": 1, "iq": 0}
    if text.startswith("hex:"):
        try:
            p["data"] = bytes.fromhex(text[4:])
        except ValueError:
            raise Refused(f"{text}: not bytes in hex") from None
    else:
        p["data"] = text.encode()
    if not 1 <= len(p["data"]) <= 255:
        raise Refused("a packet has 1 to 255 bytes")

    words = {("crc", "on"): 1, ("crc", "off"): 0, ("iq", "normal"): 0,
             ("iq", "inverted"): 1}
    numbers = {"cr": ("cr", 5, 8), "sync": ("sync", 0, 255),
               "pre": ("pre", 6, 65535), "power": ("dbm", -40, 40),
               "from": ("from", 0, 2 ** 32 - 2)}
    for option in options:
        name, _, value = option.partition("=")
        if (name, value) in words:
            p[name] = words[(name, value)]
        elif name in numbers:
            key, low, high = numbers[name]
            p[key] = number(name, value, low, high)
        else:
            raise Refused(f"no option {option}")
    return p


def packet_line(p, at_ms, count):
    return (f"packet at={at_ms} from={p['from']} n={count} hz={p['hz']}"
            f" bw={p['bw']} sf={p['sf']} cr={p['cr']} sync=0x{p['sync']:02x}"
            f" pre={p['pre']} dbm={p['dbm']} crc={p['crc']} iq={p['iq']}"
            f" data={p['data'].hex()}\n")


def rule_line(options):
    values = {}
    for option in options:
        name, _, value = option.partition("=")
        if name not in RULES:
            raise Refused(f"no rule {option}")
        values[name] = number(name, value, *RULES[name])
    if not set(values) - {"from", "to"}:
        raise Refused("a rule says path, noise, lose, damage or seed")
    return "rule" + "".join(f" {k}={v}" for k, v in values.items()) + "\n"


def words(line):
    """A line's first word, and its others by their names"""
    first, *rest = line.split(" ")
    return first, dict(w.partition("=")[::2] for w in rest)


def opened(path):
    """The air's file, where each write is a whole line, at the end, whoever
    else writes"""
    try:
        return open(path, "a+b", buffering=0)
    except FileNotFoundError:
        raise Refused(f"no folder for {path}") from None


def send(path, p):
    """Add a packet that begins now. Its count is one more than the file has
    of its sender's: of two tools at once, one waits for the other's line"""
    with opened(path) as f:
        fcntl.flock(f, fcntl.LOCK_EX)
        f.seek(0)
        lines = f.read().decode(errors="replace").split("\n")
        count = sum(1 for line in lines
                    if line.startswith("packet ") and
                    words(line)[1].get("from") == str(p["from"]))
        f.write(packet_line(p, time.time_ns() // 1000000,
                            count + 1).encode())


def described(line, radios):
    """A line for people; radios joined before it"""
    first, w = words(line)
    if first == "on":
        return f"radio {radios + 1} joined"
    if first != "packet":
        return line
    try:
        p = {k: int(w[k], 0) for k in ("at", "from", "n", "hz", "bw", "sf",
                                       "cr", "sync", "pre", "dbm", "crc",
                                       "iq")}
        p["data"] = bytes.fromhex(w["data"])
        ms = airtime_ms(p)
    except (KeyError, ValueError, ZeroDivisionError):
        return line
    at = time.strftime("%H:%M:%S", time.localtime(p["at"] // 1000))
    text = "".join(chr(b) if 0x20 <= b < 0x7f else "." for b in p["data"])
    return (f"{at}.{p['at'] % 1000:03d} radio {p['from']}, packet {p['n']}:"
            f" {p['hz'] / 1e6:.3f} MHz, {p['bw'] / 1e3:g} kHz, SF{p['sf']},"
            f" CR {p['cr']}, sync 0x{p['sync']:02x}, {p['dbm']} dBm,"
            f" {ms} ms, {len(p['data'])} bytes: {p['data'].hex(' ')}"
            f"  {text}")


def watch(path, everything):
    """Print the file's lines as they come, for as long as nobody stops it"""
    while not os.path.exists(path):
        time.sleep(0.1)
    radios = 0
    line = b""
    with open(path, "rb") as f:
        old = 0 if everything else os.fstat(f.fileno()).st_size
        while True:
            line += f.readline()
            if not line.endswith(b"\n"):
                time.sleep(0.05)
                continue
            text = line.decode(errors="replace").rstrip("\n")
            line = b""
            if f.tell() > old:
                print(described(text, radios), flush=True)
            radios += text == "on"


def main():
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--air", default=AIR)
    commands = parser.add_subparsers(dest="command", required=True)
    sub = commands.add_parser("watch")
    sub.add_argument("--all", action="store_true")
    sub = commands.add_parser("send")
    for name in ("mhz", "khz", "sf", "text"):
        sub.add_argument(name)
    sub.add_argument("options", nargs="*")
    sub = commands.add_parser("rule")
    sub.add_argument("options", nargs="+")
    args = parser.parse_args()

    try:
        if args.command == "watch":
            watch(args.air, args.all)
        elif args.command == "rule":
            line = rule_line(args.options)
            with opened(args.air) as f:
                f.write(line.encode())
        else:
            p = packet(args.mhz, args.khz, args.sf, args.text, args.options)
            send(args.air, p)
            ms = airtime_ms(p)
            time.sleep(ms / 1000)
            print(f"Sent {len(p['data'])} bytes, {ms} ms on the air")
    except Refused as e:
        sys.exit(f"lora-air: {e}")
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()

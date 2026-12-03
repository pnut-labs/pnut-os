#!/usr/bin/env python3
############################################################################
# pnut-os/tools/ram_statics.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""pnut-os's statics in the ESP32-S3's internal RAM (#180), from the
device build's map.

    ram_statics.py <nuttx.map> <pnut-os's root> [limit; 1024 bytes]

In a flat build every program's .bss and .data sit in internal RAM, the
whole time, programs running or not, and every byte of it is a byte less
of the kernel's heap (Kmem); the programs' heap, and their stacks, are in
external RAM.  A program's state belongs on its heap: calloc() at start.

Each object of the tree (compiled in src/ or src/apps/: nuttx-apps names
it for its source and the directory it was compiled in) has the sections
that the map places in dram0_0_seg added up: its .bss, .data and COMMON,
and anything else put there; an object with more than the limit fails
the check, listed with its sections, the biggest first.  Exit status 0
when none is over, 1 when some are, 2 when the map cannot be read: none,
not an ESP32-S3 build's (no dram0_0_seg), or not this tree's (no object
of it in the map, which would pass anything).  Only Python's standard
library.
"""

import os
import re
import sys

REGION = "dram0_0_seg"
LIMIT = 1024
SOURCES = r"\.(?:c|cxx|cpp|cc|S|s)"

# An input section on one line, or its name alone with the rest on the
# next (a name too long for its column); a symbol's line has two fields

SECTION = re.compile(r"^ (\S+)\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+"
                     r"(\S.*)$")
NAME = re.compile(r"^ (\S+)$")
REST = re.compile(r"^\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+(\S.*)$")


def region(text, name):
    """(origin, length) of a memory region in the map, or None"""
    m = re.search(r"^%s\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)" %
                  re.escape(name), text, re.M)
    return (int(m.group(1), 16), int(m.group(2), 16)) if m else None


def sections(layout):
    """Each input section of the layout: (name, address, size, file)"""
    pending = None
    for line in layout.splitlines():
        m = SECTION.match(line)
        if m:
            name, addr, size, path = m.groups()
        else:
            m = REST.match(line) if pending else None
            if m is None:
                m = NAME.match(line)
                pending = m.group(1) if m else None
                continue
            name = pending
            addr, size, path = m.groups()
        pending = None
        yield name, int(addr, 16), int(size, 16), path.strip()


def source(path, root):
    """The tree's source an object was compiled from, as src/..., or None
    for an object of NuttX's, nuttx-apps' or another tree's"""
    member = path[path.rfind("(") + 1:].rstrip(")") if path.endswith(")") \
        else os.path.basename(path)
    dotted = re.escape(root.replace("/", "."))
    m = re.match(r"^(.+?%s)%s\.src\.(.+?)(?:_\d+)?\.o$" % (SOURCES, dotted),
                 member)
    if m is None:
        return None
    return "src/%s/%s" % (m.group(2).replace(".", "/"), m.group(1))


def statics(text, root):
    """{source: [(size, section)]} of the tree's objects in internal RAM"""
    if "Linker script and memory map" not in text:
        raise ValueError("not a linker map")
    ram = region(text, REGION)
    if ram is None:
        raise ValueError("no %s in the map: not an ESP32-S3 build's" %
                         REGION)
    origin, length = ram
    layout = text.split("Linker script and memory map", 1)[1]
    found = {}
    for name, addr, size, path in sections(layout):
        src = source(path, root)
        if src is None:
            continue
        found.setdefault(src, [])
        if size and origin <= addr < origin + length:
            found[src].append((size, name))
    return found


def main(argv):
    if len(argv) not in (3, 4) or (len(argv) == 4 and
                                    not argv[3].isdigit()):
        print("usage: %s <nuttx.map> <pnut-os's root> [limit, bytes]" %
              argv[0], file=sys.stderr)
        return 2
    path = argv[1]
    root = os.path.realpath(argv[2]).rstrip("/")
    limit = int(argv[3]) if len(argv) == 4 else LIMIT
    try:
        with open(path, errors="replace") as f:
            found = statics(f.read(), root)
    except (OSError, ValueError) as e:
        print("ram-check: %s: %s" % (path, e), file=sys.stderr)
        return 2
    if not found:
        print("ram-check: %s: no pnut-os objects of %s in it: build the "
              "device here first (make tdeck-max)" % (path, root),
              file=sys.stderr)
        return 2

    sizes = {src: sum(s for s, _ in secs) for src, secs in found.items()}
    over = sorted((src for src in sizes if sizes[src] > limit),
                  key=lambda src: (-sizes[src], src))
    if not over:
        top = max(sizes, key=lambda src: (sizes[src], src))
        print("ram-check: no pnut-os object has more than %d bytes of "
              ".bss+.data in internal RAM (%s); all %d hold %d, the most "
              "%s, %d" % (limit, REGION, len(sizes), sum(sizes.values()),
                          top, sizes[top]))
        return 0

    print("ram-check: pnut-os objects with more than %d bytes of "
          ".bss+.data in internal RAM (%s), the kernel's heap's:" %
          (limit, REGION))
    for src in over:
        print("%8d  %s" % (sizes[src], src))
        for size, name in sorted(found[src], key=lambda s: (-s[0], s[1])):
            print("%18d  %s" % (size, name))
    print("A program's state goes on its heap (calloc() at start, in "
          "external RAM); a table never written, const (flash).")
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))

############################################################################
# pnut-os/tests/tools/test_programs_table.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""etc/pnut/programs, the programs' table (RFC 0007), against the source:
each module of a program that gives its modules log levels of their own
is one of its services (Settings refuses a setting's owner that the
caller's program does not run), each service of NxInit's is a program of
the table, and Service states has room for them all; each permission a
program has is one a method of an interface asks for.  That the table
loads within its limits is test_states' (programs_load)."""

import glob
import os
import re
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
MODULE = re.compile(r'module\.name\s*=\s*"([^"]+)"')


def read(*path):
    with open(os.path.join(ROOT, *path), encoding="utf-8") as f:
        return f.read()


def table():
    """The table: {program: [its services, and +its permissions]}"""
    programs = {}
    for line in read("etc", "pnut", "programs").splitlines():
        words = line.split("#", 1)[0].split()
        if words:
            programs[words[0]] = words[1:]
    return programs


def permissions():
    """The permissions the interfaces' methods name (proto/pnut)"""
    found = set()
    for path in glob.glob(os.path.join(ROOT, "proto", "pnut", "*.proto")):
        with open(path, encoding="utf-8") as f:
            found.update(re.findall(r'\(pnut\.permission\)\s*=\s*"([^"]+)"',
                                    f.read()))
    return found


def named(permission, known):
    """Whether the interfaces name it, by itself or as one of a family"""
    return permission in known or any(
        name.endswith(".*") and permission.startswith(name[:-1]) and
        permission != name[:-1] for name in known)


def leveled():
    """The programs whose modules have log levels: {program: its source}"""
    found = {}
    for main in sorted(glob.glob(os.path.join(ROOT, "src", "*", "main.c"))):
        with open(main, encoding="utf-8") as f:
            text = f.read()
        if re.search(r"\bconfig\.levels\s*=\s*true", text):
            name = re.search(r'\bconfig\.name\s*=\s*"([^"]+)"', text)
            found[name.group(1)] = os.path.dirname(main)
    return found


def modules(src):
    names = set()
    for path in glob.glob(os.path.join(src, "**", "*.c"), recursive=True):
        with open(path, encoding="utf-8") as f:
            names.update(MODULE.findall(f.read()))
    return names


class TestProgramsTable(unittest.TestCase):
    def test_modules_are_services(self):
        programs = table()
        found = leveled()
        self.assertIn("system", found)
        for program, src in found.items():
            with self.subTest(program=program):
                self.assertIn(program, programs)
                names = modules(src)
                self.assertTrue(names)
                self.assertEqual(sorted(names - set(programs[program])), [],
                                 "modules of %s not among its services in "
                                 "etc/pnut/programs" % program)

    def test_nxinit_services_are_programs(self):
        programs = table()
        services = re.findall(r"^service\s+(\S+)", read("etc", "init.d",
                                                        "pnut.rc"), re.M)
        self.assertIn("system", services)
        for service in services:
            with self.subTest(service=service):
                self.assertIn(service, programs)

        room = re.search(r"config PNUT_STATES_SERVICES\n(?:\t.*\n)*?"
                         r"\tdefault (\d+)", read("src", "system", "Kconfig"))
        self.assertLessEqual(len(services), int(room.group(1)))

    def test_permissions_are_the_interfaces(self):
        known = permissions()
        self.assertIn("radio.lora", known)
        for program, words in table().items():
            for word in words:
                if word.startswith("+"):
                    with self.subTest(program=program, permission=word):
                        self.assertTrue(named(word[1:], known))

    def test_a_family_names_its_own(self):
        self.assertTrue(named("messages.send.sms", {"messages.send.*"}))
        self.assertFalse(named("messages.send.", {"messages.send.*"}))
        self.assertFalse(named("messages.read", {"messages.send.*"}))
        self.assertFalse(named("messages.send.sms", {"messages.send"}))


if __name__ == "__main__":
    unittest.main()

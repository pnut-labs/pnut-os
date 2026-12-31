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
the table, and Service states has room for them all, and for the
connection of each part of a program that asks it who calls; each
permission a program has is one a method of an interface asks for.  That the table
loads within its limits is test_states' (programs_load)."""

import glob
import os
import re
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
MODULE = re.compile(r'module\.name\s*=\s*(?:"([^"]+)"|([A-Z]\w*)\s*;)')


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


def default(option):
    """The number an option of the system program is unless a target says
    another"""
    found = re.search(rf"config {option}\n(?:\t.*\n)*?\tdefault (\d+)",
                      read("src", "system", "Kconfig"))
    return int(found.group(1))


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


def constants():
    """The headers' names for a text: {name: the text}"""
    found = {}
    for path in glob.glob(os.path.join(ROOT, "src", "**", "*.h"),
                          recursive=True):
        with open(path, encoding="utf-8") as f:
            found.update(re.findall(r'^#define\s+(\w+)\s+"([^"]*)"$',
                                    f.read(), re.M))
    return found


def modules(src):
    """The modules' names; one behind a constant that no header has stays
    the constant's, which is no service"""
    names = set()
    known = constants()
    for path in glob.glob(os.path.join(src, "**", "*.c"), recursive=True):
        with open(path, encoding="utf-8") as f:
            for name, constant in MODULE.findall(f.read()):
                names.add(name or known.get(constant, constant))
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

        self.assertLessEqual(len(services), default("PNUT_STATES_SERVICES"))

    def test_service_states_takes_its_clients(self):
        """One more than there are: a client that starts again comes back
        before its old connection is seen closed"""
        clients = 0
        for path in glob.glob(os.path.join(ROOT, "src", "**", "*.c"),
                              recursive=True):
            with open(path, encoding="utf-8") as f:
                clients += f.read().count("pnut_services_connect(")
        self.assertGreater(clients, 5)
        self.assertLess(clients, default("PNUT_STATES_CONNS"))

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

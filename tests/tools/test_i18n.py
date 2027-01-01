############################################################################
# pnut-os/tests/tools/test_i18n.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""tools/i18n.py: the marked strings found in C, a catalogue checked
against them, and compiled as GNU gettext's .mo, which NuttX's gettext
reads (binary search over originals sorted bytewise); and the Makefile's
list of the catalogues."""

import glob
import importlib.machinery
import importlib.util
import os
import re
import struct
import tempfile
import tomllib
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
_loader = importlib.machinery.SourceFileLoader(
    "i18n", os.path.join(HERE, "..", "..", "tools", "i18n.py"))
_spec = importlib.util.spec_from_loader("i18n", _loader)
i18n = importlib.util.module_from_spec(_spec)
_loader.exec_module(i18n)

C_SOURCE = r'''
#define UI_T_CANCEL  N_("Cancel")
#define UI_T_OPENING N_("Opening %s\xe2\x80\xa6")
static const char *x = _("Say \"hi\"" " twice");
/* _("not a string in a comment") */
n = NG_("%d message", "%d messages", count);
m = C_("month-short", "Nov");
static const char *const g_days[] = { NC_("weekday-short", "Sun") };
#define UI_T_APPS(n)  NG_("%u app", \
                          "%u apps", n)
s = "_(\"in a string\")";
'''


def read_mo(data):
    """The entries of a .mo, {original: translation}, checking order"""
    magic, rev, n, o, t, hsize, hoff = struct.unpack("<7I", data[:28])
    assert magic == 0x950412DE and rev == 0
    out = {}
    last = None
    for i in range(n):
        ol, oo = struct.unpack("<2I", data[o + 8 * i:o + 8 * i + 8])
        tl, to = struct.unpack("<2I", data[t + 8 * i:t + 8 * i + 8])
        orig = data[oo:oo + ol]
        assert data[oo + ol] == 0 and data[to + tl] == 0
        if last is not None:
            assert last.split(b"\0")[0] < orig.split(b"\0")[0]
        last = orig
        out[orig] = data[to:to + tl]
    return out


class Extract(unittest.TestCase):
    def test_marks(self):
        found = i18n.extract_text(C_SOURCE, "x.c")
        keys = [(e.context, e.msgid, e.plural) for e in found]
        self.assertIn((None, "Cancel", None), keys)
        self.assertIn((None, "Opening %s…", None), keys)
        self.assertIn((None, 'Say "hi" twice', None), keys)
        self.assertIn((None, "%d message", "%d messages"), keys)
        self.assertIn(("month-short", "Nov", None), keys)
        self.assertIn(("weekday-short", "Sun", None), keys)
        self.assertIn((None, "%u app", "%u apps"), keys)
        self.assertNotIn((None, "not a string in a comment", None), keys)
        self.assertNotIn((None, '"in a string"', None), keys)

    def test_half_a_mark(self):
        with self.assertRaises(ValueError):
            i18n.extract_text('n = NG_("%u app", count);', "x.c")
        with self.assertRaises(ValueError):
            i18n.extract_text('m = C_("month-short");', "x.c")


class Manifest(unittest.TestCase):
    """An app's name, the reasons for its permissions, and the names and
    descriptions of its notification channels, in its manifest beside its
    sources: strings of its catalogue, which the system shows."""

    TOML = '''
id = "org.example.forecast"
name = "Forecast"

[internet]
reasons = ["fetching the forecast", "finding a place by name"]
hosts = ["api.example.com"]

[location]
approximate = ["the forecast where you are"]
precise = ["the forecast at your height"]

[notifications]
reasons = ["storm warnings"]

[[channels]]
id = "storms"
name = "Storms"
description = "The day before one"
level = "notification_level_normal"

[[channels]]
id = "frost"
name = "Frost"
level = "notification_level_quiet"
'''

    def test_strings(self):
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "manifest.toml"), "w",
                      encoding="utf-8") as f:
                f.write(self.TOML)
            with open(os.path.join(d, "main.c"), "w",
                      encoding="utf-8") as f:
                f.write('s = _("storm warnings");\nt = _("Hours");\n')
            with open(os.path.join(d, "other.toml"), "w",
                      encoding="utf-8") as f:
                f.write("not a manifest")
            found = i18n.extract([d])
            self.assertEqual({e.msgid for e in found},
                             {"Forecast", "fetching the forecast",
                              "finding a place by name",
                              "the forecast where you are",
                              "the forecast at your height",
                              "storm warnings", "Storms",
                              "The day before one", "Frost", "Hours"})
            po = os.path.join(d, "pl.po")
            i18n.update_po(po, found)
            missing, stale = i18n.check_po(po, found)
            self.assertEqual(len(missing), 10)
            self.assertEqual(stale, [])

    def test_long_name(self):
        """An app's name has 32 bytes, as a manifest's, translated too: the
        system cuts what is longer.  Bytes, not letters; the name alone,
        whether the app's own code has the same string or not."""
        name = "Prognoza na najbliższy tydzień"
        self.assertEqual((len(name), len(name.encode())), (30, 32))
        for code in ('t = _("Forecast");\n', ""):
            with self.subTest(code=code), \
                    tempfile.TemporaryDirectory() as d:
                with open(os.path.join(d, "a.c"), "w",
                          encoding="utf-8") as f:
                    f.write(code)
                with open(os.path.join(d, "manifest.toml"), "w",
                          encoding="utf-8") as f:
                    f.write(self.TOML)
                found = i18n.extract([d])
                po = os.path.join(d, "pl.po")

                def long_names(translation):
                    with open(po, "w", encoding="utf-8") as f:
                        f.write('msgid "Forecast"\n'
                                f'msgstr "{translation}"\n\n'
                                'msgid "storm warnings"\n'
                                f'msgstr "{translation}"\n')
                    return i18n.long_names(po, found)

                self.assertEqual(long_names(name + "!"), ["Forecast"])
                self.assertEqual(long_names(name), [])
                self.assertEqual(long_names(""), [])

    def test_none(self):
        self.assertEqual(i18n.extract_manifest('id = "org.example.a"', "m"),
                         [])


class Domains(unittest.TestCase):
    """The Makefile's I18N_DOMAINS, the catalogues that `make po` writes,
    `make test` checks and `make packs` builds."""

    def setUp(self):
        """The sources of each catalogue, by its domain; each app's folder
        and id"""
        with open(os.path.join(ROOT, "Makefile"), encoding="utf-8") as f:
            makefile = f.read().replace("\\\n", " ")
        common = re.search(r"^I18N_COMMON\s*:=\s*(\S+)$", makefile,
                           re.MULTILINE).group(1)
        self.domains = {
            name: paths.replace("$(I18N_COMMON)", common).split(",")
            for value in re.findall(r"^I18N_DOMAINS\s*[:+]?=(.*)$", makefile,
                                    re.MULTILINE)
            for name, paths in (d.split(":", 1) for d in value.split())}
        self.apps = {}
        for path in sorted(glob.glob(os.path.join(ROOT, "src", "apps", "*",
                                                  "manifest.toml"))):
            with open(path, "rb") as f:
                self.apps[os.path.relpath(os.path.dirname(path),
                                          ROOT)] = tomllib.load(f)["id"]
        self.assertTrue(self.apps)

    def test_every_app(self):
        """Each app of the tree has its catalogue there, by its id, from its
        folder: one left out would show its name, its reasons and its
        channels in English, and no check would say so."""
        for folder, app in self.apps.items():
            with self.subTest(folder=folder):
                self.assertIn(folder, self.domains.get(app, []),
                              f"{app} is not in the Makefile's "
                              "I18N_DOMAINS")

    def test_common(self):
        """A file of src/apps/common that an app builds (its Makefile's
        CSRCS) and that has strings is in the app's catalogue too: its
        strings are looked up in the domain of the app that says them, and
        would show in English there."""
        said = 0
        for folder, app in self.apps.items():
            with open(os.path.join(ROOT, folder, "Makefile"),
                      encoding="utf-8") as f:
                names = re.findall(r"[\w-]+\.c", " ".join(
                    re.findall(r"^CSRCS\s*\+?=(.*)$", f.read(),
                               re.MULTILINE)))
            for name in names:
                path = f"src/apps/common/{name}"
                if (not os.path.exists(os.path.join(ROOT, path)) or
                        not i18n.extract([os.path.join(ROOT, path)])):
                    continue
                said += 1
                with self.subTest(app=app, path=path):
                    self.assertIn(path, self.domains.get(app, []),
                                  f"{path} is not in {app}'s sources in "
                                  "the Makefile's I18N_DOMAINS")
        self.assertTrue(said)


class Compile(unittest.TestCase):
    PO = r'''msgid ""
msgstr ""
"Content-Type: text/plain; charset=UTF-8\n"
"Plural-Forms: nplurals=3; plural=(n==1 ? 0 : n%10>=2 && n%10<=4 && (n%100<10 || n%100>=20) ? 1 : 2);\n"

msgid "Cancel"
msgstr "Anuluj"

msgctxt "month-short"
msgid "Nov"
msgstr "lis"

msgid "%d message"
msgid_plural "%d messages"
msgstr[0] "%d wiadomość"
msgstr[1] "%d wiadomości"
msgstr[2] "%d wiadomości"

msgid "Untranslated"
msgstr ""

msgid "%u of 4"
msgstr "%s z 4"

msgid "%u app"
msgid_plural "%u apps"
msgstr[0] "%u aplikacja"
msgstr[1] "%u aplikacje"

msgctxt "stamp-time"
msgid "%d %s %02d:%02d"
msgstr "%d %s, %02d:%02d"
'''

    def test_mo(self):
        with tempfile.TemporaryDirectory() as d:
            po = os.path.join(d, "pl.po")
            mo = os.path.join(d, "pl.mo")
            with open(po, "w", encoding="utf-8") as f:
                f.write(self.PO)
            i18n.compile_po(po, mo)
            with open(mo, "rb") as f:
                entries = read_mo(f.read())
        self.assertEqual(entries[b"Cancel"], "Anuluj".encode())
        self.assertEqual(entries[b"month-short\x04Nov"], b"lis")
        self.assertEqual(entries[b"%d message\0%d messages"],
                         "%d wiadomość\0%d wiadomości\0%d wiadomości"
                         .encode())
        self.assertIn(b"nplurals=3", entries[b""])
        self.assertNotIn(b"Untranslated", entries)
        self.assertNotIn(b"%u of 4", entries)       # %s for %u: English
        # Two forms where the header says three: left out, so that only
        # this string shows in English (the device refuses a pack with it)
        self.assertNotIn(b"%u app\0%u apps", entries)
        self.assertEqual(entries[b"stamp-time\x04%d %s %02d:%02d"],
                         b"%d %s, %02d:%02d")

    def test_formats(self):
        self.assertTrue(i18n.same_format("%d %s", "%d %s"))
        self.assertTrue(i18n.same_format("%d%%", "%d %%"))
        self.assertTrue(i18n.same_format("no format", "aucun"))
        self.assertFalse(i18n.same_format("%u of 4", "%s z 4"))
        self.assertFalse(i18n.same_format("%d %s", "%s %d"))
        self.assertFalse(i18n.same_format("%s", "%s %s"))
        self.assertTrue(i18n.same_format("%02d:%02d", "%02d.%02d"))


# Translations the device's printf (NuttX's lib_libvsprintf.c) reads
# otherwise than their English, a check reading a format by a grammar of
# its own would take; tests/unit/test_language.c has the same
MISREAD = [
    ("%s", "%y%s"),                 # An unknown conversion: an int
    ("%s", "%5%%s"),                # "%5%" too: "%%" alone is text
    ("%s", "%-%%s"),
    ("%d %s", "%S%d %s"),           # %S is %s: a string
    ("%d", "%F%d"),                 # %F a double
    ("%s", "%lhd%s"),               # Modifiers in another order
    ("%s", "%l5d%s"),               # A width after them: a conversion
    ("%d", "%5-d%d"),               # A flag after the width: too
    ("%s", "%**d%s"),               # Two stars, two ints
    ("%lld %s", "%'lld %s"),        # "'" a conversion, of an int
    ("%d", "%.5.d%d"),              # A second ".": printf stops there
    ("%s", "%s%"),                  # A format ending in a conversion:
    ("%s", "%s%l"),                 # printf reads past its end
    ("%p", "%pV"),                  # The argument read as a va_format
    ("%n", "%n"),                   # Unknown to printf, though both
    # And what makes printf run on: an integer's width past 255 (its pad
    # counted in a char, it loops forever), a double's precision of 255
    # (its digits counted in a char up to one more), a number after a
    # star (the star's value times ten), a precision of a billion zeros
    ("%d", "%256d"),
    ("%e", "%.255e"),
    ("%*d", "%*5d"),
    ("%d", "%.999999999d"),
]


class Formats(unittest.TestCase):
    def test_misread(self):
        for english, translated in MISREAD:
            with self.subTest(english=english, translated=translated):
                self.assertFalse(i18n.same_format(english, translated))

    def test_as_printf_reads(self):
        """Each argument's class, as the device's printf reads it: the
        modifiers as it combines them (a second h or l after the other
        makes it a char's or a long long's), a size's alone"""
        c = i18n.conversions
        self.assertEqual(c("%d%%, %s"), ["int", "string"])
        self.assertEqual(c("%-+ #08.3ld %lu"), ["long", "long"])
        self.assertEqual(c("%*.*f %E"), ["*", "*", "double", "double"])
        self.assertEqual(c("%zu %td"), ["size", "size"])
        self.assertEqual(c("%hhu %hd %c %x %o"), ["int"] * 5)
        self.assertEqual(c("%jd %lld %hhld"), ["long long"] * 3)
        self.assertEqual(c("%Lu"), ["long"])
        self.assertEqual(c("%llhd"), ["int"])
        self.assertEqual(c("%p %S"), ["pointer", "string"])
        self.assertEqual(c("100%%"), [])
        for refused in ("%", "%l", "%5%", "%y", "%n", "%1$s", "%zld",
                        "%pB", "%ps", "%..d", "%-5-d", "%hh5d"):
            with self.subTest(refused=refused):
                self.assertIsNone(c(refused))


class Plurals(unittest.TestCase):
    """gettext finds a plural by its first original alone, the code's
    singular: each form takes that one's arguments, whatever the second
    original says, and the code's plural takes the same"""

    def test_forms_as_the_key(self):
        bad = [
            # A singular in the code, keyed as a plural
            i18n.PoEntry(None, "Opening %s…", "%d", ["%d", "x", "y"]),
            # A plural's second original made to fit its forms
            i18n.PoEntry(None, "%u new", "%s%s%s", ["%s%s%s"] * 3),
            # A form leaving its number out
            i18n.PoEntry(None, "%lu message", "%lu messages",
                         ["jedna wiadomość", "%lu wiadomości",
                          "%lu wiadomości"]),
        ]
        for e in bad:
            with self.subTest(msgid=e.msgid):
                self.assertTrue(i18n.entry_formats(e))
        good = i18n.PoEntry(None, "%u app", "%u apps",
                            ["%u aplikacja", "%u aplikacje", "%u aplikacji"])
        self.assertEqual(i18n.entry_formats(good), [])

    def test_english_pair(self):
        for src in ('n = NG_("One app", "%u apps", n);',
                    'n = NG_("%u app", "%lu apps", n);',
                    'n = NG_("%u app", "%u apps %s", n, s);'):
            with self.subTest(src=src):
                with self.assertRaises(ValueError):
                    i18n.extract_text(src, "x.c")


class Check(unittest.TestCase):
    def test_missing_and_stale(self):
        with tempfile.TemporaryDirectory() as d:
            po = os.path.join(d, "pl.po")
            with open(po, "w", encoding="utf-8") as f:
                f.write('msgid ""\nmsgstr ""\n\n'
                        'msgid "Cancel"\nmsgstr "Anuluj"\n\n'
                        'msgid "Gone"\nmsgstr "Nie ma"\n\n'
                        'msgid "Opening %s…"\nmsgstr ""\n')
            found = i18n.extract_text(C_SOURCE, "x.c")
            missing, stale = i18n.check_po(po, found)
        self.assertIn((None, "Opening %s…"), missing)
        self.assertIn((None, 'Say "hi" twice'), missing)
        self.assertNotIn((None, "Cancel"), missing)
        self.assertEqual(stale, [(None, "Gone")])

    def test_update_keeps_translations(self):
        with tempfile.TemporaryDirectory() as d:
            po = os.path.join(d, "pl.po")
            with open(po, "w", encoding="utf-8") as f:
                f.write('msgid ""\nmsgstr ""\n'
                        '"Plural-Forms: nplurals=3; plural=0;\\n"\n\n'
                        'msgid "Cancel"\nmsgstr "Anuluj"\n')
            found = i18n.extract_text(C_SOURCE, "x.c")
            i18n.update_po(po, found)
            missing, stale = i18n.check_po(po, found)
            with open(po, encoding="utf-8") as f:
                text = f.read()
        self.assertIn('msgstr "Anuluj"', text)
        self.assertIn("nplurals=3", text)
        self.assertIn('msgid_plural "%d messages"', text)
        self.assertIn('msgstr[2] ""', text)
        self.assertIn("#: x.c\n", text)          # Files, not lines: no
        self.assertNotIn("#: x.c:", text)         # churn at every edit
        self.assertEqual(stale, [])
        self.assertIn((None, "Nov"), [(None, m) for c, m in missing
                                       if c == "month-short"])


if __name__ == "__main__":
    unittest.main()

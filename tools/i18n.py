#!/usr/bin/env python3
############################################################################
# pnut-os/tools/i18n.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""Translations (RFC 0017): the strings marked in C, catalogues kept up to
date with them, and compiled for gettext.

    i18n.py update  <lang.po> <source or folder>...
    i18n.py check   <lang.po> <source or folder>...
    i18n.py compile <lang.po> <out.mo>

The marks: _("text"), N_("text") (marked, translated where it is used),
NG_("one", "many", n) (a plural: both take the same printf arguments,
as gettext finds either by the first), C_("context", "text") (a text in a
context, as a date's pattern), NC_("context", "text") (one kept in a
table, as month and weekday names).  A string's literals next to each
other join, and C's escapes (\\xNN for UTF-8 among them) are read as C
reads them.

An app's manifest.toml beside its sources gives strings too, unmarked: the
app's name, the reasons for its permissions, and the names and descriptions
of its notification channels, which the system shows from the app's own
catalogue (RFC 0008, RFC 0020).

update writes every marked string into the catalogue, keeping what is
translated and the header's Plural-Forms, and moves strings no longer
marked to the end as obsolete (#~).  check names the strings without a
translation and the ones no longer marked, and fails for either.
check also names translations taking other arguments than the English
(printf's conversions), and compile leaves them out, as a wrong one
would read the wrong argument; and an app's name longer, translated, than a
manifest's may be, which the system would cut.

compile writes GNU gettext's .mo: the originals sorted bytewise, as NuttX's
gettext looks them up by binary search; a context before its text with
\\004, a plural's forms after \\0; untranslated strings left out, so the
English text shows.  No gettext tools are needed (none are in CI).
"""

import os
import re
import struct
import sys
import tomllib
from dataclasses import dataclass, field

MARKS = {"_": 1, "N_": 1, "NG_": 2, "C_": 2, "NC_": 2}
SOURCES = (".c", ".h")

# An app's manifest, where its permissions' reasons are in it
# (tools/app-manifest checks them), and a notification channel's texts; the
# most bytes of the app's name (RFC 0008; its max_size in
# proto/pnut/manifest.proto, less the NUL), which the system keeps its
# translation to (src/ui/app.c)

MANIFEST = "manifest.toml"
REASONS = (("internet", "reasons"), ("location", "approximate"),
           ("location", "precise"), ("notifications", "reasons"))
CHANNEL = ("name", "description")
NAME_MAX = 32


@dataclass
class Entry:
    """A marked string: its context, text and plural, where it is; whether
    it is an app's name"""
    context: object
    msgid: str
    plural: object = None
    refs: list = field(default_factory=list)
    name: bool = False


@dataclass
class PoEntry:
    """A catalogue's entry"""
    context: object
    msgid: str
    plural: object
    strs: list
    obsolete: bool = False


# C ########################################################################

def c_literal(text, i):
    """The bytes of the string literal starting at text[i] ('"'), and the
    index after it"""
    out = bytearray()
    i += 1
    while text[i] != '"':
        c = text[i]
        if c == "\\":
            n = text[i + 1]
            if n == "x":
                j = i + 2
                while j < len(text) and text[j] in "0123456789abcdefABCDEF":
                    j += 1
                out.append(int(text[i + 2:j], 16) & 0xFF)
                i = j
                continue
            if n in "01234567":
                j = i + 1
                while j < i + 4 and text[j] in "01234567":
                    j += 1
                out.append(int(text[i + 1:j], 8) & 0xFF)
                i = j
                continue
            out += {"n": b"\n", "t": b"\t", "r": b"\r", "0": b"\0",
                    "a": b"\a", "\\": b"\\", '"': b'"', "'": b"'",
                    "?": b"?"}.get(n, n.encode())
            i += 2
            continue
        out += c.encode()
        i += 1
    return bytes(out), i + 1


def skip_space(text, i):
    """Past white space, comments and a macro's line continuations"""
    while i < len(text):
        if text[i].isspace():
            i += 1
        elif text.startswith("\\\n", i):
            i += 2
        elif text.startswith("/*", i):
            end = text.find("*/", i + 2)
            i = len(text) if end < 0 else end + 2
        elif text.startswith("//", i):
            end = text.find("\n", i)
            i = len(text) if end < 0 else end + 1
        else:
            break
    return i


def joined(text, i):
    """Literals next to each other, joined: (str, index after), or None"""
    out = b""
    i = skip_space(text, i)
    if i >= len(text) or text[i] != '"':
        return None, i
    while i < len(text) and text[i] == '"':
        part, i = c_literal(text, i)
        out += part
        i = skip_space(text, i)
    return out.decode("utf-8"), i


def extract_text(text, name):
    """The strings marked in C source text"""
    found = []
    i = 0
    line = 1
    while i < len(text):
        c = text[i]
        if c == "\n":
            line += 1
            i += 1
        elif text.startswith("/*", i) or text.startswith("//", i):
            j = skip_space(text, i)
            line += text.count("\n", i, j)
            i = j
        elif c == '"':
            _, j = c_literal(text, i)
            i = j
        elif c == "'":
            j = i + 1
            while text[j] != "'":
                j += 2 if text[j] == "\\" else 1
            i = j + 1
        elif c.isalpha() or c == "_":
            j = i
            while j < len(text) and (text[j].isalnum() or text[j] == "_"):
                j += 1
            word = text[i:j]
            k = skip_space(text, j)
            if word in MARKS and k < len(text) and text[k] == "(":
                first, k = joined(text, k + 1)
                second = None
                if first is not None and MARKS[word] == 2:
                    k = skip_space(text, k)
                    if k < len(text) and text[k] == ",":
                        second, k = joined(text, k + 1)
                if first is not None and MARKS[word] == 2 and second is None:
                    raise ValueError(f"{name}:{line}: {word}() without "
                                     "its second string")
                if (word == "NG_" and first is not None and
                        not same_format(first, second)):
                    raise ValueError(f"{name}:{line}: NG_()'s plural "
                                     "takes other printf arguments than "
                                     "its singular (gettext finds both "
                                     "by the singular)")
                if first is not None:
                    if word in ("C_", "NC_") and second is not None:
                        found.append(Entry(first, second, None,
                                           [f"{name}:{line}"]))
                    elif word == "NG_" and second is not None:
                        found.append(Entry(None, first, second,
                                           [f"{name}:{line}"]))
                    elif MARKS[word] == 1:
                        found.append(Entry(None, first, None,
                                           [f"{name}:{line}"]))
            i = j
        else:
            i += 1
    return found


def extract_manifest(text, name):
    """The app's name, the reasons and the channels in its manifest"""
    toml = tomllib.loads(text)
    ref = f"{name}:1"
    found = [Entry(None, reason, None, [ref])
             for table, key in REASONS
             for reason in toml.get(table, {}).get(key, [])]
    found += [Entry(None, channel[key], None, [ref])
              for channel in toml.get("channels", [])
              for key in CHANNEL if channel.get(key)]
    if toml.get("name"):
        found.insert(0, Entry(None, toml["name"], None, [ref], True))
    return found


def sources(paths):
    """Files under the paths given, C and manifests, in a stable order"""
    out = []
    for p in paths:
        if os.path.isdir(p):
            for root, dirs, files in os.walk(p):
                dirs.sort()
                out += [os.path.join(root, f) for f in sorted(files)
                        if f.endswith(SOURCES) or f == MANIFEST]
        else:
            out.append(p)
    return out


def extract(paths):
    """The strings of the sources, one entry each, in order"""
    merged = {}
    for path in sources(paths):
        find = (extract_manifest if os.path.basename(path) == MANIFEST
                else extract_text)
        with open(path, encoding="utf-8") as f:
            for e in find(f.read(), os.path.relpath(path)):
                key = (e.context, e.msgid)
                if key in merged:
                    merged[key].refs += e.refs
                    merged[key].plural = merged[key].plural or e.plural
                    merged[key].name |= e.name
                else:
                    merged[key] = e
    return list(merged.values())


# PO #######################################################################

def po_unescape(s):
    out = []
    i = 0
    while i < len(s):
        if s[i] == "\\" and i + 1 < len(s):
            out.append({"n": "\n", "t": "\t", '"': '"', "\\": "\\"}
                       .get(s[i + 1], s[i + 1]))
            i += 2
        else:
            out.append(s[i])
            i += 1
    return "".join(out)


def po_escape(s):
    return (s.replace("\\", "\\\\").replace('"', '\\"')
            .replace("\n", "\\n").replace("\t", "\\t"))


def read_po(path):
    """A catalogue's entries, the header first (msgid "")"""
    entries = []
    cur = None
    last = None

    def finish():
        if cur is not None and cur.get("msgid") is not None:
            strs = [cur["strs"][k] for k in sorted(cur["strs"])]
            entries.append(PoEntry(cur.get("msgctxt"), cur["msgid"],
                                   cur.get("msgid_plural"), strs,
                                   cur.get("obsolete", False)))

    with open(path, encoding="utf-8") as f:
        lines = f.read().split("\n")
    for raw in lines + [""]:
        obsolete = raw.startswith("#~")
        text = raw[2:].strip() if obsolete else raw.strip()
        if not text or (text.startswith("#") and not obsolete):
            if not text:
                finish()
                cur, last = None, None
            continue
        m = re.match(r'^(msgctxt|msgid_plural|msgid|msgstr(?:\[(\d+)\])?)'
                     r'\s+"(.*)"$', text)
        if m:
            if cur is None:
                cur = {"strs": {}, "obsolete": obsolete}
            kw, n, value = m.group(1), m.group(2), po_unescape(m.group(3))
            if kw.startswith("msgstr"):
                last = ("str", int(n) if n is not None else 0)
                cur["strs"][last[1]] = value
            else:
                if kw == "msgid" and "msgid" in cur:
                    finish()
                    cur = {"strs": {}, "obsolete": obsolete}
                last = ("kw", kw)
                cur[kw] = value
        elif text.startswith('"') and cur is not None and last is not None:
            value = po_unescape(text[1:-1])
            if last[0] == "str":
                cur["strs"][last[1]] += value
            else:
                cur[last[1]] += value
    return entries


def nplurals(header):
    m = re.search(r"nplurals\s*=\s*(\d+)", header)
    return int(m.group(1)) if m else 2


def write_po(path, header, entries, obsolete):
    """A catalogue: the header, the entries, the obsolete ones at the end"""
    def block(e, prefix=""):
        out = []
        if e.context is not None:
            out.append(f'{prefix}msgctxt "{po_escape(e.context)}"')
        out.append(f'{prefix}msgid "{po_escape(e.msgid)}"')
        if e.plural is not None:
            out.append(f'{prefix}msgid_plural "{po_escape(e.plural)}"')
            for i, s in enumerate(e.strs):
                out.append(f'{prefix}msgstr[{i}] "{po_escape(s)}"')
        else:
            out.append(f'{prefix}msgstr "{po_escape(e.strs[0])}"')
        return out

    lines = ['msgid ""', 'msgstr ""']
    for part in header.split("\n"):
        if part:
            lines.append(f'"{po_escape(part)}\\n"')
    for e, refs in entries:
        lines.append("")
        for ref in dict.fromkeys(r.split(":")[0] for r in refs):
            lines.append(f"#: {ref}")       # Files alone: no churn
        lines += block(e)
    for e in obsolete:
        lines.append("")
        lines += block(e, "#~ ")
    with open(path + ".tmp", "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    os.replace(path + ".tmp", path)


def update_po(path, found):
    """The catalogue with every string found, its translations kept"""
    old = read_po(path) if os.path.exists(path) else []
    header = next((e.strs[0] for e in old
                   if e.msgid == "" and e.context is None),
                  "Content-Type: text/plain; charset=UTF-8\n")
    forms = nplurals(header)
    have = {(e.context, e.msgid): e for e in old
            if e.msgid != "" or e.context is not None}
    entries = []
    for f in found:
        e = have.pop((f.context, f.msgid), None)
        if f.plural is not None:
            strs = list(e.strs) if e and e.plural is not None else []
            strs = (strs + [""] * forms)[:forms]
        else:
            strs = [e.strs[0] if e and e.plural is None else ""]
        entries.append((PoEntry(f.context, f.msgid, f.plural, strs),
                        f.refs))
    obsolete = [e for e in have.values() if any(e.strs)]
    write_po(path, header, entries, obsolete)


def check_po(path, found):
    """(missing, stale): strings without a translation, and translations of
    strings no longer marked, as (context, msgid)"""
    entries = [e for e in read_po(path)
               if not e.obsolete and (e.msgid != "" or e.context)]
    have = {(e.context, e.msgid): e for e in entries}
    keys = {(f.context, f.msgid) for f in found}
    missing = [(f.context, f.msgid) for f in found
               if (f.context, f.msgid) not in have or
               not all(have[(f.context, f.msgid)].strs)]
    stale = [k for k in have if k not in keys]
    return missing, stale


def long_names(path, found):
    """The apps' names among the strings found whose translation is longer
    than a manifest's name may be"""
    names = {f.msgid for f in found if f.name}
    return [e.msgid for e in read_po(path)
            if not e.obsolete and e.context is None and e.msgid in names and
            any(len(s.encode()) > NAME_MAX for s in e.strs)]


# Formats ##################################################################

def conversions(text):
    """A printf format's arguments, each one's class as the device's
    printf (NuttX's lib_libvsprintf.c) reads it: "int" (d i u o x X c, of
    a short or a char's too), "long", "long long", "size" (z t),
    "double", "pointer", "string", "*" (a width or precision's int).
    None for a format it would read other arguments for than a format's
    grammar says, or none to be trusted; src/lib/language.c reads packs
    on the device the same way.

    After a "%" ("%%" alone is text): flags while no width, precision or
    modifier came; digits, "*" and "." while no modifier came, a second
    "." where printf stops; modifiers in any number, l and L, z and t
    the same, h, and j a long long's, the same twice making it a long
    long's or a char's.  Then any other character is the conversion, and
    printf takes an argument for it: one it does not know, the format's
    end there, a size's modifier with another, a "%p" followed by B, V, S
    or s (CONFIG_LIBC_PRINT_EXTENSION), and "%1$s" (numbered arguments
    are off) are refused.  So is what makes printf run on: a width or
    precision written past 254 (an integer's pad, a double's digits up
    to one past the precision, are counted in a char), a digit after a
    "*" (the star's value times ten)."""
    out = []
    i = 0
    n = len(text)
    while i < n:
        c = text[i]
        i += 1
        if c != "%":
            continue
        if i < n and text[i] == "%":
            i += 1
            continue
        width = prec = long_ = short = twice = size = starred = False
        mods = num = 0
        conv = None
        while i < n:
            c = text[i]
            i += 1
            length = long_ or short or twice
            if not (width or prec or length) and c in "0+ -#":
                continue
            if not length:
                if c in "0123456789*":
                    if not prec:
                        width = True
                    if c == "*":
                        starred = True
                        out.append("*")
                        continue
                    num = 10 * num + int(c)
                    if starred or num > 254:
                        return None
                    continue
                if c == ".":
                    if prec:
                        return None
                    prec, starred, num = True, False, 0
                    continue
            if c in "zt":
                size = True
                c = "l"
            if c == "j":
                long_, twice, short = True, True, False
            elif c in "lL":
                if long_:
                    twice = True
                long_, short = True, False
            elif c == "h":
                if short:
                    twice = True
                short, long_ = True, False
            else:
                conv = c
                break
            mods += 1
        c = conv
        if c is None:
            return None
        if c == "p":
            if i < n and text[i] in "BVSs":
                return None
            out.append("pointer")
        elif c in "efgEFG":
            out.append("double")
        elif c in "sS":
            out.append("string")
        elif c == "c":
            out.append("int")
        elif c not in "diouxX":
            return None
        elif size:
            if mods != 1:
                return None
            out.append("size")
        else:
            out.append("int" if not long_ else
                       "long long" if twice else "long")
    return out


def same_format(english, translated):
    """A translation takes the arguments its English takes, all of them,
    in order"""
    a, b = conversions(english), conversions(translated)
    return a is not None and a == b


def entry_formats(e):
    """An entry's translations whose arguments differ from its English's:
    each form of a plural compared with its msgid, the key gettext finds
    it by (its msgid_plural, a catalogue's own, is not trusted)"""
    strs = e.strs if e.plural is not None else e.strs[:1]
    return [s for s in strs if s and not same_format(e.msgid, s)]


def bad_formats(path):
    """(context, msgid) of the catalogue's entries with a translation
    taking other arguments than its English"""
    return [(e.context, e.msgid) for e in read_po(path)
            if not e.obsolete and e.msgid != "" and entry_formats(e)]


# MO #######################################################################

def compile_po(path, out):
    """GNU gettext's .mo of a catalogue (little-endian, no hash table)"""
    pairs = []
    entries = read_po(path)
    header = next((e.strs[0] for e in entries
                   if e.msgid == "" and e.context is None and not e.obsolete),
                  "")
    forms = nplurals(header)
    for e in entries:
        if e.obsolete:
            continue
        if e.msgid == "" and e.context is None:
            pairs.append((b"", e.strs[0].encode()))
            continue
        if not e.strs or not all(e.strs) or entry_formats(e):
            continue                    # Untranslated: English shows
        if e.plural is not None and len(e.strs) != forms:
            continue                    # The device would refuse the pack
        key = e.msgid.encode()
        if e.context is not None:
            key = e.context.encode() + b"\x04" + key
        if e.plural is not None:
            key += b"\0" + e.plural.encode()
        pairs.append((key, b"\0".join(s.encode() for s in e.strs)))

    pairs.sort(key=lambda p: p[0].split(b"\0")[0])
    n = len(pairs)
    head = 28
    otab = head
    ttab = otab + 8 * n
    data = head + 16 * n
    blob = bytearray()
    olist = []
    tlist = []
    for key, _ in pairs:
        olist.append((len(key), data + len(blob)))
        blob += key + b"\0"
    for _, value in pairs:
        tlist.append((len(value), data + len(blob)))
        blob += value + b"\0"

    mo = bytearray(struct.pack("<7I", 0x950412DE, 0, n, otab, ttab, 0,
                               data))
    for length, offset in olist:
        mo += struct.pack("<2I", length, offset)
    for length, offset in tlist:
        mo += struct.pack("<2I", length, offset)
    mo += blob
    with open(out + ".tmp", "wb") as f:
        f.write(mo)
    os.replace(out + ".tmp", out)


# The command ##############################################################

def main(argv):
    if len(argv) < 3 or argv[1] not in ("update", "check", "compile"):
        sys.exit(__doc__.split("\n\n")[1])
    what, po = argv[1], argv[2]
    if what == "compile":
        if len(argv) != 4:
            sys.exit("usage: i18n.py compile <lang.po> <out.mo>")
        compile_po(po, argv[3])
        return
    found = extract(argv[3:])
    if what == "update":
        update_po(po, found)
        return
    missing, stale = check_po(po, found)
    long = long_names(po, found)
    bad = bad_formats(po)
    for context, msgid in bad:
        why = ("arguments differ from the English's"
               if conversions(msgid) is not None else
               "the English is no format the device's printf reads")
        print(f"{po}: {why}: {msgid!r}"
              + (f" ({context})" if context else ""))
    for context, msgid in missing:
        print(f"{po}: not translated: {msgid!r}"
              + (f" ({context})" if context else ""))
    for context, msgid in stale:
        print(f"{po}: no longer marked: {msgid!r}"
              + (f" ({context})" if context else ""))
    for msgid in long:
        print(f"{po}: an app's name of more than {NAME_MAX} bytes: "
              f"{msgid!r}")
    if missing or stale or bad or long:
        sys.exit(1)


if __name__ == "__main__":
    main(sys.argv)

#!/usr/bin/env python3
############################################################################
# pnut-os/tools/mkpictures.py
#
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
#
############################################################################

"""A set of pictures for a Board (RFC 0037), from a drawing in text to the
file the system UI reads.

    tools/mkpictures.py <drawing.txt> <out>
    tools/mkpictures.py --manifest <manifest.toml> <outdir>

The drawing has a picture for each of the set's letters: a line with the
letter and, after a space, what it is, for the reader; then its rows, as
many as a row has pixels, each a character:

    #  ink      o  paper      .  clear: the square shows through

    ; A line from a semicolon on is a comment.
    edge

    b black man
    ..##..
    .####.
    ######
    ######
    .####.
    ..##..

Paper is what makes a light piece stand on a shaded square: draw it inside
the outline.  "edge", before the first picture, adds a pixel of paper all
round every picture's shape, so that a dark piece stands off the shade too:
the pictures are then two pixels wider and higher than drawn.

The first form writes one file and prints what the app's manifest.toml says
of it, but for its name.  For a set whose colours have a meaning, White's
pieces and Black's, add keep_colours = true there (RFC 0037).  The second
makes every set a built-in app's manifest lists, each from <file>.txt beside
the manifest (file = "men.pic": men.txt), into <outdir>/<the app's id>/,
once it has checked that they agree.  The app's Boards then name the set
(UiBoard's pictures).

The file: "PIC1", the pictures' side, how many there are, two zeros; then
each picture's rows, 4 pixels a byte, the first in the top bits: 0 clear, 1
paper, 2 ink (src/ui/pictures.h).
"""

import os
import re
import sys
import tomllib

MAGIC = b"PIC1"
SIZE_MIN = 2
SIZE_MAX = 64
PIXELS = {".": 0, "o": 1, "#": 2}
HEADING = re.compile(r"([A-Za-z])(\s.*)?")

# An app's id and a file's name, plain, as tools/app-manifest has them: each
# is made part of a path to write to

ID = re.compile(r"[a-z0-9_-]+(\.[a-z0-9_-]+)+")
FILE = re.compile(r"[A-Za-z0-9_-][A-Za-z0-9._-]*")


class DrawingError(Exception):
    """A drawing that no file can be made of."""


def read(path):
    """The drawing: its letters in order, and a square of pixels each."""
    pictures = {}
    edge = False
    letter = None

    def whole():
        if letter is not None:
            rows = pictures[letter]
            if not SIZE_MIN <= len(rows) <= SIZE_MAX or \
                    any(len(row) != len(rows) for row in rows):
                raise DrawingError(
                    f"{path}: {letter}: not a square of {SIZE_MIN} to "
                    f"{SIZE_MAX} pixels: {len(rows)} rows of "
                    f"{sorted({len(row) for row in rows})}")

    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            line = line.split(";")[0].strip()
            heading = HEADING.fullmatch(line)
            if line == "":
                continue
            if line == "edge" and not pictures:
                edge = True
            elif set(line) <= set(PIXELS) and line != "o":
                if letter is None:
                    raise DrawingError(f"{path}:{n}: a row before the first "
                                       "picture's letter")
                pictures[letter].append([PIXELS[c] for c in line])
            elif heading:
                whole()
                letter = heading.group(1)
                if letter in pictures:
                    raise DrawingError(f"{path}:{n}: {letter} is drawn twice")
                pictures[letter] = []
            else:
                raise DrawingError(f"{path}:{n}: neither a picture's letter "
                                   f"nor a row of # o . alone: {line!r}")
    whole()
    if not pictures:
        raise DrawingError(f"{path}: no picture")
    sizes = {letter: len(rows) for letter, rows in pictures.items()}
    if len(set(sizes.values())) != 1:
        raise DrawingError(f"{path}: pictures of different sizes: {sizes}")
    if edge:
        pictures = {letter: edged(rows) for letter, rows in pictures.items()}
        if len(next(iter(pictures.values()))) > SIZE_MAX:
            raise DrawingError(f"{path}: more than {SIZE_MAX} pixels with "
                               "the edge")
    return pictures


def edged(rows):
    """The picture a pixel wider all round, paper wherever a clear pixel
    touches one of its shape, corners too."""
    n = len(rows)

    def drawn(y, x):
        return 0 <= y < n and 0 <= x < n and rows[y][x] != PIXELS["."]

    out = []
    for y in range(-1, n + 1):
        row = []
        for x in range(-1, n + 1):
            if drawn(y, x):
                row.append(rows[y][x])
            elif any(drawn(y + dy, x + dx)
                     for dy in (-1, 0, 1) for dx in (-1, 0, 1)):
                row.append(PIXELS["o"])
            else:
                row.append(PIXELS["."])
        out.append(row)
    return out


def encode(pictures):
    """The file's bytes."""
    size = len(next(iter(pictures.values())))
    out = bytearray(MAGIC + bytes([size, len(pictures), 0, 0]))
    for rows in pictures.values():
        for row in rows:
            for x in range(0, size, 4):
                four = row[x:x + 4] + [0] * (4 - len(row[x:x + 4]))
                out.append(four[0] << 6 | four[1] << 4 | four[2] << 2 |
                           four[3])
    return bytes(out)


def write(path, data):
    with open(path + ".tmp", "wb") as f:
        f.write(data)
    os.replace(path + ".tmp", path)


def make(source, out):
    pictures = read(source)
    write(out, encode(pictures))
    print(f'file = "{os.path.basename(out)}"')
    print(f"size = {len(next(iter(pictures.values())))}")
    print(f'letters = "{"".join(pictures)}"')


def check(manifest, toml):
    """What is read of the manifest here, there and of its kind: the build
    has tools/app-manifest check all of it first, a person need not."""
    app = toml.get("id")
    if not isinstance(app, str) or not ID.fullmatch(app):
        raise DrawingError(f"{manifest}: id: an app's reverse-DNS name")
    sets = toml["pictures"]
    if not isinstance(sets, list):
        raise DrawingError(f"{manifest}: pictures: a [[pictures]] table for "
                           "each set")
    for i, entry in enumerate(sets):
        for field, kind in (("name", str), ("file", str), ("size", int),
                            ("letters", str)):
            if not isinstance(entry, dict) or \
                    not isinstance(entry.get(field), kind):
                raise DrawingError(f"{manifest}: pictures[{i}].{field}: "
                                   "missing, or of another kind")
        if not FILE.fullmatch(entry["file"]):
            raise DrawingError(f"{manifest}: pictures[{i}].file: a file's "
                               "name in the app's folder, no path")
    return app, sets


def make_all(manifest, outdir):
    """Every set the manifest lists, checked against its entry."""
    with open(manifest, "rb") as f:
        toml = tomllib.load(f)
    if "pictures" not in toml:
        return
    app, sets = check(manifest, toml)
    for entry in sets:
        source = os.path.join(os.path.dirname(manifest),
                              os.path.splitext(entry["file"])[0] + ".txt")
        pictures = read(source)
        size = len(next(iter(pictures.values())))
        letters = "".join(pictures)
        if entry["size"] != size or entry["letters"] != letters:
            raise DrawingError(
                f"{manifest}: pictures {entry['name']!r}: size "
                f"{entry['size']} and letters {entry['letters']!r}, but "
                f"{source} draws size {size} and letters {letters!r}")
        os.makedirs(os.path.join(outdir, app), exist_ok=True)
        write(os.path.join(outdir, app, entry["file"]), encode(pictures))


def main(argv):
    args = argv[1:]
    try:
        if len(args) == 3 and args[0] == "--manifest":
            make_all(args[1], args[2])
        elif len(args) == 2:
            make(args[0], args[1])
        else:
            sys.exit(f"usage: {argv[0]} <drawing.txt> <out>\n"
                     f"       {argv[0]} --manifest <manifest.toml> <outdir>")
    except (DrawingError, tomllib.TOMLDecodeError, OSError) as e:
        sys.exit(f"{argv[0]}: {e}")


if __name__ == "__main__":
    main(sys.argv)

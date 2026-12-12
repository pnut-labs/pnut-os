#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Mateusz Pianka
"""Turn a font into a 1-bit LVGL 9 font, as C (lv_font_fmt_txt).

    mkfont.py FONT SIZE NAME text|numerals OUT.c [--cell UP/DOWN]
              [--fallback FONT] [--unhinted]

The glyphs are drawn by FreeType (freetype-py) for a monochrome target.
How depends on the font:

- A pixel font (the Pnut fonts): a TrueType font whose outlines lie on a
  grid of whole pixels at its size, unitsPerEm a multiple of that size,
  every point on the grid and every segment straight.  FreeType draws it
  exactly without hinting (FT_LOAD_NO_HINTING); its auto-hinter would
  bend its arrows and symbols.  It is drawn at its size only, or at twice
  it, each pixel doubled (the Pnut Pixel Bold of "big"): at another size
  FreeType would scale its grid, and mkfont.py refuses it.
- A font drawn by hand in bitmaps (a BDF, as ttyp0 is, or a TrueType
  font's strikes) gives its own bitmaps, and only at a size it is drawn
  at.
- Any other font is drawn with FreeType's auto-hinter, which fits the
  outlines and the advances to whole pixels: LVGL places glyphs on whole
  pixels, so fractional advances would be rounded one glyph at a time and
  the letters would drift apart.  At a small size it can fill a bold
  font's counters (DINish Condensed Bold at 13 px: n, u and m solid):
  --unhinted draws such a font's outlines as they are, without hinting,
  each advance rounded up to a whole pixel (rounded to the nearest, many
  letters ran into the next).

What the e-paper shows is what FreeType drew.

"text" is Latin (ASCII, Latin-1, Latin Extended-A), the Cyrillic of the
Pnut fonts (Russian, Ukrainian, Belarusian), common punctuation and the
minus; "numerals" the characters the Pnut Numerals have.  A character the
font lacks is left out: nothing is copied in from another font.  Instead,
--fallback names the LVGL font that draws it at run time (LVGL's
`fallback`): a font pack's DINish or ttyp0 falls back to the Pnut face of
its role.

--cell sets the font's line, the cell every label of it is as high as:
UP pixels above the baseline and DOWN below.  A glyph that leaves it is
printed (on stderr), as a label clips it.  Without --cell, the line holds
the font's ascender and descender and every glyph.

The output defines `const lv_font_t NAME;`, its comment the font's
copyright notice and its licence's SPDX identifier (LICENCES).  The system
UI's fonts are made in build/ui at build time, never committed.
"""
import argparse
import sys

import freetype

# The text fonts' characters.  src/ui/describe.c (describe_drawn) shows a
# character of a name only if every font a name may be drawn in has it.
TEXT = [cp for lo, hi in ((0x20, 0x7E), (0xA0, 0x17F))
        for cp in range(lo, hi + 1)]
TEXT += [0x0401] + list(range(0x0404, 0x0409)) + [0x040E]
TEXT += list(range(0x0410, 0x0450)) + [0x0451]
TEXT += list(range(0x0454, 0x0459)) + [0x045E, 0x0490, 0x0491]
TEXT += [0x2013, 0x2014, 0x2018, 0x2019, 0x201A, 0x201C, 0x201D, 0x201E,
         0x2022, 0x2026, 0x202F, 0x20AC, 0x2190, 0x2192, 0x2212]

# The Pnut Numerals' own: a clock's, a PIN's dots, a number's
NUMERALS = [ord(c) for c in " +,-.0123456789:"] + [0xB0, 0x2212, 0x25CF]

# Each font's licence, by the start of its file's name: the SPDX
# identifier written into the fonts made from it.  The licences' texts are
# in src/ui/theme/fonts (its README.md), which tools/stage-usr.sh copies
# into the device's /usr/share/licenses/fonts.  A font not named here is
# refused.
LICENCES = (("Pnut", "OFL-1.1"),
            ("DINish", "OFL-1.1"),
            ("ttyp0-", "LicenseRef-ttyp0"))

HINTED = (freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_MONO |
          freetype.FT_LOAD_FORCE_AUTOHINT)
EXACT = (freetype.FT_LOAD_RENDER | freetype.FT_LOAD_TARGET_MONO |
         freetype.FT_LOAD_NO_HINTING)


def glyph(face, cp, load, scale=1):
    """(advance in 1/16 px, box w, box h, x offset, y offset, bits) for cp,
    or None where the font has none; each pixel drawn scale by scale.  The
    offsets are from the pen on the baseline; y is the box's bottom above
    the baseline."""
    if cp != 0x20 and face.get_char_index(cp) == 0:
        return None
    face.load_char(chr(cp), load)
    g = face.glyph
    bm = g.bitmap
    # Without hinting (a pixel font, or --unhinted) an advance may be
    # fractional: rounded up, as --unhinted says (a pixel font's is whole)

    if load == EXACT:
        adv = (g.advance.x + 63) >> 6
    else:
        adv = (g.advance.x + 32) >> 6
    rows = [[(bm.buffer[y * bm.pitch + x // 8] >> (7 - x % 8)) & 1
             for x in range(bm.width) for _ in range(scale)]
            for y in range(bm.rows) for _ in range(scale)]
    return box(rows, adv * scale * 16, g.bitmap_left * scale,
               g.bitmap_top * scale)


def grid_size(face):
    """The size in pixels a pixel font is drawn at: the coarsest grid that
    holds every point and advance of its outlines, all of them on their
    curves; None for any other font."""
    if not face.is_scalable or face.has_fixed_sizes:
        return None
    upm = face.units_per_EM
    values = set()
    cp, gi = face.get_first_char()
    while gi:
        face.load_glyph(gi, freetype.FT_LOAD_NO_SCALE)
        outline = face.glyph.outline
        if any(not tag & 1 for tag in outline.tags):
            return None
        values.update(abs(v) for p in outline.points for v in p)
        values.add(face.glyph.advance.x)
        cp, gi = face.get_next_char(cp, gi)
    for size in range(1, upm + 1):
        if upm % size == 0 and all(v % (upm // size) == 0 for v in values):
            return size if size > 1 else None
    return None


def licence(path):
    """The SPDX identifier of the licence of the font at path."""
    base = path.rsplit("/", 1)[-1]
    for start, spdx in LICENCES:
        if base.startswith(start):
            return spdx
    sys.exit("mkfont.py: %s has no licence in LICENCES" % base)


def notice(path, face):
    """The font's copyright notice: a TrueType or OpenType font's name ID
    0 (Windows' English first), a BDF's COPYRIGHT property; "none stated"
    without one."""
    text = None
    if face.is_sfnt:
        names = []
        for i in range(face.sfnt_name_count):
            n = face.get_sfnt_name(i)
            if n.name_id != 0:
                continue
            if n.platform_id == 3:
                names.append((n.language_id != 0x409,
                              n.string.decode("utf_16_be", "replace")))
            elif n.platform_id == 1 and n.encoding_id == 0:
                names.append((2, n.string.decode("mac_roman", "replace")))
        text = min(names)[1] if names else None
    else:
        with open(path, "rb") as f:
            for line in f:
                if line.startswith(b"ENDPROPERTIES"):
                    break
                if line.startswith(b"COPYRIGHT "):
                    value = line[10:].strip()
                    try:
                        text = value.decode("utf-8")
                    except UnicodeDecodeError:
                        text = value.decode("latin-1")
                    if len(text) > 1 and text[0] == text[-1] == '"':
                        text = text[1:-1].replace('""', '"')
                    break
    text = " ".join((text or "").split()).replace("*/", "* /")
    return text or "none stated"


def box(rows, adv, left, top):
    """The ink's box of a bitmap whose top left is at (left, top) above the
    baseline, as glyph() gives it."""
    ink = [(x, y) for y, r in enumerate(rows) for x, v in enumerate(r) if v]
    if not ink:
        return adv, 0, 0, 0, 0, []
    x0 = min(x for x, _ in ink)
    x1 = max(x for x, _ in ink) + 1
    y0 = min(y for _, y in ink)
    y1 = max(y for _, y in ink) + 1
    bits = [rows[y][x] for y in range(y0, y1) for x in range(x0, x1)]
    return adv, x1 - x0, y1 - y0, left + x0, top - y1, bits


def pack(bits):
    """Bits as one MSB-first stream, rows not padded (LVGL, 1 bpp)."""
    out = bytearray((len(bits) + 7) // 8)
    for i, b in enumerate(bits):
        if b:
            out[i // 8] |= 0x80 >> (i % 8)
    return out


def runs(cps):
    """Sorted code points as runs of consecutive ones."""
    out = []
    for cp in cps:
        if out and cp == out[-1][1] + 1:
            out[-1][1] = cp
        else:
            out.append([cp, cp])
    return out


def outside(glyphs, up, down):
    """The glyphs that leave a cell of up and down pixels, each as
    "U+00C5 1 up" (how far above it) or "... 1 down"."""
    out = []
    for cp in sorted(glyphs):
        _, _, bh, _, oy, _ = glyphs[cp]
        if bh == 0:
            continue
        if oy + bh > up:
            out.append("U+%04X %d up" % (cp, oy + bh - up))
        if -oy > down:
            out.append("U+%04X %d down" % (cp, -oy - down))
    return out


def write(out, name, comment, glyphs, line_height, base_line,
          ul_pos=-1, ul_thick=1, fallback=None):
    """Write glyphs ({code point: glyph()}) as C defining
    `const lv_font_t name;`, falling back to the font named fallback.
    Returns the bitmaps' size."""
    bitmap = bytearray()
    dscs = ["  {0}  /* id 0: none */"]
    for cp in sorted(glyphs):
        adv, bw, bh, ox, oy, bits = glyphs[cp]
        dscs.append("  {.bitmap_index = %d, .adv_w = %d, .box_w = %d, "
                    ".box_h = %d, .ofs_x = %d, .ofs_y = %d}"
                    % (len(bitmap), adv, bw, bh, ox, oy))
        bitmap += pack(bits)

    cmaps = []
    gid = 1
    for lo, hi in runs(sorted(glyphs)):
        cmaps.append("  {.range_start = %d, .range_length = %d, "
                     ".glyph_id_start = %d, .list_length = 0, "
                     ".type = LV_FONT_FMT_TXT_CMAP_FORMAT0_TINY}"
                     % (lo, hi - lo + 1, gid))
        gid += hi - lo + 1

    lines = ["/* %s */" % comment, "",
             "#include <lvgl/lvgl.h>", ""]
    if fallback is not None:
        lines += ["extern const lv_font_t %s;" % fallback, ""]
    lines += ["static const uint8_t g_bitmap[] =", "{"]
    for i in range(0, len(bitmap), 12):
        lines.append("  " + ", ".join("0x%02x" % b
                                      for b in bitmap[i:i + 12]) + ",")
    if not bitmap:
        lines.append("  0x00")
    lines += ["};", "",
              "static const lv_font_fmt_txt_glyph_dsc_t g_dsc[] =", "{",
              ",\n".join(dscs), "};", "",
              "static const lv_font_fmt_txt_cmap_t g_cmaps[] =", "{",
              ",\n".join(cmaps), "};", "",
              "static const lv_font_fmt_txt_dsc_t g_font =", "{",
              "  .glyph_bitmap = g_bitmap,",
              "  .glyph_dsc = g_dsc,",
              "  .cmaps = g_cmaps,",
              "  .cmap_num = %d," % len(cmaps),
              "  .bpp = 1,", "};", "",
              "const lv_font_t %s =" % name, "{",
              "  .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,",
              "  .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,",
              "  .line_height = %d," % line_height,
              "  .base_line = %d," % base_line,
              "  .subpx = LV_FONT_SUBPX_NONE,",
              "  .underline_position = %d," % ul_pos,
              "  .underline_thickness = %d," % ul_thick]
    if fallback is not None:
        lines.append("  .fallback = &%s," % fallback)
    lines += ["  .dsc = &g_font,", "};", ""]
    with open(out, "w") as f:
        f.write("\n".join(lines))
    return len(bitmap)


def cell(text):
    """--cell's UP/DOWN as (up, down)."""
    try:
        up, down = (int(v) for v in text.split("/"))
    except ValueError:
        raise argparse.ArgumentTypeError("not UP/DOWN: %s" % text)
    if up <= 0 or down < 0:
        raise argparse.ArgumentTypeError("not a cell: %s" % text)
    return up, down


def main():
    sets = {"text": TEXT, "numerals": NUMERALS}
    parser = argparse.ArgumentParser(prog="mkfont.py")
    parser.add_argument("font")
    parser.add_argument("size", type=int)
    parser.add_argument("name")
    parser.add_argument("chars", choices=sets)
    parser.add_argument("out")
    parser.add_argument("--cell", type=cell)
    parser.add_argument("--fallback")
    parser.add_argument("--unhinted", action="store_true")
    args = parser.parse_args()
    path, size, name = args.font, args.size, args.name

    face = freetype.Face(path)
    spdx = licence(path)
    load = EXACT if args.unhinted else HINTED
    scale = 1
    drawn_at = size

    # A pixel font at its size, or at twice it, each pixel doubled; at no
    # other

    grid = grid_size(face)
    if grid is not None:
        if size not in (grid, 2 * grid):
            sys.exit("mkfont.py: %s is a pixel font of %d px, drawn at %d "
                     "or %d px only, not %d"
                     % (path, grid, grid, 2 * grid, size))
        load = EXACT
        scale = size // grid
        drawn_at = grid

    # A font drawn by hand at some sizes (a BDF, a TrueType font's
    # strikes) is used only at one of them: at another, FreeType would
    # quietly scale its outlines instead.  Its line is its drawn cell,
    # which its ink gives; a scalable font's starts from its ascender and
    # descender.

    # A strike's size is its rows' height, or its nominal size: a BDF may
    # state 13 px at 75 dpi as 13.5, which FreeType would not match to 13,
    # so a font with bitmaps only is set to the strike itself

    strikes = list(face.available_sizes) if face.has_fixed_sizes else []

    def strike_px(s):
        return {s.height, s.y_ppem >> 6, (s.y_ppem + 32) >> 6}

    drawn = sorted({px for s in strikes for px in strike_px(s)})
    match = [i for i, s in enumerate(strikes) if size in strike_px(s)]
    if strikes and not match:
        sys.exit("mkfont.py: %s is drawn at %s px only, not %d"
                 % (path, ", ".join(str(s) for s in drawn), size))
    if match and not face.is_scalable:
        face.select_size(match[0])
    else:
        face.set_pixel_sizes(0, drawn_at)
    if drawn:
        ascent = descent = 0
    else:
        ascent = ((face.size.ascender + 63) >> 6) * scale
        descent = ((-face.size.descender + 63) >> 6) * scale

    glyphs = {}
    for cp in sorted(set(sets[args.chars])):
        g = glyph(face, cp, load, scale)
        if g is not None:
            glyphs[cp] = g

    # The line: the cell asked for, every glyph that leaves it told; or
    # one that holds every glyph, accents over capitals included, as a
    # label clips to its line

    left = []
    if args.cell is not None:
        ascent, descent = args.cell
        left = outside(glyphs, ascent, descent)
    else:
        for _, _, bh, _, oy, _ in glyphs.values():
            if bh > 0:
                ascent = max(ascent, oy + bh)
                descent = max(descent, -oy)

    base = path.rsplit("/", 1)[-1]
    how = ("at %d px, each pixel doubled" % drawn_at if scale > 1 else
           "at %d px" % size)
    comment = ("%s: %s %s, 1 bpp, %d glyphs%s; made by "
               "tools/mkfont.py.\n *\n * %s: %s\n *\n"
               " * The licences: src/ui/theme/fonts (README.md); on the "
               "device,\n * /usr/share/licenses/fonts.\n"
               " * SPDX-License-Identifier: %s\n"
               % (name, base, how, len(glyphs),
                  ", what it lacks from %s" % args.fallback
                  if args.fallback else "",
                  base, notice(path, face), spdx))
    n = write(args.out, name, comment, glyphs, ascent + descent, descent,
              -max(1, size // 10), max(1, size // 14), args.fallback)
    if left:
        print("mkfont.py: %s: %d glyphs leave its cell of %d up, %d "
              "down: %s" % (name, len(left), ascent, descent,
                            ", ".join(left)), file=sys.stderr)
    print("%s: %d glyphs, %d bytes, line %d px"
          % (name, len(glyphs), n, ascent + descent))


if __name__ == "__main__":
    main()

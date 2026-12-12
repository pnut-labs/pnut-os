# The system UI's fonts

The Pnut fonts, the owner's own (pnut-labs), version 0.2, in which the
canvas's boards are drawn, under the SIL Open Font License 1.1, with no
Reserved Font Name (`OFL-PnutPixel.txt`). They are TrueType files drawn on
a grid of whole pixels at their size, converted without loss from the
canvas's own (WOFF2), their name records stating the copyright and the
licence:

- `PnutPixel-Regular.ttf`, `PnutPixel-Bold.ttf`: Pnut Pixel, 13 px, the
  text; the bold doubled is "big", 26 px;
- `PnutLarge-Regular.ttf`, `PnutLarge-Bold.ttf`: Pnut Large (named "Pnut
  Pixel 16" inside), 16 px;
- `PnutSmall.ttf`: Pnut Small ("Pnut Pixel Small"), 10 px, the status
  bar's, labels' and headings';
- `PnutNumerals-S.ttf`, `PnutNumerals-M.ttf`, `PnutNumerals-L.ttf`: Pnut
  Numerals, 19, 32 and 55 px, digits and the few signs of a clock, a PIN
  and a number.

The other font packs (Settings › Font) draw the text and large in their
own fonts; what they lack, the Pnut face of the role draws (each LVGL
font's fallback), nothing copied into them:

- DINish Condensed: `DINishCondensed-Regular.ttf`,
  `DINishCondensed-Bold.ttf`, DINish 4.007, from `dinish-ttf.zip` of the
  release at github.com/playbeing/dinish, a DIN 1451 face grown from
  Datto's D-DIN (whose own Condensed has no Latin Extended-A, so no Polish
  letters); under the SIL Open Font License 1.1, with no Reserved Font
  Name (`OFL-DINish.txt`). The text at 13 px, large at 16.
- ttyp0: `ttyp0-13.bdf`, `ttyp0-15b.bdf`, UW ttyp0 2.1,
  `genbdf/t0-13-uni.bdf` and `genbdf/t0-15b-uni.bdf` as its own build
  makes them (`./configure`, then `make` of those two files) from
  `uw-ttyp0-2.1.tar.gz`, at people.mpi-inf.mpg.de/~uwe/misc/uw-ttyp0, its
  stylistic variants the defaults; drawn by hand, the text at 13 px and
  bold at 15; its large is Pnut Large. Under the ttyp0 License
  (`LICENSE-ttyp0.txt`), which asks a font with a glyph added or changed
  to be renamed: none is.

The build turns them into 1-bit LVGL fonts in `build/ui`
(`tools/mkfont.py`, the sizes, cells and packs in the top-level
`Makefile`), each with its font's copyright notice and its licence's SPDX
identifier (mkfont.py's `LICENCES`) in its comment. Every `.txt` here is a
licence: `tools/stage-usr.sh` copies them into the device's
`/usr/share/licenses/fonts`.

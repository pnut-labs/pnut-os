# The system UI's fonts

IBM Plex Sans (Regular, Bold) and IBM Plex Mono (Bold), the fonts of the
owner's design until now, as TrueType files from IBM's releases
(github.com/IBM/plex):

- `IBMPlexSans-Regular.ttf`, `IBMPlexSans-Bold.ttf`: `@ibm/plex-sans@1.1.0`,
  `fonts/complete/ttf`;
- `IBMPlexMono-Bold.ttf`: `@ibm/plex-mono@2.5.0`, `fonts/complete/ttf`.

They are under the SIL Open Font License 1.1 (`OFL.txt`). The build turns
them into 1-bit LVGL fonts in `build/ui` (`tools/mkfont.py`, the sizes in
the top-level `Makefile`).

The fonts that take their place, which the build does not use yet:

The Pnut fonts, the owner's own (pnut-labs), version 0.2, in which the
canvas's boards are drawn, under the SIL Open Font License 1.1, with no
Reserved Font Name (`OFL-PnutPixel.txt`). They are TrueType files drawn on
a grid of whole pixels at their size, converted without loss from the
canvas's own (WOFF2), their name records stating the copyright and the
licence:

- `PnutPixel-Regular.ttf`, `PnutPixel-Bold.ttf`: Pnut Pixel, 13 px;
- `PnutLarge-Regular.ttf`, `PnutLarge-Bold.ttf`: Pnut Large (named "Pnut
  Pixel 16" inside), 16 px;
- `PnutSmall.ttf`: Pnut Small ("Pnut Pixel Small"), 10 px;
- `PnutNumerals-S.ttf`, `PnutNumerals-M.ttf`, `PnutNumerals-L.ttf`: Pnut
  Numerals, 19, 32 and 55 px, digits and the few signs of a clock, a PIN
  and a number.

Two other faces, for font packs:

- DINish Condensed: `DINishCondensed-Regular.ttf`,
  `DINishCondensed-Bold.ttf`, DINish 4.007, from `dinish-ttf.zip` of the
  release at github.com/playbeing/dinish, a DIN 1451 face grown from
  Datto's D-DIN (whose own Condensed has no Latin Extended-A, so no Polish
  letters); under the SIL Open Font License 1.1, with no Reserved Font
  Name (`OFL-DINish.txt`).
- ttyp0: `ttyp0-13.bdf`, `ttyp0-15b.bdf`, UW ttyp0 2.1,
  `genbdf/t0-13-uni.bdf` and `genbdf/t0-15b-uni.bdf` as its own build
  makes them (`./configure`, then `make` of those two files) from
  `uw-ttyp0-2.1.tar.gz`, at people.mpi-inf.mpg.de/~uwe/misc/uw-ttyp0, its
  stylistic variants the defaults; drawn by hand at 13 px and, bold, at
  15. Under the ttyp0 License (`LICENSE-ttyp0.txt`), which asks a font
  with a glyph added or changed to be renamed: none is.

Every `.txt` here is a licence: `tools/stage-usr.sh` copies them into the
device's `/usr/share/licenses/fonts`.

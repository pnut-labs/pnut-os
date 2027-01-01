/****************************************************************************
 * pnut-os/src/lib/name.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Names that can be read, and names that are the same (pnut/name.h).
 *
 * The tables are the properties they name, from the Unicode character
 * database, version 15.1: ranges in their order, each in one word.  That of
 * emoji has the places kept for later ones in it already.  That of capitals
 * is of the letters the system's fonts have.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <pnut/name.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A range of characters, the first and the last of them: 21 bits for the
 * first, 11 for how many come after it, so 2048 at the most.  One that does
 * not fit, or that ends before it begins, does not compile.
 */

#define RANGE(first, last) \
  ((uint32_t)(first) << 11 | ((last) - (first)) * RANGE_FITS(first, last))

#define RANGE_FITS(first, last) \
  (uint32_t)sizeof(char[(last) >= (first) && (last) - (first) < 0x800 && \
                        (last) <= 0x10ffff ? 1 : -1])

#define NAME_IN(table, ch) \
  name_in(table, sizeof(table) / sizeof((table)[0]), ch)

#define NAME_NON_JOINER   0x200c
#define NAME_JOINER       0x200d
#define NAME_TEXT_STYLE   0xfe0e  /* The emoji before as a character, */
#define NAME_EMOJI_STYLE  0xfe0f  /* or in its colours */
#define NAME_SKIN_FIRST   0x1f3fb
#define NAME_SKIN_LAST    0x1f3ff
#define NAME_KEYCAP       0x20e3
#define NAME_SHARP_S      0xdf    /* "SS" in capitals */

/* A byte that is no UTF-8, as a character that there is not */

#define NAME_BYTE(b)      (0x80000000 | (b))

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* Capitals in a row, and how far after each its small letter is.  Where it
 * is the next one, capitals and small letters take turns.
 */

struct name_capitals_s
{
  uint16_t first;
  uint16_t last;
  int16_t small;
};

/* A name's letters, read one by one */

struct name_letters_s
{
  FAR const uint8_t *next;
  FAR const uint8_t *end;         /* The spaces after the name begin here */
  bool again;                     /* The second s of a sharp s comes */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* What is not seen or turns the writing: Cc, Zl, Zp, Cf without
 * Prepended_Concatenation_Mark, and Default_Ignorable_Code_Point, which
 * have all of Bidi_Control among them
 */

static const uint32_t g_name_hidden[] =
{
  RANGE(0x0000, 0x001f), RANGE(0x007f, 0x009f), RANGE(0x00ad, 0x00ad),
  RANGE(0x034f, 0x034f), RANGE(0x061c, 0x061c), RANGE(0x115f, 0x1160),
  RANGE(0x17b4, 0x17b5), RANGE(0x180b, 0x180f), RANGE(0x200b, 0x200f),
  RANGE(0x2028, 0x202e), RANGE(0x2060, 0x206f), RANGE(0x3164, 0x3164),
  RANGE(0xfe00, 0xfe0f), RANGE(0xfeff, 0xfeff), RANGE(0xffa0, 0xffa0),
  RANGE(0xfff0, 0xfffb), RANGE(0x13430, 0x1343f), RANGE(0x1bca0, 0x1bca3),
  RANGE(0x1d173, 0x1d17a), RANGE(0xe0000, 0xe07ff), RANGE(0xe0800, 0xe0fff)
};

/* What leaves no mark: Zs, a Braille cell with no dots, a musical note with
 * no head
 */

static const uint32_t g_name_blank[] =
{
  RANGE(0x0020, 0x0020), RANGE(0x00a0, 0x00a0), RANGE(0x1680, 0x1680),
  RANGE(0x2000, 0x200a), RANGE(0x202f, 0x202f), RANGE(0x205f, 0x205f),
  RANGE(0x2800, 0x2800), RANGE(0x3000, 0x3000), RANGE(0x1d159, 0x1d159)
};

/* What either joiner may come after in a word, if a letter of the same
 * script is before it: Canonical_Combining_Class Virama, which takes the
 * vowel from a letter in India's scripts
 */

static const uint32_t g_name_virama[] =
{
  RANGE(0x094d, 0x094d), RANGE(0x09cd, 0x09cd), RANGE(0x0a4d, 0x0a4d),
  RANGE(0x0acd, 0x0acd), RANGE(0x0b4d, 0x0b4d), RANGE(0x0bcd, 0x0bcd),
  RANGE(0x0c4d, 0x0c4d), RANGE(0x0ccd, 0x0ccd), RANGE(0x0d3b, 0x0d3c),
  RANGE(0x0d4d, 0x0d4d), RANGE(0x0dca, 0x0dca), RANGE(0x0e3a, 0x0e3a),
  RANGE(0x0eba, 0x0eba), RANGE(0x0f84, 0x0f84), RANGE(0x1039, 0x103a),
  RANGE(0x1714, 0x1715), RANGE(0x1734, 0x1734), RANGE(0x17d2, 0x17d2),
  RANGE(0x1a60, 0x1a60), RANGE(0x1b44, 0x1b44), RANGE(0x1baa, 0x1bab),
  RANGE(0x1bf2, 0x1bf3), RANGE(0x2d7f, 0x2d7f), RANGE(0xa806, 0xa806),
  RANGE(0xa82c, 0xa82c), RANGE(0xa8c4, 0xa8c4), RANGE(0xa953, 0xa953),
  RANGE(0xa9c0, 0xa9c0), RANGE(0xaaf6, 0xaaf6), RANGE(0xabed, 0xabed),
  RANGE(0x10a3f, 0x10a3f), RANGE(0x11046, 0x11046), RANGE(0x11070, 0x11070),
  RANGE(0x1107f, 0x1107f), RANGE(0x110b9, 0x110b9), RANGE(0x11133, 0x11134),
  RANGE(0x111c0, 0x111c0), RANGE(0x11235, 0x11235), RANGE(0x112ea, 0x112ea),
  RANGE(0x1134d, 0x1134d), RANGE(0x11442, 0x11442), RANGE(0x114c2, 0x114c2),
  RANGE(0x115bf, 0x115bf), RANGE(0x1163f, 0x1163f), RANGE(0x116b6, 0x116b6),
  RANGE(0x1172b, 0x1172b), RANGE(0x11839, 0x11839), RANGE(0x1193d, 0x1193e),
  RANGE(0x119e0, 0x119e0), RANGE(0x11a34, 0x11a34), RANGE(0x11a47, 0x11a47),
  RANGE(0x11a99, 0x11a99), RANGE(0x11c3f, 0x11c3f), RANGE(0x11d44, 0x11d45),
  RANGE(0x11d97, 0x11d97), RANGE(0x11f41, 0x11f42)
};

/* The letters (category L) of the scripts that have a virama, with the
 * places between them that have no character yet
 */

static const uint32_t g_name_letter[] =
{
  RANGE(0x0904, 0x0939), RANGE(0x093d, 0x093d), RANGE(0x0950, 0x0950),
  RANGE(0x0958, 0x0961), RANGE(0x0971, 0x0980), RANGE(0x0985, 0x09b9),
  RANGE(0x09bd, 0x09bd), RANGE(0x09ce, 0x09ce), RANGE(0x09dc, 0x09e1),
  RANGE(0x09f0, 0x09f1), RANGE(0x09fc, 0x09fc), RANGE(0x0a05, 0x0a39),
  RANGE(0x0a59, 0x0a5e), RANGE(0x0a72, 0x0a74), RANGE(0x0a85, 0x0ab9),
  RANGE(0x0abd, 0x0abd), RANGE(0x0ad0, 0x0ae1), RANGE(0x0af9, 0x0af9),
  RANGE(0x0b05, 0x0b39), RANGE(0x0b3d, 0x0b3d), RANGE(0x0b5c, 0x0b61),
  RANGE(0x0b71, 0x0b71), RANGE(0x0b83, 0x0bb9), RANGE(0x0bd0, 0x0bd0),
  RANGE(0x0c05, 0x0c39), RANGE(0x0c3d, 0x0c3d), RANGE(0x0c58, 0x0c61),
  RANGE(0x0c80, 0x0c80), RANGE(0x0c85, 0x0cb9), RANGE(0x0cbd, 0x0cbd),
  RANGE(0x0cdd, 0x0ce1), RANGE(0x0cf1, 0x0cf2), RANGE(0x0d04, 0x0d3a),
  RANGE(0x0d3d, 0x0d3d), RANGE(0x0d4e, 0x0d4e), RANGE(0x0d54, 0x0d56),
  RANGE(0x0d5f, 0x0d61), RANGE(0x0d7a, 0x0d7f), RANGE(0x0d85, 0x0dc6),
  RANGE(0x0e01, 0x0e30), RANGE(0x0e32, 0x0e33), RANGE(0x0e40, 0x0e46),
  RANGE(0x0e81, 0x0eb0), RANGE(0x0eb2, 0x0eb3), RANGE(0x0ebd, 0x0ec6),
  RANGE(0x0edc, 0x0edf), RANGE(0x0f00, 0x0f00), RANGE(0x0f40, 0x0f6c),
  RANGE(0x0f88, 0x0f8c), RANGE(0x1000, 0x102a), RANGE(0x103f, 0x103f),
  RANGE(0x1050, 0x1055), RANGE(0x105a, 0x105d), RANGE(0x1061, 0x1061),
  RANGE(0x1065, 0x1066), RANGE(0x106e, 0x1070), RANGE(0x1075, 0x1081),
  RANGE(0x108e, 0x108e), RANGE(0x1700, 0x1711), RANGE(0x171f, 0x1731),
  RANGE(0x1780, 0x17b3), RANGE(0x17d7, 0x17d7), RANGE(0x17dc, 0x17dc),
  RANGE(0x1a20, 0x1a54), RANGE(0x1aa7, 0x1aa7), RANGE(0x1b05, 0x1b33),
  RANGE(0x1b45, 0x1b4c), RANGE(0x1b83, 0x1ba0), RANGE(0x1bae, 0x1baf),
  RANGE(0x1bba, 0x1be5), RANGE(0x2d30, 0x2d6f), RANGE(0xa800, 0xa801),
  RANGE(0xa803, 0xa805), RANGE(0xa807, 0xa80a), RANGE(0xa80c, 0xa822),
  RANGE(0xa882, 0xa8b3), RANGE(0xa8f2, 0xa8f7), RANGE(0xa8fb, 0xa8fb),
  RANGE(0xa8fd, 0xa8fe), RANGE(0xa930, 0xa946), RANGE(0xa984, 0xa9b2),
  RANGE(0xa9e0, 0xa9e4), RANGE(0xa9e6, 0xa9ef), RANGE(0xa9fa, 0xa9fe),
  RANGE(0xaa60, 0xaa76), RANGE(0xaa7a, 0xaa7a), RANGE(0xaa7e, 0xaa7f),
  RANGE(0xaae0, 0xaaea), RANGE(0xaaf2, 0xaaf4), RANGE(0xabc0, 0xabe2),
  RANGE(0x10a00, 0x10a00), RANGE(0x10a10, 0x10a35), RANGE(0x11003, 0x11037),
  RANGE(0x11071, 0x11072), RANGE(0x11075, 0x11075), RANGE(0x11083, 0x110af),
  RANGE(0x11103, 0x11126), RANGE(0x11144, 0x11144), RANGE(0x11147, 0x11147),
  RANGE(0x11183, 0x111b2), RANGE(0x111c1, 0x111c4), RANGE(0x111da, 0x111da),
  RANGE(0x111dc, 0x111dc), RANGE(0x11200, 0x1122b), RANGE(0x1123f, 0x11240),
  RANGE(0x112b0, 0x112de), RANGE(0x11305, 0x11339), RANGE(0x1133d, 0x1133d),
  RANGE(0x11350, 0x11350), RANGE(0x1135d, 0x11361), RANGE(0x11400, 0x11434),
  RANGE(0x11447, 0x1144a), RANGE(0x1145f, 0x114af), RANGE(0x114c4, 0x114c5),
  RANGE(0x114c7, 0x114c7), RANGE(0x11580, 0x115ae), RANGE(0x115d8, 0x115db),
  RANGE(0x11600, 0x1162f), RANGE(0x11644, 0x11644), RANGE(0x11680, 0x116aa),
  RANGE(0x116b8, 0x116b8), RANGE(0x11700, 0x1171a), RANGE(0x11740, 0x11746),
  RANGE(0x11800, 0x1182b), RANGE(0x11900, 0x1192f), RANGE(0x1193f, 0x1193f),
  RANGE(0x11941, 0x11941), RANGE(0x119a0, 0x119d0), RANGE(0x119e1, 0x119e1),
  RANGE(0x119e3, 0x119e3), RANGE(0x11a00, 0x11a00), RANGE(0x11a0b, 0x11a32),
  RANGE(0x11a3a, 0x11a3a), RANGE(0x11a50, 0x11a50), RANGE(0x11a5c, 0x11a89),
  RANGE(0x11a9d, 0x11a9d), RANGE(0x11c00, 0x11c2e), RANGE(0x11c40, 0x11c40),
  RANGE(0x11d00, 0x11d30), RANGE(0x11d46, 0x11d46), RANGE(0x11d60, 0x11d89),
  RANGE(0x11d98, 0x11d98), RANGE(0x11f02, 0x11f02), RANGE(0x11f04, 0x11f33)
};

/* What a non-joiner may part, by Joining_Type: letters that join to the
 * next (L, D), letters that join to the one before (R, D), and the marks
 * that may stand between (T): those in the scripts of such letters and in
 * none (Inherited) that are not hidden
 */

static const uint32_t g_name_left[] =
{
  RANGE(0x0620, 0x0620), RANGE(0x0626, 0x0626), RANGE(0x0628, 0x0628),
  RANGE(0x062a, 0x062e), RANGE(0x0633, 0x063f), RANGE(0x0641, 0x0647),
  RANGE(0x0649, 0x064a), RANGE(0x066e, 0x066f), RANGE(0x0678, 0x0687),
  RANGE(0x069a, 0x06bf), RANGE(0x06c1, 0x06c2), RANGE(0x06cc, 0x06cc),
  RANGE(0x06ce, 0x06ce), RANGE(0x06d0, 0x06d1), RANGE(0x06fa, 0x06fc),
  RANGE(0x06ff, 0x06ff), RANGE(0x0712, 0x0714), RANGE(0x071a, 0x071d),
  RANGE(0x071f, 0x0727), RANGE(0x0729, 0x0729), RANGE(0x072b, 0x072b),
  RANGE(0x072d, 0x072e), RANGE(0x074e, 0x0758), RANGE(0x075c, 0x076a),
  RANGE(0x076d, 0x0770), RANGE(0x0772, 0x0772), RANGE(0x0775, 0x0777),
  RANGE(0x077a, 0x077f), RANGE(0x07ca, 0x07ea), RANGE(0x0841, 0x0845),
  RANGE(0x0848, 0x0848), RANGE(0x084a, 0x0853), RANGE(0x0855, 0x0855),
  RANGE(0x0860, 0x0860), RANGE(0x0862, 0x0865), RANGE(0x0868, 0x0868),
  RANGE(0x0886, 0x0886), RANGE(0x0889, 0x088d), RANGE(0x08a0, 0x08a9),
  RANGE(0x08af, 0x08b0), RANGE(0x08b3, 0x08b8), RANGE(0x08ba, 0x08c8),
  RANGE(0x1807, 0x1807), RANGE(0x1820, 0x1878), RANGE(0x1887, 0x18a8),
  RANGE(0x18aa, 0x18aa), RANGE(0xa840, 0xa872), RANGE(0x10ac0, 0x10ac4),
  RANGE(0x10acd, 0x10acd), RANGE(0x10ad3, 0x10adc), RANGE(0x10ade, 0x10ae0),
  RANGE(0x10aeb, 0x10aee), RANGE(0x10b80, 0x10b80), RANGE(0x10b82, 0x10b82),
  RANGE(0x10b86, 0x10b88), RANGE(0x10b8a, 0x10b8b), RANGE(0x10b8d, 0x10b8d),
  RANGE(0x10b90, 0x10b90), RANGE(0x10bad, 0x10bae), RANGE(0x10d00, 0x10d21),
  RANGE(0x10d23, 0x10d23), RANGE(0x10f30, 0x10f32), RANGE(0x10f34, 0x10f44),
  RANGE(0x10f51, 0x10f53), RANGE(0x10f70, 0x10f73), RANGE(0x10f76, 0x10f81),
  RANGE(0x10fb0, 0x10fb0), RANGE(0x10fb2, 0x10fb3), RANGE(0x10fb8, 0x10fb8),
  RANGE(0x10fbb, 0x10fbc), RANGE(0x10fbe, 0x10fbf), RANGE(0x10fc1, 0x10fc1),
  RANGE(0x10fc4, 0x10fc4), RANGE(0x10fca, 0x10fcb), RANGE(0x1e900, 0x1e943)
};

static const uint32_t g_name_right[] =
{
  RANGE(0x0620, 0x0620), RANGE(0x0622, 0x063f), RANGE(0x0641, 0x064a),
  RANGE(0x066e, 0x066f), RANGE(0x0671, 0x0673), RANGE(0x0675, 0x06d3),
  RANGE(0x06d5, 0x06d5), RANGE(0x06ee, 0x06ef), RANGE(0x06fa, 0x06fc),
  RANGE(0x06ff, 0x06ff), RANGE(0x0710, 0x0710), RANGE(0x0712, 0x072f),
  RANGE(0x074d, 0x077f), RANGE(0x07ca, 0x07ea), RANGE(0x0840, 0x0858),
  RANGE(0x0860, 0x0860), RANGE(0x0862, 0x0865), RANGE(0x0867, 0x086a),
  RANGE(0x0870, 0x0882), RANGE(0x0886, 0x0886), RANGE(0x0889, 0x088e),
  RANGE(0x08a0, 0x08ac), RANGE(0x08ae, 0x08c8), RANGE(0x1807, 0x1807),
  RANGE(0x1820, 0x1878), RANGE(0x1887, 0x18a8), RANGE(0x18aa, 0x18aa),
  RANGE(0xa840, 0xa871), RANGE(0x10ac0, 0x10ac5), RANGE(0x10ac7, 0x10ac7),
  RANGE(0x10ac9, 0x10aca), RANGE(0x10ace, 0x10ad6), RANGE(0x10ad8, 0x10ae1),
  RANGE(0x10ae4, 0x10ae4), RANGE(0x10aeb, 0x10aef), RANGE(0x10b80, 0x10b91),
  RANGE(0x10ba9, 0x10bae), RANGE(0x10d01, 0x10d23), RANGE(0x10f30, 0x10f44),
  RANGE(0x10f51, 0x10f54), RANGE(0x10f70, 0x10f81), RANGE(0x10fb0, 0x10fb0),
  RANGE(0x10fb2, 0x10fb6), RANGE(0x10fb8, 0x10fbf), RANGE(0x10fc1, 0x10fc4),
  RANGE(0x10fc9, 0x10fca), RANGE(0x1e900, 0x1e943)
};

static const uint32_t g_name_mark[] =
{
  RANGE(0x0300, 0x034e), RANGE(0x0350, 0x036f), RANGE(0x0485, 0x0486),
  RANGE(0x0610, 0x061a), RANGE(0x064b, 0x065f), RANGE(0x0670, 0x0670),
  RANGE(0x06d6, 0x06dc), RANGE(0x06df, 0x06e4), RANGE(0x06e7, 0x06e8),
  RANGE(0x06ea, 0x06ed), RANGE(0x070f, 0x070f), RANGE(0x0711, 0x0711),
  RANGE(0x0730, 0x074a), RANGE(0x07eb, 0x07f3), RANGE(0x07fd, 0x07fd),
  RANGE(0x0859, 0x085b), RANGE(0x0898, 0x089f), RANGE(0x08ca, 0x08e1),
  RANGE(0x08e3, 0x08ff), RANGE(0x0951, 0x0954), RANGE(0x1885, 0x1886),
  RANGE(0x18a9, 0x18a9), RANGE(0x1ab0, 0x1ace), RANGE(0x1cd0, 0x1cd2),
  RANGE(0x1cd4, 0x1ce0), RANGE(0x1ce2, 0x1ce8), RANGE(0x1ced, 0x1ced),
  RANGE(0x1cf4, 0x1cf4), RANGE(0x1cf8, 0x1cf9), RANGE(0x1dc0, 0x1dff),
  RANGE(0x20d0, 0x20f0), RANGE(0x302a, 0x302d), RANGE(0x3099, 0x309a),
  RANGE(0xfe20, 0xfe2d), RANGE(0x101fd, 0x101fd), RANGE(0x102e0, 0x102e0),
  RANGE(0x10ae5, 0x10ae6), RANGE(0x10d24, 0x10d27), RANGE(0x10efd, 0x10eff),
  RANGE(0x10f46, 0x10f50), RANGE(0x10f82, 0x10f85), RANGE(0x1133b, 0x1133b),
  RANGE(0x1cf00, 0x1cf2d), RANGE(0x1cf30, 0x1cf46), RANGE(0x1d167, 0x1d169),
  RANGE(0x1d17b, 0x1d182), RANGE(0x1d185, 0x1d18b), RANGE(0x1d1aa, 0x1d1ad),
  RANGE(0x1e944, 0x1e94b)
};

/* What a joiner may join outside words: Extended_Pictographic */

static const uint32_t g_name_emoji[] =
{
  RANGE(0x00a9, 0x00a9), RANGE(0x00ae, 0x00ae), RANGE(0x203c, 0x203c),
  RANGE(0x2049, 0x2049), RANGE(0x2122, 0x2122), RANGE(0x2139, 0x2139),
  RANGE(0x2194, 0x2199), RANGE(0x21a9, 0x21aa), RANGE(0x231a, 0x231b),
  RANGE(0x2328, 0x2328), RANGE(0x2388, 0x2388), RANGE(0x23cf, 0x23cf),
  RANGE(0x23e9, 0x23f3), RANGE(0x23f8, 0x23fa), RANGE(0x24c2, 0x24c2),
  RANGE(0x25aa, 0x25ab), RANGE(0x25b6, 0x25b6), RANGE(0x25c0, 0x25c0),
  RANGE(0x25fb, 0x25fe), RANGE(0x2600, 0x2605), RANGE(0x2607, 0x2612),
  RANGE(0x2614, 0x2685), RANGE(0x2690, 0x2705), RANGE(0x2708, 0x2712),
  RANGE(0x2714, 0x2714), RANGE(0x2716, 0x2716), RANGE(0x271d, 0x271d),
  RANGE(0x2721, 0x2721), RANGE(0x2728, 0x2728), RANGE(0x2733, 0x2734),
  RANGE(0x2744, 0x2744), RANGE(0x2747, 0x2747), RANGE(0x274c, 0x274c),
  RANGE(0x274e, 0x274e), RANGE(0x2753, 0x2755), RANGE(0x2757, 0x2757),
  RANGE(0x2763, 0x2767), RANGE(0x2795, 0x2797), RANGE(0x27a1, 0x27a1),
  RANGE(0x27b0, 0x27b0), RANGE(0x27bf, 0x27bf), RANGE(0x2934, 0x2935),
  RANGE(0x2b05, 0x2b07), RANGE(0x2b1b, 0x2b1c), RANGE(0x2b50, 0x2b50),
  RANGE(0x2b55, 0x2b55), RANGE(0x3030, 0x3030), RANGE(0x303d, 0x303d),
  RANGE(0x3297, 0x3297), RANGE(0x3299, 0x3299), RANGE(0x1f000, 0x1f0ff),
  RANGE(0x1f10d, 0x1f10f), RANGE(0x1f12f, 0x1f12f), RANGE(0x1f16c, 0x1f171),
  RANGE(0x1f17e, 0x1f17f), RANGE(0x1f18e, 0x1f18e), RANGE(0x1f191, 0x1f19a),
  RANGE(0x1f1ad, 0x1f1e5), RANGE(0x1f201, 0x1f20f), RANGE(0x1f21a, 0x1f21a),
  RANGE(0x1f22f, 0x1f22f), RANGE(0x1f232, 0x1f23a), RANGE(0x1f23c, 0x1f23f),
  RANGE(0x1f249, 0x1f3fa), RANGE(0x1f400, 0x1f53d), RANGE(0x1f546, 0x1f64f),
  RANGE(0x1f680, 0x1f6ff), RANGE(0x1f774, 0x1f77f), RANGE(0x1f7d5, 0x1f7ff),
  RANGE(0x1f80c, 0x1f80f), RANGE(0x1f848, 0x1f84f), RANGE(0x1f85a, 0x1f85f),
  RANGE(0x1f888, 0x1f88f), RANGE(0x1f8ae, 0x1f8ff), RANGE(0x1f90c, 0x1f93a),
  RANGE(0x1f93c, 0x1f945), RANGE(0x1f947, 0x1faff), RANGE(0x1fc00, 0x1fffd)
};

/* The capitals of Latin (ASCII, Latin-1, Latin Extended-A) and Cyrillic,
 * tools/mkfont.py's text.  Both letters i that one language or another has
 * as a small letter of I are i here, and so is the capital with a dot; the
 * long s is an s.
 */

static const struct name_capitals_s g_name_capitals[] =
{
  { 'A',   'Z',   'a' - 'A' },
  { 0xc0,  0xd6,  0x20 },
  { 0xd8,  0xde,  0x20 },         /* Between them, the times sign */
  { 0x100, 0x12e, 1 },
  { 0x130, 0x130, 'i' - 0x130 },
  { 0x131, 0x131, 'i' - 0x131 },
  { 0x132, 0x136, 1 },
  { 0x139, 0x147, 1 },
  { 0x14a, 0x176, 1 },
  { 0x178, 0x178, 0xff - 0x178 },
  { 0x179, 0x17d, 1 },
  { 0x17f, 0x17f, 's' - 0x17f },
  { 0x400, 0x40f, 0x50 },
  { 0x410, 0x42f, 0x20 },
  { 0x490, 0x490, 1 }
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Whether a character is in one of a table's ranges */

static bool name_in(FAR const uint32_t *table, size_t ranges, uint32_t ch)
{
  size_t i;

  for (i = 0; i < ranges && ch >= table[i] >> 11; i++)
    {
      if (ch - (table[i] >> 11) <= (table[i] & 0x7ff))
        {
          return true;
        }
    }

  return false;
}

/****************************************************************************
 * Name: name_char
 *
 * Description:
 *   The character a text begins with.
 *
 * Returned Value:
 *   Its bytes; 0 where they are no UTF-8: cut short, not its shortest form,
 *   a surrogate, or past the last character.
 *
 ****************************************************************************/

static int name_char(FAR const uint8_t *s, FAR uint32_t *ch)
{
  uint8_t lo = 0x80;              /* What the second byte may be */
  uint8_t hi = 0xbf;
  int len;
  int i;

  if (s[0] < 0x80)
    {
      *ch = s[0];
      return 1;
    }
  else if (s[0] >= 0xc2 && s[0] <= 0xdf)
    {
      len = 2;
      *ch = s[0] & 0x1f;
    }
  else if (s[0] >= 0xe0 && s[0] <= 0xef)
    {
      len = 3;
      *ch = s[0] & 0x0f;
      lo  = s[0] == 0xe0 ? 0xa0 : lo;
      hi  = s[0] == 0xed ? 0x9f : hi;
    }
  else if (s[0] >= 0xf0 && s[0] <= 0xf4)
    {
      len = 4;
      *ch = s[0] & 0x07;
      lo  = s[0] == 0xf0 ? 0x90 : lo;
      hi  = s[0] == 0xf4 ? 0x8f : hi;
    }
  else
    {
      return 0;
    }

  for (i = 1; i < len; i++)
    {
      if (s[i] < lo || s[i] > hi)
        {
          return 0;
        }

      *ch = *ch << 6 | (s[i] & 0x3f);
      lo  = 0x80;
      hi  = 0xbf;
    }

  return len;
}

/****************************************************************************
 * Name: name_selects
 *
 * Description:
 *   Whether a variation selector belongs where it stands: right after an
 *   emoji, or in a keycap, which is a digit, # or * with a frame.
 *
 ****************************************************************************/

static bool name_selects(uint32_t before, uint32_t selector,
                         FAR const uint8_t *after)
{
  uint32_t next;

  if (NAME_IN(g_name_emoji, before))
    {
      return true;
    }

  return selector == NAME_EMOJI_STYLE &&
         ((before >= '0' && before <= '9') || before == '#' ||
          before == '*') &&
         name_char(after, &next) > 0 && next == NAME_KEYCAP;
}

/****************************************************************************
 * Name: name_near
 *
 * Description:
 *   Whether two characters can be of one script, by their places: up to
 *   U+0EFF a script with a virama has 128 places, above it 256, or shares
 *   them.  Arabic's letters are spread over U+0600 to U+08FF, with those of
 *   Syriac, N'Ko and Mandaic.
 *
 *   Three scripts have letters in a second place, which are not near those
 *   in the first: Devanagari (U+A8E0), Myanmar (U+A9E0, U+AA60) and Meetei
 *   Mayek (U+AAE0).
 *
 ****************************************************************************/

static bool name_near(uint32_t one, uint32_t other)
{
  if (one >= 0x0600 && one <= 0x08ff)
    {
      return other >= 0x0600 && other <= 0x08ff;
    }

  return (one ^ other) < (one < 0x0f00 ? 0x80 : 0x100);
}

/****************************************************************************
 * Name: name_parts
 *
 * Description:
 *   Whether a non-joiner parts two letters that would join, each with its
 *   marks or without: the last letter before it, and what comes after it.
 *
 ****************************************************************************/

static bool name_parts(uint32_t letter, FAR const uint8_t *after)
{
  uint32_t next;
  int len;

  do
    {
      len = name_char(after, &next);
      after += len;
    }
  while (len > 0 && NAME_IN(g_name_mark, next));

  return len > 0 && NAME_IN(g_name_left, letter) &&
         NAME_IN(g_name_right, next) && name_near(letter, next);
}

/****************************************************************************
 * Name: name_letters
 *
 * Description:
 *   A name's letters, to be read: all of it but the spaces around it, of
 *   any kind, tabs and new lines.  False where nothing is left.
 *
 ****************************************************************************/

static bool name_letters(FAR struct name_letters_s *letters,
                         FAR const char *name)
{
  FAR const uint8_t *s = (FAR const uint8_t *)name;
  uint32_t ch;
  int len;

  memset(letters, 0, sizeof(*letters));
  for (; *s != 0; s += len)
    {
      len = name_char(s, &ch);
      if (len == 0)
        {
          len = 1;
          ch  = NAME_BYTE(*s);
        }

      if (!NAME_IN(g_name_blank, ch) && (ch < '\t' || ch > '\r'))
        {
          letters->next = letters->next != NULL ? letters->next : s;
          letters->end  = s + len;
        }
    }

  return letters->next != NULL;
}

/* A name's next letter, a capital as its small one; 0 at its end */

static uint32_t name_letter(FAR struct name_letters_s *letters)
{
  FAR const struct name_capitals_s *c;
  uint32_t ch;
  size_t i;
  int len;

  if (letters->again)
    {
      letters->again = false;
      return 's';
    }

  if (letters->next == letters->end)
    {
      return 0;
    }

  len = name_char(letters->next, &ch);
  if (len == 0)
    {
      return NAME_BYTE(*letters->next++);
    }

  letters->next += len;
  if (ch == NAME_SHARP_S)
    {
      letters->again = true;
      return 's';
    }

  for (i = 0; i < sizeof(g_name_capitals) / sizeof(g_name_capitals[0]); i++)
    {
      c = &g_name_capitals[i];
      if (ch >= c->first && ch <= c->last &&
          (c->small != 1 || (ch - c->first) % 2 == 0))
        {
          return ch + c->small;
        }
    }

  return ch;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: pnut_name_readable
 ****************************************************************************/

bool pnut_name_readable(FAR const char *name)
{
  FAR const uint8_t *s = (FAR const uint8_t *)name;
  uint32_t before = 0;            /* None yet */
  uint32_t letter = 0;            /* The last character that is no mark */
  uint32_t base = 0;              /* The letter that a virama may follow */
  uint32_t ch;
  bool virama = false;            /* One that follows its letter ends here */
  bool emoji = false;             /* An emoji ends here: one may be joined */
  bool joined = false;            /* Only an emoji may come next */
  int len;

  for (; *s != 0; s += len, before = ch)
    {
      len = name_char(s, &ch);
      if (len == 0 || (joined && !NAME_IN(g_name_emoji, ch)) ||
          (before == 0 && NAME_IN(g_name_blank, ch)))
        {
          return false;
        }

      joined = false;
      if (ch == NAME_JOINER && emoji)
        {
          joined = true;
        }
      else if (ch == NAME_JOINER || ch == NAME_NON_JOINER)
        {
          if (!virama && (ch == NAME_JOINER || !name_parts(letter, s + len)))
            {
              return false;
            }
        }
      else if (ch == NAME_TEXT_STYLE || ch == NAME_EMOJI_STYLE)
        {
          if (!name_selects(before, ch, s + len))
            {
              return false;
            }
        }
      else if (NAME_IN(g_name_hidden, ch))
        {
          return false;
        }
      else if (ch < NAME_SKIN_FIRST || ch > NAME_SKIN_LAST || !emoji)
        {
          emoji = NAME_IN(g_name_emoji, ch);
        }

      if (!NAME_IN(g_name_mark, ch))
        {
          letter = ch;
        }

      /* Marks of its own script may stand between a letter and its virama */

      virama = NAME_IN(g_name_virama, ch) && name_near(base, ch);
      if (NAME_IN(g_name_letter, ch))
        {
          base = ch;
        }
      else if (virama || !name_near(base, ch))
        {
          base = 0;
        }
    }

  return before != 0 && !joined && !NAME_IN(g_name_blank, before);
}

/****************************************************************************
 * Name: pnut_name_same
 ****************************************************************************/

bool pnut_name_same(FAR const char *a, FAR const char *b)
{
  struct name_letters_s one;
  struct name_letters_s other;
  uint32_t ch;

  if (!name_letters(&one, a) || !name_letters(&other, b))
    {
      return false;
    }

  do
    {
      ch = name_letter(&one);
      if (ch != name_letter(&other))
        {
          return false;
        }
    }
  while (ch != 0);

  return true;
}

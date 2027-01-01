/****************************************************************************
 * pnut-os/tests/unit/test_name.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Names that can be read (pnut/name.h): of any script; what is broken, not
 * seen, or turns the writing; the joiners that the spelling of a word needs;
 * and emoji, whose joiners and selectors belong to them.  Each of Unicode's
 * characters is tried, and the numbers of those that are taken or refused
 * are the Unicode character database's (15.1).  And names that are the same
 * but for their capitals and the spaces around them.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <cmocka.h>

#include <pnut/name.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define COUNT(a)     (sizeof(a) / sizeof((a)[0]))

#define UNICODE_LAST 0x10ffff

/* Of the character database, how many there are and the sum of their codes,
 * which a range that is moved does not keep.  All but the surrogates; Cc,
 * Zl, Zp, Default_Ignorable_Code_Point and Cf without
 * Prepended_Concatenation_Mark, U+0000 among them; Zs, U+2800 and U+1D159;
 * Extended_Pictographic
 */

#define UNICODE_ALL         (UNICODE_LAST + 1 - 0x800)
#define UNICODE_ALL_SUM     620506874880
#define UNICODE_HIDDEN      4260
#define UNICODE_HIDDEN_SUM  3771415157
#define UNICODE_BLANK       19
#define UNICODE_BLANK_SUM   254302
#define UNICODE_EMOJI       3537
#define UNICODE_EMOJI_SUM   415750984

/* Canonical_Combining_Class Virama; the letters (L) of the scripts that have
 * one, with the places between them that have no character yet.
 * Joining_Type L or D, and R or D; T, but for what is hidden, in the scripts
 * that have such letters or in none (Inherited).
 */

#define UNICODE_VIRAMA      65
#define UNICODE_VIRAMA_SUM  2576262
#define UNICODE_LETTER      2630
#define UNICODE_LETTER_SUM  96932592
#define UNICODE_DEVANAGARI  81      /* Of the letters, the 128 from U+0900 */
#define UNICODE_DEVANAGARI_SUM 191137
#define UNICODE_LEFT        615
#define UNICODE_LEFT_SUM    20246464
#define UNICODE_RIGHT       762
#define UNICODE_RIGHT_SUM   22890121
#define UNICODE_MARK        576
#define UNICODE_MARK_SUM    16261004

/* Of Latin and Cyrillic, up to U+052F: how many pairs of letters have one
 * capital, and the sum of their codes' products, which a letter paired with
 * another's capital does not keep.  The letters are the fonts' (mkfont.py's
 * text), those between them up to U+045F too.  Four share the capital I and
 * three the capital S: nine of the pairs.
 */

#define LETTERS_LAST        0x52f
#define LETTERS_PAIRS       174
#define LETTERS_PAIRS_SUM   64802971

/* Characters that are not seen */

#define ZWNJ         "\xe2\x80\x8c"       /* U+200C */
#define ZWJ          "\xe2\x80\x8d"       /* U+200D */
#define TEXT_STYLE   "\xef\xb8\x8e"       /* U+FE0E */
#define EMOJI_STYLE  "\xef\xb8\x8f"       /* U+FE0F */

/* Arabic letters that join to both sides (beh, yeh as Persian has it) and to
 * the one before alone (reh); a vowel's mark, kasra.  Devanagari's ka, ssa,
 * nukta (a dot that makes another letter) and virama.
 */

#define BEH          "\xd8\xa8"
#define YEH          "\xdb\x8c"
#define REH          "\xd8\xb1"
#define KASRA        "\xd9\x90"
#define KA           "\xe0\xa4\x95"
#define SSA          "\xe0\xa4\xb7"
#define NUKTA        "\xe0\xa4\xbc"
#define VIRAMA       "\xe0\xa5\x8d"

/* Emoji: rain, a woman, a heart, a white flag, a rainbow, red hair, a brown
 * skin's colour, a keycap's frame
 */

#define RAIN         "\xf0\x9f\x8c\xa7"
#define WOMAN        "\xf0\x9f\x91\xa9"
#define HEART        "\xe2\x9d\xa4"
#define FLAG         "\xf0\x9f\x8f\xb3"
#define RAINBOW      "\xf0\x9f\x8c\x88"
#define RED_HAIR     "\xf0\x9f\xa6\xb0"
#define BROWN        "\xf0\x9f\x8f\xbd"
#define KEYCAP       "\xe2\x83\xa3"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* Characters that make a name that can be read, where they are put */

struct taken_s
{
  int count;
  uint64_t sum;                   /* Of their codes */
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A character, after what is in a name already */

static void put(FAR char *name, uint32_t ch)
{
  name += strlen(name);
  if (ch < 0x80)
    {
      *name++ = (char)ch;
    }
  else if (ch < 0x800)
    {
      *name++ = (char)(0xc0 | ch >> 6);
    }
  else if (ch < 0x10000)
    {
      *name++ = (char)(0xe0 | ch >> 12);
      *name++ = (char)(0x80 | (ch >> 6 & 0x3f));
    }
  else
    {
      *name++ = (char)(0xf0 | ch >> 18);
      *name++ = (char)(0x80 | (ch >> 12 & 0x3f));
      *name++ = (char)(0x80 | (ch >> 6 & 0x3f));
    }

  if (ch >= 0x80)
    {
      *name++ = (char)(0x80 | (ch & 0x3f));
    }

  *name = '\0';
}

/* A character, with what is before and after it, as a name */

static bool with(FAR const char *before, uint32_t ch, FAR const char *after)
{
  char name[64];

  strcpy(name, before);
  put(name, ch);
  if (ch != 0)                    /* There is no more of the name */
    {
      strcat(name, after);
    }

  return pnut_name_readable(name);
}

/* Which characters of a range make a name that can be read there, added to
 * those of before
 */

static void take(FAR struct taken_s *taken, FAR const char *before,
                 FAR const char *after, uint32_t first, uint32_t last)
{
  uint32_t ch;

  for (ch = first; ch <= last; ch++)
    {
      if ((ch < 0xd800 || ch > 0xdfff) && with(before, ch, after))
        {
          taken->count++;
          taken->sum += ch;
        }
    }
}

/* Which of all characters do */

static struct taken_s take_all(FAR const char *before, FAR const char *after)
{
  struct taken_s taken;

  memset(&taken, 0, sizeof(taken));
  take(&taken, before, after, 0, UNICODE_LAST);
  return taken;
}

static void are(struct taken_s taken, int count, uint64_t sum)
{
  assert_int_equal(taken.count, count);
  assert_true(taken.sum == sum);
}

static void all_are(FAR const char * const *names, size_t count, bool want)
{
  size_t i;

  for (i = 0; i < count; i++)
    {
      if (pnut_name_readable(names[i]) != want)
        {
          fail_msg("%s: %d, '%s'", want ? "refused" : "taken", (int)i,
                   names[i]);
        }
    }
}

/****************************************************************************
 * Name: test_name_scripts
 *
 * Description:
 *   Names in several scripts, from left to right, from right to left, and
 *   both in one; accents of their own; spaces between letters.
 *
 ****************************************************************************/

static void test_name_scripts(void **state)
{
  static FAR const char * const names[] =
    {
      "Rain", "#rain", "x", "Rain  radar", "a\xc2\xa0" "b",
      "\xc5\xbb\xc3\xb3\xc5\x82w", "Zo\xcc\x88" "e",
      "\xd0\x94\xd0\xbe\xd0\xb6\xd0\xb4\xd1\x8c",
      "\xd9\x85\xd8\xb7\xd8\xb1", "\xd7\x92\xd7\xa9\xd7\x9d 24",
      "Rain \xd9\x85\xd8\xb7\xd8\xb1 24", "\xd8\x80\xd9\xa3",
      "\xe0\xa4\xb5\xe0\xa4\xb0\xe0\xa5\x8d\xe0\xa4\xb7\xe0\xa4\xbe",
      "\xe9\x9b\xa8", "\xeb\xb9\x84", "\xe0\xb8\x9d\xe0\xb8\x99"
    };

  all_are(names, COUNT(names), true);
}

/****************************************************************************
 * Name: test_name_broken
 *
 * Description:
 *   Bytes that are no UTF-8: alone, cut short, too long a form, a surrogate,
 *   past the last character.
 *
 ****************************************************************************/

static void test_name_broken(void **state)
{
  static FAR const char * const names[] =
    {
      "a\x80", "a\xc5", "a\xe2\x82", "a\xf0\x9f\x98", "\xc0\xaf",
      "\xe0\x80\xaf", "\xf0\x80\x80\xaf", "\xed\xa0\x80",
      "\xf4\x90\x80\x80", "\xf5\x80\x80\x80", "\xff", "\xc5(",
      "\xe2(\xa1", "\xe2\x82(", "\xf0(\x8c\xbc", "\xf0\x9f(\x80",
      "\xf0\x9f\x98("
    };

  all_are(names, COUNT(names), false);
}

/****************************************************************************
 * Name: test_name_nothing
 *
 * Description:
 *   A name with nothing in it to see: spaces of every kind, alone and
 *   together, and what a font draws as nothing.
 *
 ****************************************************************************/

static void test_name_nothing(void **state)
{
  static FAR const char * const names[] =
    {
      "", " ", "   ", "\xc2\xa0", " \xe3\x80\x80\xe2\x80\x87 ",
      "\xe2\xa0\x80", "\xe2\xa0\x80 \xe2\xa0\x80", "\xf0\x9d\x85\x99"
    };

  all_are(names, COUNT(names), false);

  /* Of all characters, alone */

  are(take_all("", ""), UNICODE_ALL - UNICODE_HIDDEN - UNICODE_BLANK,
      UNICODE_ALL_SUM - UNICODE_HIDDEN_SUM - UNICODE_BLANK_SUM);
}

/****************************************************************************
 * Name: test_name_edges
 *
 * Description:
 *   A space of any kind before a name or after it, where nobody sees that
 *   there is one; and the number of all that cannot stand there.
 *
 ****************************************************************************/

static void test_name_edges(void **state)
{
  static FAR const char * const names[] =
    {
      " Rain", "Rain ", "Rain\xc2\xa0", "\xc2\xa0Rain", "Rain\xe2\xa0\x80",
      "\xe3\x80\x80Rain", "Rain \xe2\x80\xaf", RAIN " ", " " RAIN,
      RAIN EMOJI_STYLE "\xc2\xa0"
    };

  all_are(names, COUNT(names), false);

  /* After U+0000 there is no more of the name */

  are(take_all("", "b"), UNICODE_ALL - UNICODE_HIDDEN - UNICODE_BLANK,
      UNICODE_ALL_SUM - UNICODE_HIDDEN_SUM - UNICODE_BLANK_SUM);
  are(take_all("a", ""), UNICODE_ALL - (UNICODE_HIDDEN - 1) - UNICODE_BLANK,
      UNICODE_ALL_SUM - UNICODE_HIDDEN_SUM - UNICODE_BLANK_SUM);
}

/****************************************************************************
 * Name: test_name_hidden
 *
 * Description:
 *   A character that nobody sees, among letters that they do: those that a
 *   name is most likely to be made with, and the number of all of them.
 *
 ****************************************************************************/

static void test_name_hidden(void **state)
{
  /* In twos, the first and the last of a range */

  static const uint32_t hidden[] =
    {
      0x0001, 0x001f,  0x007f, 0x009f,  0x00ad, 0x00ad,  0x034f, 0x034f,
      0x061c, 0x061c,  0x115f, 0x1160,  0x180b, 0x180f,  0x200b, 0x200f,
      0x2028, 0x202e,  0x2060, 0x206f,  0x3164, 0x3164,  0xfe00, 0xfe0f,
      0xfeff, 0xfeff,  0xffa0, 0xffa0,  0xfff0, 0xfffb,  0xe0000, 0xe0fff
    };

  uint32_t ch;
  size_t i;

  for (i = 0; i < COUNT(hidden); i += 2)
    {
      for (ch = hidden[i]; ch <= hidden[i + 1]; ch++)
        {
          if (with("a", ch, "b") || with("", ch, "b") || with("a", ch, ""))
            {
              fail_msg("taken: U+%04X", (unsigned int)ch);
            }
        }

      assert_true(with("a", hidden[i] - 1, "b"));
      assert_true(with("a", hidden[i + 1] + 1, "b"));
    }

  /* U+0000 is the end of the name before it */

  are(take_all("a", "b"), UNICODE_ALL - (UNICODE_HIDDEN - 1),
      UNICODE_ALL_SUM - UNICODE_HIDDEN_SUM);
}

/****************************************************************************
 * Name: test_name_non_joiner
 *
 * Description:
 *   The zero width non-joiner between letters that would join, as Persian
 *   is spelled, with marks of their own or without; and anywhere else.
 *
 ****************************************************************************/

static void test_name_non_joiner(void **state)
{
  static FAR const char * const right[] =
    {
      /* "I go", "houses", "library"; two in one word, "I do not go" */

      "\xd9\x85\xdb\x8c" ZWNJ "\xd8\xb1\xd9\x88\xd9\x85",
      "\xd8\xae\xd8\xa7\xd9\x86\xd9\x87" ZWNJ "\xd9\x87\xd8\xa7",
      "\xda\xa9\xd8\xaa\xd8\xa7\xd8\xa8" ZWNJ
      "\xd8\xae\xd8\xa7\xd9\x86\xd9\x87",
      "\xd9\x86\xd9\x85\xdb\x8c" ZWNJ "\xd8\xb1\xd9\x88\xd9\x85"
      " \xd9\x85\xdb\x8c" ZWNJ "\xd8\xb1\xd9\x88\xd9\x85",

      /* One letter between two; marks before, after, and several */

      BEH ZWNJ BEH ZWNJ BEH, YEH KASRA ZWNJ REH, YEH ZWNJ KASRA REH,
      YEH KASRA "\xd9\x91" ZWNJ KASRA "\xcc\x88" REH, "Rain " YEH ZWNJ REH,

      /* Scripts of today that join too: Syriac, N'Ko, Adlam */

      "\xdc\x92" ZWNJ "\xdc\x92", "\xdf\x8b" ZWNJ "\xdf\x8b",
      "\xf0\x9e\xa4\xa2" ZWNJ "\xf0\x9e\xa4\xa2",

      /* Arabic's letters in three places: U+0750, U+08A0 */

      BEH ZWNJ "\xdd\x90" ZWNJ "\xe0\xa2\xa0" ZWNJ BEH
    };

  /* A letter that joins to both sides, of each place that has such */

  static const uint32_t joining[] =
    {
      0x0628, 0x1820, 0xa840, 0x10ac0, 0x10b80, 0x10d01, 0x10f30, 0x1e900
    };

  static FAR const char * const wrong[] =
    {
      ZWNJ, "a" ZWNJ "b", ZWNJ "a", "a" ZWNJ, "a" KASRA ZWNJ "b",
      ZWNJ REH, YEH ZWNJ, YEH ZWNJ KASRA, YEH ZWNJ " ", YEH ZWNJ " " REH,
      YEH " " ZWNJ REH, YEH ZWNJ ZWNJ REH, YEH ZWNJ ZWJ REH,
      YEH ZWJ ZWNJ REH, YEH ZWNJ KASRA ZWNJ REH,
      YEH ZWNJ "a", "a" ZWNJ REH, YEH ZWNJ KASRA "a", "a" KASRA ZWNJ REH,
      YEH "a" ZWNJ REH, YEH ZWNJ RAIN, RAIN ZWNJ REH, KASRA ZWNJ REH,

      /* Nobody sees it after a letter that joins to none after it, nor
       * after the line that only makes letters longer (U+0640)
       */

      REH ZWNJ BEH, REH KASRA ZWNJ BEH, BEH "\xd9\x80" ZWNJ BEH,
      BEH ZWNJ "\xd9\x80" BEH,

      /* A digit, and a mark of a script whose letters do not join: Thai's */

      "\xdb\xb1" ZWNJ BEH, BEH ZWNJ "\xdb\xb1", BEH "\xe0\xb8\xb1" ZWNJ BEH,

      /* The joiner is not for these */

      YEH ZWJ REH, ZWJ YEH, YEH ZWJ,

      /* No letter, but the first byte of one */

      YEH ZWNJ "\xd8",

      /* Letters of two scripts, which never join: Hanifi Rohingya's and
       * Adlam's
       */

      BEH ZWNJ "\xf0\x90\xb4\x81", "\xf0\x90\xb4\x81" ZWNJ BEH,
      "\xf0\x9e\xa4\xa2" ZWNJ KASRA "\xf0\x90\xb4\x81"
    };

  struct taken_s before;
  struct taken_s after;
  struct taken_s arabic;
  uint32_t near;
  char name[64];
  size_t i;

  all_are(right, COUNT(right), true);
  all_are(wrong, COUNT(wrong), false);

  /* Each with a letter of its own script's place, and none of the others */

  memset(&before, 0, sizeof(before));
  memset(&after, 0, sizeof(after));
  for (i = 0; i < COUNT(joining); i++)
    {
      near = joining[i] & ~0xfff;
      strcpy(name, ZWNJ);
      put(name, joining[i]);
      take(&before, "", name, near, near + 0xfff);
      name[0] = '\0';
      put(name, joining[i]);
      strcat(name, ZWNJ);
      take(&after, name, "", near, near + 0xfff);
    }

  are(before, UNICODE_LEFT, UNICODE_LEFT_SUM);
  are(after, UNICODE_RIGHT, UNICODE_RIGHT_SUM);

  /* After U+0000 there is no more of the name */

  arabic = take_all("", ZWNJ BEH);
  are(take_all(BEH, ZWNJ BEH), arabic.count + UNICODE_MARK + 1,
      arabic.sum + UNICODE_MARK_SUM);
  arabic = take_all(BEH ZWNJ, "");
  are(take_all(BEH ZWNJ, BEH), arabic.count + UNICODE_MARK,
      arabic.sum + UNICODE_MARK_SUM);
}

/****************************************************************************
 * Name: test_name_virama
 *
 * Description:
 *   Both joiners right after a virama, which India's scripts use to say how
 *   two letters are drawn together; one place further; and after a virama
 *   that follows no letter of its own script.
 *
 ****************************************************************************/

static void test_name_virama(void **state)
{
  static FAR const char * const right[] =
    {
      KA VIRAMA ZWNJ SSA, KA VIRAMA ZWJ SSA, KA VIRAMA ZWNJ,
      KA VIRAMA ZWJ, KA VIRAMA ZWJ " " KA VIRAMA ZWNJ " 24",
      KA VIRAMA ZWJ SSA VIRAMA ZWJ KA, "Rain " KA VIRAMA ZWJ SSA,
      KA NUKTA VIRAMA ZWJ SSA, KA NUKTA VIRAMA ZWNJ,

      /* Sri Lanka in Sinhala; names that end so: Rajan in Malayalam,
       * Hyderabad in Telugu
       */

      "\xe0\xb7\x81\xe0\xb7\x8a" ZWJ "\xe0\xb6\xbb\xe0\xb7\x93 "
      "\xe0\xb6\xbd\xe0\xb6\x82\xe0\xb6\x9a\xe0\xb7\x8f",
      "\xe0\xb4\xb0\xe0\xb4\xbe\xe0\xb4\x9c\xe0\xb4\xa8\xe0\xb5\x8d" ZWJ,
      "\xe0\xb0\xb9\xe0\xb1\x88\xe0\xb0\xa6\xe0\xb0\xb0\xe0\xb0\xbe"
      "\xe0\xb0\xac\xe0\xb0\xbe\xe0\xb0\xa6\xe0\xb1\x8d" ZWNJ,

      /* "Right" in Malayalam, whose virama may follow a vowel's sign */

      "\xe0\xb4\xb5\xe0\xb4\xb2\xe0\xb4\xa4\xe0\xb5\x81\xe0\xb5\x8d" ZWNJ
    };

  static FAR const char * const wrong[] =
    {
      KA ZWNJ SSA, KA ZWJ SSA, ZWNJ KA, ZWJ KA, KA ZWNJ, KA ZWJ,
      KA ZWJ VIRAMA SSA, KA VIRAMA ZWNJ ZWNJ SSA, KA VIRAMA ZWJ ZWJ SSA,
      KA VIRAMA ZWNJ ZWJ SSA, KA VIRAMA ZWJ ZWNJ SSA, KA VIRAMA ZWJ ZWJ,
      KA VIRAMA ZWNJ ZWNJ, KA VIRAMA " " ZWJ, KA VIRAMA SSA ZWJ,
      KA VIRAMA ZWJ " ", KA VIRAMA "\xe2\x80\x8b" SSA,
      KA VIRAMA "\xe0\xa5\x91" ZWJ SSA,     /* A mark between, U+0951 */
      KA VIRAMA EMOJI_STYLE, KA VIRAMA ZWJ EMOJI_STYLE,

      /* Written by some, but not in the rule of RFC 5892: "rap" in Bengali,
       * with the joiner before the virama; how Marathi begins "Amazon",
       * with one after a letter
       */

      "\xe0\xa6\xb0" ZWJ "\xe0\xa7\x8d\xe0\xa6\xaf\xe0\xa6\xbe\xe0\xa6\xaa",
      "\xe0\xa4\x85" ZWJ "\xe0\xa5\x85\xe0\xa4\xae\xe0\xa5\x87",

      /* No letter before the virama: another script's, an emoji, a space,
       * nothing, a digit, a mark alone, another virama with a joiner or
       * without
       */

      "Rai" VIRAMA ZWJ "n", "Rai" VIRAMA ZWNJ "n", "a" VIRAMA ZWJ,
      BEH VIRAMA ZWNJ BEH, RAIN VIRAMA ZWJ, RAIN VIRAMA ZWJ RAIN,
      KA " " VIRAMA ZWJ, KA "a" VIRAMA ZWJ, VIRAMA ZWJ, VIRAMA ZWNJ KA,
      "\xe0\xa5\xa7" VIRAMA ZWJ, NUKTA VIRAMA ZWJ, "a" NUKTA VIRAMA ZWJ "b",
      KA VIRAMA ZWJ VIRAMA ZWJ, KA VIRAMA VIRAMA ZWJ,
      KA VIRAMA ZWJ NUKTA VIRAMA ZWJ, KA VIRAMA NUKTA VIRAMA ZWJ,

      /* Bengali's letter with Devanagari's virama, and the other way */

      "\xe0\xa6\x95" VIRAMA ZWJ, KA "\xe0\xa7\x8d" ZWJ
    };

  /* A letter and a virama of each place that has such, in twos */

  static const uint32_t indic[] =
    {
      0x0915, 0x094d,   0x0995, 0x09cd,   0x0a15, 0x0a4d,
      0x0a95, 0x0acd,   0x0b15, 0x0b4d,   0x0b95, 0x0bcd,
      0x0c15, 0x0c4d,   0x0c95, 0x0ccd,   0x0d15, 0x0d4d,
      0x0d9a, 0x0dca,   0x0e01, 0x0e3a,   0x0e81, 0x0eba,
      0x0f40, 0x0f84,   0x1000, 0x1039,   0x1780, 0x17d2,
      0x1a20, 0x1a60,   0x1b13, 0x1b44,   0x2d30, 0x2d7f,
      0xa807, 0xa806,   0xa930, 0xa953,   0xaae0, 0xaaf6,
      0xabc0, 0xabed,   0x10a10, 0x10a3f, 0x11013, 0x11046,
      0x11103, 0x11133, 0x11208, 0x11235, 0x11315, 0x1134d,
      0x1140e, 0x11442, 0x1158e, 0x115bf, 0x1160e, 0x1163f,
      0x11700, 0x1172b, 0x1180a, 0x11839, 0x1190c, 0x1193e,
      0x11a0b, 0x11a34, 0x11c0e, 0x11c3f, 0x11d0c, 0x11d44,
      0x11f12, 0x11f42
    };

  struct taken_s letters;
  struct taken_s viramas;
  uint32_t near;
  char name[64];
  size_t i;

  all_are(right, COUNT(right), true);
  all_are(wrong, COUNT(wrong), false);

  /* Each with one of its own script's place, and none of the others */

  memset(&letters, 0, sizeof(letters));
  memset(&viramas, 0, sizeof(viramas));
  for (i = 0; i < COUNT(indic); i += 2)
    {
      near = indic[i] & ~0xfff;
      name[0] = '\0';
      put(name, indic[i + 1]);
      strcat(name, ZWJ);
      take(&letters, "", name, near, near + 0xfff);
      name[0] = '\0';
      put(name, indic[i]);
      take(&viramas, name, ZWNJ, near + 1, near + 0xfff);
    }

  are(letters, UNICODE_LETTER, UNICODE_LETTER_SUM);
  are(viramas, UNICODE_VIRAMA, UNICODE_VIRAMA_SUM);

  /* U+0000 alone: there is no more of the name after it */

  are(take_all("a", ZWNJ "b"), 1, 0);
  are(take_all("a", ZWJ), 1, 0);
  are(take_all("a", VIRAMA ZWJ), UNICODE_DEVANAGARI + 1,
      UNICODE_DEVANAGARI_SUM);

  /* Between the letter and its virama, all that has its place beside them:
   * 128 characters, without the virama
   */

  are(take_all(KA, VIRAMA ZWJ), 0x80, (0x900 + 0x97f) * 0x40 - 0x94d);
}

/****************************************************************************
 * Name: test_name_emoji
 *
 * Description:
 *   Emoji, plain and made of several; and the characters that make them so,
 *   anywhere else.
 *
 ****************************************************************************/

static void test_name_emoji(void **state)
{
  static FAR const char * const right[] =
    {
      RAIN, "Rain " RAIN, RAIN EMOJI_STYLE " rain", HEART EMOJI_STYLE,
      HEART TEXT_STYLE, WOMAN ZWJ HEART EMOJI_STYLE ZWJ WOMAN,
      FLAG EMOJI_STYLE ZWJ RAINBOW "s", WOMAN BROWN,
      WOMAN BROWN ZWJ RED_HAIR,
      HEART EMOJI_STYLE HEART EMOJI_STYLE, "1" EMOJI_STYLE KEYCAP,
      "#" EMOJI_STYLE KEYCAP "*" EMOJI_STYLE KEYCAP,
      "\xf0\x9f\x87\xb5\xf0\x9f\x87\xb1", /* A country's flag: P, L */

      /* No picture of its own, but two that may be joined */

      RAIN ZWJ RAIN
    };

  static FAR const char * const wrong[] =
    {
      ZWJ, ZWJ RAIN, RAIN ZWJ, RAIN ZWJ " ", "a" ZWJ "b", RAIN ZWJ "b",
      "a" ZWJ RAIN, RAIN "a" ZWJ RAIN, RAIN "a" EMOJI_STYLE,
      WOMAN ZWJ ZWJ WOMAN, WOMAN ZWJ EMOJI_STYLE WOMAN,
      WOMAN ZWNJ WOMAN, "a" BROWN ZWJ WOMAN,
      EMOJI_STYLE, EMOJI_STYLE RAIN, "a" EMOJI_STYLE, "a" TEXT_STYLE,
      RAIN " " EMOJI_STYLE, HEART EMOJI_STYLE EMOJI_STYLE,
      HEART TEXT_STYLE EMOJI_STYLE, "a" EMOJI_STYLE ZWJ WOMAN,
      "1" EMOJI_STYLE, "1" EMOJI_STYLE "2", "1" TEXT_STYLE KEYCAP,
      "1" EMOJI_STYLE EMOJI_STYLE KEYCAP, "1" EMOJI_STYLE KEYCAP ZWJ WOMAN,
      HEART "\xef\xb8\x80",               /* The first selector, U+FE00 */

      /* A black flag, then "gb" and the end in tags */

      "\xf0\x9f\x8f\xb4\xf3\xa0\x81\xa7\xf3\xa0\x81\xa2\xf3\xa0\x81\xbf"
    };

  all_are(right, COUNT(right), true);
  all_are(wrong, COUNT(wrong), false);

  /* After U+0000 there is no more of the name, and nothing before it that
   * is wrong
   */

  are(take_all("a", EMOJI_STYLE), UNICODE_EMOJI + 1, UNICODE_EMOJI_SUM);
  are(take_all("a", ZWJ RAIN), UNICODE_EMOJI + 1, UNICODE_EMOJI_SUM);
  are(take_all(RAIN ZWJ, ""), UNICODE_EMOJI, UNICODE_EMOJI_SUM);
}

/* Whether two names are the same, which has to be so both ways round */

static bool same(FAR const char *a, FAR const char *b)
{
  bool ret = pnut_name_same(a, b);

  assert_int_equal(pnut_name_same(b, a), ret);
  return ret;
}

/****************************************************************************
 * Name: test_name_same
 *
 * Description:
 *   Names that are the same in capitals and in small letters, of Latin with
 *   accents and of Cyrillic; and those that are not: an accent, a letter
 *   that looks the same, a letter more, a character that is not seen.  The
 *   German sharp s in capitals, and the Turkish letters i.
 *
 ****************************************************************************/

static void test_name_same(void **state)
{
  assert_true(same("Rowan", "Rowan"));
  assert_true(same("Rowan", "ROWAN"));
  assert_true(same("Ridge hut 2", "rIDGE HUT 2"));
  assert_true(same("\xc5\x81UCJA", "\xc5\x82ucja "));
  assert_true(same("ZA\xc5\xbb\xc3\x93\xc5\x81\xc4\x86",
                   "za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87"));
  assert_true(same("\xd0\x9e\xd0\xbb\xd1\x8c\xd0\xb3\xd0\xb0",
                   "\xd0\x9e\xd0\x9b\xd0\xac\xd0\x93\xd0\x90"));

  assert_false(same("Rowan", "Rowa"));
  assert_false(same("Rowan", "Rowan 2"));
  assert_false(same("Rowan", "Roman"));
  assert_false(same("\xc5\x81ucja", "Lucja"));
  assert_false(same("Zoe", "Zo\xc3\xab"));
  assert_false(same("Ilse", "Il" ZWNJ "se"));
  assert_false(same("Ilse", "Ilse" ZWNJ));

  /* Drawn alike: a mark of its own after an e; Cyrillic's ie */

  assert_false(same("Zo\xc3\xab", "Zoe\xcc\x88"));
  assert_false(same("Ilse", "Ils\xd0\xb5"));

  assert_true(same("Wei\xc3\x9f", "WEISS"));
  assert_true(same("\xc3\x9f", "sS"));
  assert_false(same("\xc3\x9f", "s"));
  assert_false(same("\xc3\x9f", "sss"));
  assert_true(same("I\xc5\x9eIK", "\xc4\xb1\xc5\x9f\xc4\xb1k"));
  assert_true(same("\xc4\xb0NCI", "inci"));

  /* Greek, which no font here has: as it is */

  assert_true(same("\xce\x91\xce\xb2", "\xce\x91\xce\xb2"));
  assert_false(same("\xce\x91\xce\xb2", "\xce\xb1\xce\xb2"));
}

/****************************************************************************
 * Name: test_name_same_spaces
 *
 * Description:
 *   Spaces of every kind around a name are left out, tabs and new lines too;
 *   those within it count.  Nothing, and spaces alone, are no name, and the
 *   same as no other.
 *
 ****************************************************************************/

static void test_name_same_spaces(void **state)
{
  static FAR const char * const blank[] =
    {
      " ", "  ", "\t", "\r\n", "\v\f", "\xc2\xa0", "\xe1\x9a\x80",
      "\xe2\x80\x80", "\xe2\x80\xaf", "\xe3\x80\x80",
      "\xe2\xa0\x80", " \t\xc2\xa0 "
    };

  char name[64];
  size_t i;

  for (i = 0; i < COUNT(blank); i++)
    {
      snprintf(name, sizeof(name), "%sRidge hut", blank[i]);
      assert_true(same("Ridge hut", name));
      snprintf(name, sizeof(name), "Ridge hut%s", blank[i]);
      assert_true(same("Ridge hut", name));
      snprintf(name, sizeof(name), "%sRidge hut%s", blank[i], blank[i]);
      assert_true(same(" ridge HUT", name));

      assert_false(same(blank[i], blank[i]));
      assert_false(same(blank[i], ""));
      assert_false(same(blank[i], "Ridge hut"));
    }

  assert_false(same("", ""));
  assert_false(same("", "Ridge hut"));
  assert_false(same("Ridge hut", "Ridgehut"));
  assert_false(same("Ridge hut", "Ridge  hut"));
  assert_false(same("Ridge hut", "Ridge\xc2\xa0hut"));
  assert_false(same("\x01" "Ridge hut", "Ridge hut"));
}

/****************************************************************************
 * Name: test_name_same_letters
 *
 * Description:
 *   Of all letters up to U+052F, each with each other: those that have one
 *   capital are the same, and no others.  Past them, each character is the
 *   same as itself.
 *
 ****************************************************************************/

static void test_name_same_letters(void **state)
{
  uint64_t sum = 0;
  int pairs = 0;
  uint32_t one;
  uint32_t other;
  char a[8];
  char b[8];

  for (one = '!'; one <= LETTERS_LAST; one++)
    {
      a[0] = '\0';
      put(a, one);
      for (other = one + 1; other <= LETTERS_LAST; other++)
        {
          b[0] = '\0';
          put(b, other);
          if (pnut_name_same(a, b))
            {
              pairs++;
              sum += (uint64_t)one * other;
            }
        }
    }

  assert_int_equal(pairs, LETTERS_PAIRS);
  assert_int_equal(sum, LETTERS_PAIRS_SUM);

  for (one = LETTERS_LAST + 1; one <= UNICODE_LAST; one++)
    {
      a[0] = 'a';
      a[1] = '\0';
      b[0] = 'A';
      b[1] = '\0';
      if (one < 0xd800 || one > 0xdfff)
        {
          put(a, one);
          put(b, one);
        }

      assert_true(pnut_name_same(a, b));
    }
}

/****************************************************************************
 * Name: test_name_same_broken
 *
 * Description:
 *   Bytes that are no UTF-8: the same as the same bytes, and as no
 *   character; a name cut inside its last character.
 *
 ****************************************************************************/

static void test_name_same_broken(void **state)
{
  assert_true(same("Rowan\xff", "ROWAN\xff"));
  assert_false(same("Rowan\xff", "Rowan\xfe"));
  assert_false(same("Rowan\xff", "Rowan"));
  assert_false(same("\xe9", "\xc3\xa9"));
  assert_false(same("\xc0\xc1", "\xe0\xe1"));
  assert_true(same("Rowan\xc5", "rowan\xc5"));
  assert_false(same("Rowan\xc5", "Rowan\xc5\x82"));
  assert_false(same("Rowan\xe2\x80", "Rowan"));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_name_scripts),
    cmocka_unit_test(test_name_broken),
    cmocka_unit_test(test_name_nothing),
    cmocka_unit_test(test_name_edges),
    cmocka_unit_test(test_name_hidden),
    cmocka_unit_test(test_name_non_joiner),
    cmocka_unit_test(test_name_virama),
    cmocka_unit_test(test_name_emoji),
    cmocka_unit_test(test_name_same),
    cmocka_unit_test(test_name_same_spaces),
    cmocka_unit_test(test_name_same_letters),
    cmocka_unit_test(test_name_same_broken),
  };

  return cmocka_run_group_tests_name("name", tests, NULL, NULL);
}

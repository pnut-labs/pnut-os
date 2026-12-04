/****************************************************************************
 * pnut-os/tests/unit/test_netradio_name.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Radio app's stations' words as the fonts draw them: Latin kept,
 * Cyrillic spelled in Latin letters, the rest dropped, and a title made of
 * the country and the tags for a name with nothing left.  Every name is
 * made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <cmocka.h>

#include "netradio_name.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Whether text holds only what the system UI draws as it is (describe.c's
 * describe_drawn: ASCII but the backslash, Latin-1 and Latin Extended-A
 * but the no-break space and the soft hyphen, a few punctuation marks)
 */

static bool drawn_only(FAR const char *s)
{
  static const uint32_t more[] =
  {
    0x2013, 0x2014, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2026,
    0x20ac, 0x2190, 0x2192
  };

  FAR const uint8_t *p = (FAR const uint8_t *)s;
  uint32_t cp;
  size_t i;
  int len;
  int k;
  bool ok;

  while (*p != '\0')
    {
      len = *p < 0x80 ? 1 : (*p & 0xe0) == 0xc0 ? 2 :
            (*p & 0xf0) == 0xe0 ? 3 : (*p & 0xf8) == 0xf0 ? 4 : 0;
      if (len == 0)
        {
          return false;
        }

      cp = len == 1 ? p[0] : len == 2 ? p[0] & 0x1f :
           len == 3 ? p[0] & 0x0f : p[0] & 0x07;
      for (k = 1; k < len; k++)
        {
          if ((p[k] & 0xc0) != 0x80)
            {
              return false;
            }

          cp = cp << 6 | (p[k] & 0x3f);
        }

      ok = (cp >= 0x20 && cp < 0x7f && cp != '\\') ||
           (cp > 0xa0 && cp <= 0x17f && cp != 0xad);
      for (i = 0; !ok && i < sizeof(more) / sizeof(more[0]); i++)
        {
          ok = cp == more[i];
        }

      if (!ok)
        {
          return false;
        }

      p += len;
    }

  return true;
}

static void check(FAR const char *in, FAR const char *want, int letters)
{
  char out[NETRADIO_NAME_MAX];

  assert_int_equal(netradio_name_drawn(in, out, sizeof(out)), letters);
  assert_string_equal(out, want);
  assert_true(drawn_only(out));
}

static void station(FAR struct netradio_station_s *st,
                    FAR const char *name, FAR const char *tags,
                    FAR const char *country)
{
  memset(st, 0, sizeof(*st));
  strcpy(st->name, name);
  strcpy(st->tags, tags);
  strcpy(st->country, country);
}

/****************************************************************************
 * Name: test_name_latin
 *
 * Description:
 *   What the fonts draw stays as it is: ASCII, Latin-1 and Latin
 *   Extended-A, the dashes and quotes; a backslash, which the system UI
 *   would show as \x5C, is a slash.
 ****************************************************************************/

static void test_name_latin(void **state)
{
  check("Kiwi Jazz Lounge", "Kiwi Jazz Lounge", 14);
  check("Caf\xc3\xa9 \xc5\x81\xc3\xb3" "d\xc5\xba FM",
        "Caf\xc3\xa9 \xc5\x81\xc3\xb3" "d\xc5\xba FM", 10);
  check("Kiwi \xe2\x80\x93 \xe2\x80\x9c" "Late\xe2\x80\x9d 24/7",
        "Kiwi \xe2\x80\x93 \xe2\x80\x9c" "Late\xe2\x80\x9d 24/7", 11);
  check("AC\\DC Hits", "AC/DC Hits", 8);
  check("", "", 0);
}

/****************************************************************************
 * Name: test_name_cyrillic
 *
 * Description:
 *   Cyrillic letters spelled in Latin ones (Zh, Kh, Ts, Ch, Sh, Shch, Yu,
 *   Ya; the hard and soft signs as nothing), capitals as capitals; a
 *   letter of two or more in a word of capitals all capitals.
 ****************************************************************************/

static void test_name_cyrillic(void **state)
{
  /* Радио Кедр */

  check("\xd0\xa0\xd0\xb0\xd0\xb4\xd0\xb8\xd0\xbe "
        "\xd0\x9a\xd0\xb5\xd0\xb4\xd1\x80", "Radio Kedr", 9);

  /* Щука ФМ, Жёлудь, Юла Хит */

  check("\xd0\xa9\xd1\x83\xd0\xba\xd0\xb0 \xd0\xa4\xd0\x9c",
        "Shchuka FM", 9);
  check("\xd0\x96\xd1\x91\xd0\xbb\xd1\x83\xd0\xb4\xd1\x8c", "Zhyolud", 7);
  check("\xd0\xae\xd0\xbb\xd0\xb0 \xd0\xa5\xd0\xb8\xd1\x82",
        "Yula Khit", 8);

  /* ЖУРАВЛЬ ШАНС, its capitals; Ш alone */

  check("\xd0\x96\xd0\xa3\xd0\xa0\xd0\x90\xd0\x92\xd0\x9b\xd0\xac "
        "\xd0\xa8\xd0\x90\xd0\x9d\xd0\xa1", "ZHURAVL SHANS", 12);
  check("\xd0\xa8", "Sh", 2);

  /* Ukrainian's: Їжак Ґава Є */

  check("\xd0\x87\xd0\xb6\xd0\xb0\xd0\xba \xd2\x90\xd0\xb0\xd0\xb2\xd0\xb0"
        " \xd0\x84", "Yizhak Gava Ye", 12);

  /* Mixed with Latin: Радио Кедр (Kedr FM) */

  check("\xd0\xa0\xd0\xb0\xd0\xb4\xd0\xb8\xd0\xbe "
        "\xd0\x9a\xd0\xb5\xd0\xb4\xd1\x80 (Kedr FM)",
        "Radio Kedr (Kedr FM)", 15);
}

/****************************************************************************
 * Name: test_name_dropped
 *
 * Description:
 *   Arabic, Greek and emoji dropped, and what is left tidied: runs of
 *   spaces one, empty brackets out, separators at the ends trimmed, one
 *   pair of brackets round the whole taken off; nothing left at all for a
 *   name in Arabic alone.
 ****************************************************************************/

static void test_name_dropped(void **state)
{
  /* إذاعة النخيل: Arabic alone */

  check("\xd8\xa5\xd8\xb0\xd8\xa7\xd8\xb9\xd8\xa9 "
        "\xd8\xa7\xd9\x84\xd9\x86\xd8\xae\xd9\x8a\xd9\x84", "", 0);

  /* راديو النخيل - Palm Radio; راديو (Palm FM) */

  check("\xd8\xb1\xd8\xa7\xd8\xaf\xd9\x8a\xd9\x88 "
        "\xd8\xa7\xd9\x84\xd9\x86\xd8\xae\xd9\x8a\xd9\x84 - Palm Radio",
        "Palm Radio", 9);
  check("\xd8\xb1\xd8\xa7\xd8\xaf\xd9\x8a\xd9\x88 (Palm FM)", "Palm FM", 6);

  /* Ράδιο Ελιά 99: the number alone left */

  check("\xce\xa1\xce\xac\xce\xb4\xce\xb9\xce\xbf "
        "\xce\x95\xce\xbb\xce\xb9\xce\xac 99", "99", 2);

  /* An emoji, a no-break space, a soft hyphen, separators at the ends */

  check("Kiwi \xf0\x9f\x93\xbb FM", "Kiwi FM", 6);
  check("Kiwi\xc2\xa0" "FM", "Kiwi FM", 6);
  check("Ki\xc2\xadwi", "Kiwi", 4);
  check(" - Kiwi FM | ", "Kiwi FM", 6);
  check("\xe2\x80\xa2 Kiwi FM \xc2\xb7", "Kiwi FM", 6);
  check("Kiwi () [ ] FM", "Kiwi FM", 6);
  check("(Kiwi) FM (Live)", "(Kiwi) FM (Live)", 10);
}

/****************************************************************************
 * Name: test_name_cut
 *
 * Description:
 *   Longer than the buffer: cut at a whole character, its end an
 *   ellipsis.
 ****************************************************************************/

static void test_name_cut(void **state)
{
  char out[12];

  netradio_name_drawn("Kiwi Jazz Lounge Late", out, sizeof(out));
  assert_string_equal(out, "Kiwi Jaz\xe2\x80\xa6");
  netradio_name_drawn("Caf\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9 FM", out, 9);
  assert_string_equal(out, "Caf\xc3\xa9\xe2\x80\xa6");
  assert_true(drawn_only(out));

  /* Щ spelled Shch, then cut */

  netradio_name_drawn("Abcd\xd0\xa9\xd0\xa9\xd0\xa9", out, 10);
  assert_true(drawn_only(out));
  assert_true(strlen(out) < 10);

  netradio_name_cut("Kiwi", out, 5);
  assert_string_equal(out, "Kiwi");
  netradio_name_cut("Kiwis", out, 5);
  assert_string_equal(out, "K\xe2\x80\xa6");
}

/****************************************************************************
 * Name: test_name_tags
 *
 * Description:
 *   Tags joined by commas, three at most, the empty ones out, Cyrillic
 *   ones spelled; whole tags as many as fit.
 ****************************************************************************/

static void test_name_tags(void **state)
{
  char out[NETRADIO_TAGS_MAX];

  netradio_name_tags("jazz,smooth jazz,lounge,chill", out, sizeof(out));
  assert_string_equal(out, "jazz, smooth jazz, lounge");
  netradio_name_tags(",, jazz , ,", out, sizeof(out));
  assert_string_equal(out, "jazz");

  /* новости,музыка; Arabic alone, left out */

  netradio_name_tags("\xd0\xbd\xd0\xbe\xd0\xb2\xd0\xbe\xd1\x81\xd1\x82\xd0"
                     "\xb8,\xd0\xbc\xd1\x83\xd0\xb7\xd1\x8b\xd0\xba\xd0\xb0,"
                     "\xd8\xa3\xd8\xae\xd8\xa8\xd8\xa7\xd8\xb1", out,
                     sizeof(out));
  assert_string_equal(out, "novosti, muzyka");

  netradio_name_tags("jazz,smooth", out, 10);
  assert_string_equal(out, "jazz");
  netradio_name_tags("experimental", out, 8);
  assert_string_equal(out, "expe\xe2\x80\xa6");
  netradio_name_tags("", out, sizeof(out));
  assert_string_equal(out, "");
}

/****************************************************************************
 * Name: test_name_title
 *
 * Description:
 *   A title: the name drawn; for a name with fewer than two letters or
 *   digits left, the country and the tags, the word for a station and the
 *   country, or the word alone.
 ****************************************************************************/

static void test_name_title(void **state)
{
  struct netradio_station_s st;
  char out[49];

  station(&st, "Kiwi Jazz", "jazz", "ZZ");
  assert_true(netradio_name_title(&st, "Station", out, sizeof(out)));
  assert_string_equal(out, "Kiwi Jazz");

  /* إذاعة النخيل: Arabic alone */

  station(&st, "\xd8\xa5\xd8\xb0\xd8\xa7\xd8\xb9\xd8\xa9 "
          "\xd8\xa7\xd9\x84\xd9\x86\xd8\xae\xd9\x8a\xd9\x84",
          "news,talk", "XQ");
  assert_false(netradio_name_title(&st, "Station", out, sizeof(out)));
  assert_string_equal(out, "XQ \xc2\xb7 news, talk");

  st.tags[0] = '\0';
  assert_false(netradio_name_title(&st, "Station", out, sizeof(out)));
  assert_string_equal(out, "Station \xc2\xb7 XQ");

  st.country[0] = '\0';
  assert_false(netradio_name_title(&st, "Station", out, sizeof(out)));
  assert_string_equal(out, "Station");

  strcpy(st.tags, "news");
  assert_false(netradio_name_title(&st, "Station", out, sizeof(out)));
  assert_string_equal(out, "news");

  /* One letter is not a name */

  station(&st, "\xd8\xb1 1", "", "XQ");
  assert_false(netradio_name_title(&st, "Station", out, sizeof(out)));
  assert_string_equal(out, "Station \xc2\xb7 XQ");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_name_latin),
    cmocka_unit_test(test_name_cyrillic),
    cmocka_unit_test(test_name_dropped),
    cmocka_unit_test(test_name_cut),
    cmocka_unit_test(test_name_tags),
    cmocka_unit_test(test_name_title),
  };

  return cmocka_run_group_tests_name("netradio_name", tests, NULL, NULL);
}

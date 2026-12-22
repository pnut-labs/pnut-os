/****************************************************************************
 * pnut-os/tests/unit/test_units.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Measures in the owner's units (pnut/units.h): converted against known
 * pairs, both ways, at their limits; written with their signs; the names
 * in the packs' languages, from the library's own catalogue.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmocka.h>
#include <libintl.h>

#include <pnut/units.h>

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A pair known from the units' definitions, each with 1 decimal: a metric
 * measure, another unit's, and what that one, rounded, gives back
 */

struct pair_s
{
  int32_t metric;
  int from;
  int32_t other;
  int to;
  int32_t back;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct pair_s g_pairs[] =
{
  { 0, PNUT_UNIT_C, 320, PNUT_UNIT_F, 0 },
  { 1000, PNUT_UNIT_C, 2120, PNUT_UNIT_F, 1000 },
  { -400, PNUT_UNIT_C, -400, PNUT_UNIT_F, -400 },
  { -178, PNUT_UNIT_C, 0, PNUT_UNIT_F, -178 },
  { 100, PNUT_UNIT_MPS, 360, PNUT_UNIT_KMH, 100 },
  { 1000, PNUT_UNIT_MPS, 2237, PNUT_UNIT_MPH, 1000 },
  { 1000, PNUT_UNIT_MPS, 1944, PNUT_UNIT_KN, 1000 },
  { 254, PNUT_UNIT_MM, 10, PNUT_UNIT_IN, 254 },
  { 254, PNUT_UNIT_CM, 100, PNUT_UNIT_IN, 254 },
  { 16500, PNUT_UNIT_M, 54134, PNUT_UNIT_FT, 16500 },
  { 10133, PNUT_UNIT_HPA, 7600, PNUT_UNIT_MMHG, 10132 },
  { 10133, PNUT_UNIT_HPA, 299, PNUT_UNIT_INHG, 10125 }
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The slot holding the pack of lang, LANG set to it; English for NULL */

static void slot(FAR const char *lang)
{
  char path[256];
  char pack[256];

  mkdir(CONFIG_LIBC_LOCALE_PATH, 0755);
  snprintf(path, sizeof(path), "%s/pl", CONFIG_LIBC_LOCALE_PATH);
  unlink(path);
  snprintf(path, sizeof(path), "%s/fr", CONFIG_LIBC_LOCALE_PATH);
  unlink(path);
  if (lang == NULL)
    {
      unsetenv("LANG");
      return;
    }

  snprintf(path, sizeof(path), "%s/%s", CONFIG_LIBC_LOCALE_PATH, lang);
  snprintf(pack, sizeof(pack), "%s/%s", PACKS_DIR, lang);
  assert_int_equal(symlink(pack, path), 0);
  setenv("LANG", lang, 1);
}

static void check_text(int32_t value, int decimals, int unit, char decimal,
                       FAR const char *want)
{
  char buf[PNUT_UNIT_TEXT_MAX];

  assert_ptr_equal(pnut_unit_format(buf, sizeof(buf), value, decimals,
                                    unit, decimal), buf);
  assert_string_equal(buf, want);
}

/****************************************************************************
 * Name: test_convert
 *
 * Description:
 *   Each unit against a known pair, there and back.
 ****************************************************************************/

static void test_convert(void **state)
{
  size_t i;

  for (i = 0; i < sizeof(g_pairs) / sizeof(g_pairs[0]); i++)
    {
      assert_int_equal(pnut_unit_convert(g_pairs[i].metric, 1, g_pairs[i].from,
                                         1, g_pairs[i].to), g_pairs[i].other);
      assert_int_equal(pnut_unit_convert(g_pairs[i].other, 1, g_pairs[i].to,
                                         1, g_pairs[i].from), g_pairs[i].back);
    }

  /* Any unit is itself, and the decimals change */

  for (i = 0; i < PNUT_UNITS; i++)
    {
      assert_int_equal(pnut_unit_convert(-1234, 2, i, 2, i), -1234);
      assert_int_equal(pnut_unit_convert(-1234, 2, i, 0, i), -12);
    }
}

/****************************************************************************
 * Name: test_convert_edges
 *
 * Description:
 *   Rounded half away from zero; the largest values, in the units whose
 *   fractions multiply furthest, right and of the right sign; units of two
 *   kinds, or none, 0.
 ****************************************************************************/

static void test_convert_edges(void **state)
{
  assert_int_equal(pnut_unit_convert(5, 1, PNUT_UNIT_C, 0, PNUT_UNIT_C),
                   1);
  assert_int_equal(pnut_unit_convert(-5, 1, PNUT_UNIT_C, 0, PNUT_UNIT_C),
                   -1);
  assert_int_equal(pnut_unit_convert(4, 1, PNUT_UNIT_C, 0, PNUT_UNIT_C),
                   0);
  assert_int_equal(pnut_unit_convert(-4, 1, PNUT_UNIT_C, 0, PNUT_UNIT_C),
                   0);

  /* An inch of mercury is 25.4 mm of it: 10^7 mmHg is 393,700.787 inHg,
   * here to the constants' 5 parts in a million
   */

  assert_in_range(pnut_unit_convert(PNUT_UNIT_VALUE_MAX, 0, PNUT_UNIT_MMHG,
                                    3, PNUT_UNIT_INHG),
                  393700787 - 2000, 393700787 + 2000);
  assert_in_range(-pnut_unit_convert(-PNUT_UNIT_VALUE_MAX, 0,
                                     PNUT_UNIT_MMHG, 3, PNUT_UNIT_INHG),
                  393700787 - 2000, 393700787 + 2000);
  assert_int_equal(pnut_unit_convert(INT32_MAX, 0, PNUT_UNIT_MPS, 0,
                                     PNUT_UNIT_KMH), 36000000);
  assert_int_equal(pnut_unit_convert(INT32_MIN, 0, PNUT_UNIT_MPS, 0,
                                     PNUT_UNIT_KMH), -36000000);

  /* Past an int32_t: the nearest one */

  assert_int_equal(pnut_unit_convert(PNUT_UNIT_VALUE_MAX, 0, PNUT_UNIT_M,
                                     3, PNUT_UNIT_MM), INT32_MAX);

  assert_int_equal(pnut_unit_convert(100, 0, PNUT_UNIT_C, 0,
                                     PNUT_UNIT_KMH), 0);
  assert_int_equal(pnut_unit_convert(100, 0, PNUT_UNITS, 0, PNUT_UNIT_C),
                   0);
  assert_int_equal(pnut_unit_convert(100, 0, PNUT_UNIT_C, 0, -1), 0);
}

/****************************************************************************
 * Name: test_units_for
 *
 * Description:
 *   The unit each metric one is shown in: metric's own, then an owner's of
 *   each other kind.
 ****************************************************************************/

static void test_units_for(void **state)
{
  static const int metric[] =
  {
    PNUT_UNIT_C, PNUT_UNIT_MPS, PNUT_UNIT_MM, PNUT_UNIT_CM, PNUT_UNIT_M,
    PNUT_UNIT_HPA
  };

  struct pnut_units_s u;
  size_t i;

  pnut_units_metric(&u);
  assert_int_equal(u.decimal, '.');
  for (i = 0; i < sizeof(metric) / sizeof(metric[0]); i++)
    {
      assert_int_equal(pnut_units_for(&u, metric[i]), metric[i]);
    }

  u.temperature = PNUT_UNIT_F;
  u.speed       = PNUT_UNIT_KN;
  u.length      = PNUT_UNIT_IN;
  u.pressure    = PNUT_UNIT_MMHG;
  assert_int_equal(pnut_units_for(&u, PNUT_UNIT_C), PNUT_UNIT_F);
  assert_int_equal(pnut_units_for(&u, PNUT_UNIT_MPS), PNUT_UNIT_KN);
  assert_int_equal(pnut_units_for(&u, PNUT_UNIT_MM), PNUT_UNIT_IN);
  assert_int_equal(pnut_units_for(&u, PNUT_UNIT_CM), PNUT_UNIT_IN);
  assert_int_equal(pnut_units_for(&u, PNUT_UNIT_M), PNUT_UNIT_FT);
  assert_int_equal(pnut_units_for(&u, PNUT_UNIT_HPA), PNUT_UNIT_MMHG);
  assert_int_equal(pnut_units_for(&u, PNUT_UNIT_KMH), PNUT_UNIT_KMH);
}

/****************************************************************************
 * Name: test_format
 *
 * Description:
 *   Written: a temperature with its degree alone, the minus the text's
 *   own, none for a zero, the decimals' zeros kept, the owner's decimal
 *   sign; a buffer too small never overrun.
 ****************************************************************************/

static void test_format(void **state)
{
  char small[4];

  slot(NULL);
  check_text(4, 0, PNUT_UNIT_C, '.', "4\xc2\xb0");
  check_text(-12, 0, PNUT_UNIT_F, '.', "\xe2\x88\x92""12\xc2\xb0");
  check_text(0, 0, PNUT_UNIT_C, '.', "0\xc2\xb0");
  check_text(5, 0, PNUT_UNIT_MPS, '.', "5 m/s");
  check_text(125, 1, PNUT_UNIT_KMH, ',', "12,5 km/h");
  check_text(4, 2, PNUT_UNIT_IN, '.', "0.04 in");
  check_text(-5, 1, PNUT_UNIT_MM, ',', "\xe2\x88\x92""0,5 mm");
  check_text(1012, 0, PNUT_UNIT_HPA, '.', "1012 hPa");
  check_text(INT32_MIN, 0, PNUT_UNIT_M, '.',
             "\xe2\x88\x92""2147483648 m");

  pnut_unit_format(small, sizeof(small), 123456, 0, PNUT_UNIT_MM, '.');
  assert_string_equal(small, "123");

  assert_string_equal(pnut_unit_name(PNUT_UNIT_C), "\xc2\xb0""C");
  assert_string_equal(pnut_unit_name(PNUT_UNIT_INHG), "inHg");
  assert_string_equal(pnut_unit_name(PNUT_UNITS), "");
  assert_string_equal(pnut_unit_name(-1), "");
}

/****************************************************************************
 * Name: test_languages
 *
 * Description:
 *   The names in French and Polish, for a program of another domain.
 ****************************************************************************/

static void test_languages(void **state)
{
  textdomain("org.example.app");

  slot("fr");
  check_text(12, 0, PNUT_UNIT_KN, ',', "12 nd");
  check_text(15, 1, PNUT_UNIT_IN, ',', "1,5 po");
  check_text(20, 0, PNUT_UNIT_MPH, ',', "20 mi/h");

  slot("pl");
  check_text(12, 0, PNUT_UNIT_KN, ',', "12 w.");
  check_text(5, 0, PNUT_UNIT_MPS, ',', "5 m/s");
  slot(NULL);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_convert),
    cmocka_unit_test(test_convert_edges),
    cmocka_unit_test(test_units_for),
    cmocka_unit_test(test_format),
    cmocka_unit_test(test_languages)
  };

  return cmocka_run_group_tests_name("units", tests, NULL, NULL);
}

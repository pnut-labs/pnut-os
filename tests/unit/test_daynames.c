/****************************************************************************
 * pnut-os/tests/unit/test_daynames.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The days' and months' names for the apps (pnut/daynames.h): every form
 * in English; and in the packs' languages, from the library's own
 * catalogue, for a program whose domain is its own (an app's), with no
 * catalogue of that domain at all.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmocka.h>
#include <libintl.h>

#include <pnut/daynames.h>

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The slot holding the pack of lang (the top-level Makefile's `make
 * packs`), LANG set to it; English, LANG unset, for NULL
 */

static void slot(FAR const char *lang)
{
  char path[256];
  char pack[256];

  mkdir(CONFIG_LIBC_LOCALE_PATH, 0755);
  snprintf(path, sizeof(path), "rm -rf %s/pl %s/fr",
           CONFIG_LIBC_LOCALE_PATH, CONFIG_LIBC_LOCALE_PATH);
  assert_int_equal(system(path), 0);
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

/****************************************************************************
 * Name: test_english
 *
 * Description:
 *   Every form of a weekday's and a month's name in English; one out of
 *   range is Sunday's or January's.
 ****************************************************************************/

static void test_english(void **state)
{
  slot(NULL);
  textdomain("org.example.app");

  assert_string_equal(pnut_weekday_name(2, PNUT_DAYNAME_SHORT), "Tue");
  assert_string_equal(pnut_weekday_name(2, PNUT_DAYNAME_FULL), "Tuesday");
  assert_string_equal(pnut_weekday_name(2, PNUT_DAYNAME_INITIAL), "T");
  assert_string_equal(pnut_weekday_name(2, PNUT_DAYNAME_IN_DATE),
                      "Tuesday");
  assert_string_equal(pnut_weekday_name(0, PNUT_DAYNAME_SHORT), "Sun");
  assert_string_equal(pnut_weekday_name(6, PNUT_DAYNAME_FULL), "Saturday");
  assert_string_equal(pnut_weekday_name(7, PNUT_DAYNAME_SHORT), "Sun");
  assert_string_equal(pnut_weekday_name(-1, PNUT_DAYNAME_FULL), "Sunday");

  assert_string_equal(pnut_month_name(8, PNUT_DAYNAME_SHORT), "Sep");
  assert_string_equal(pnut_month_name(8, PNUT_DAYNAME_FULL), "September");
  assert_string_equal(pnut_month_name(8, PNUT_DAYNAME_IN_DATE),
                      "September");
  assert_string_equal(pnut_month_name(8, PNUT_DAYNAME_INITIAL), "Sep");
  assert_string_equal(pnut_month_name(11, PNUT_DAYNAME_FULL), "December");
  assert_string_equal(pnut_month_name(12, PNUT_DAYNAME_SHORT), "Jan");
  assert_string_equal(pnut_month_name(-3, PNUT_DAYNAME_FULL), "January");
}

/****************************************************************************
 * Name: test_polish
 *
 * Description:
 *   In Polish, for an app's program: the heading's month (Wrzesień), the
 *   one in a date (września), the weekdays' short, full and initial.
 ****************************************************************************/

static void test_polish(void **state)
{
  slot("pl");
  textdomain("org.example.app");

  assert_string_equal(pnut_month_name(8, PNUT_DAYNAME_FULL),
                      "Wrzesie\xc5\x84");
  assert_string_equal(pnut_month_name(8, PNUT_DAYNAME_IN_DATE),
                      "wrze\xc5\x9bnia");
  assert_string_equal(pnut_month_name(8, PNUT_DAYNAME_SHORT), "wrz");
  assert_string_equal(pnut_weekday_name(2, PNUT_DAYNAME_SHORT), "wt.");
  assert_string_equal(pnut_weekday_name(2, PNUT_DAYNAME_FULL), "Wtorek");
  assert_string_equal(pnut_weekday_name(2, PNUT_DAYNAME_INITIAL), "W");
  assert_string_equal(pnut_weekday_name(0, PNUT_DAYNAME_INITIAL), "N");

  slot(NULL);
}

/****************************************************************************
 * Name: test_french
 *
 * Description:
 *   In French, with the program's domain the system UI's: the library's
 *   names all the same.
 ****************************************************************************/

static void test_french(void **state)
{
  slot("fr");
  textdomain("pnut-ui");

  assert_string_equal(pnut_month_name(8, PNUT_DAYNAME_FULL), "Septembre");
  assert_string_equal(pnut_month_name(8, PNUT_DAYNAME_IN_DATE),
                      "septembre");
  assert_string_equal(pnut_month_name(8, PNUT_DAYNAME_SHORT), "sept.");
  assert_string_equal(pnut_weekday_name(2, PNUT_DAYNAME_SHORT), "mar.");
  assert_string_equal(pnut_weekday_name(2, PNUT_DAYNAME_FULL), "Mardi");
  assert_string_equal(pnut_weekday_name(1, PNUT_DAYNAME_INITIAL), "L");

  slot(NULL);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_english),
    cmocka_unit_test(test_polish),
    cmocka_unit_test(test_french),
  };

  return cmocka_run_group_tests_name("daynames", tests, NULL, NULL);
}

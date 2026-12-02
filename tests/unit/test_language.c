/****************************************************************************
 * pnut-os/tests/unit/test_language.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The language a program uses (RFC 0017, #88): English, or the pack in
 * the slot that the slot's language file names; set as LANG for gettext.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmocka.h>

#include <pnut/language.h>

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[] = "/tmp/pnut-language-XXXXXX";

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void put(FAR const char *rel, FAR const char *text)
{
  char path[160];
  FILE *f;

  snprintf(path, sizeof(path), "%s/%s", g_dir, rel);
  f = fopen(path, "w");
  assert_non_null(f);
  fputs(text, f);
  fclose(f);
}

static void pack(FAR const char *lang, FAR const char *name)
{
  char path[160];

  snprintf(path, sizeof(path), "%s/%s", g_dir, lang);
  assert_int_equal(mkdir(path, 0755), 0);
  snprintf(path, sizeof(path), "%s/%s/LC_MESSAGES", g_dir, lang);
  assert_int_equal(mkdir(path, 0755), 0);
  if (name != NULL)
    {
      snprintf(path, sizeof(path), "%s/name", lang);
      put(path, name);
    }
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-language-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  unsetenv("LANG");
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
  unsetenv("LANG");
  return 0;
}

/****************************************************************************
 * Name: test_language_english
 *
 * Description:
 *   No choice, a choice of a language not in the slot, a name that is no
 *   language's: English, LANG unset.
 ****************************************************************************/

static void test_language_english(void **state)
{
  char lang[PNUT_LANGUAGE_MAX];

  assert_int_equal(pnut_language_load(g_dir, lang, sizeof(lang)), -ENOENT);
  assert_string_equal(lang, "");
  pnut_language_apply(g_dir);
  assert_null(getenv("LANG"));

  put("language", "pl\n");                /* No pack */
  assert_int_equal(pnut_language_load(g_dir, lang, sizeof(lang)), -ENOENT);
  pnut_language_apply(g_dir);
  assert_null(getenv("LANG"));

  pack("pl", "Polski\n");
  put("language", "../pl\n");             /* Not a language's code */
  assert_int_equal(pnut_language_load(g_dir, lang, sizeof(lang)), -EINVAL);
  pnut_language_apply(g_dir);
  assert_null(getenv("LANG"));
}

/****************************************************************************
 * Name: test_language_pack
 *
 * Description:
 *   The choice of the pack in the slot: LANG is its code; chosen anew,
 *   written; English chosen, the file goes.
 ****************************************************************************/

static void test_language_pack(void **state)
{
  char lang[PNUT_LANGUAGE_MAX];
  char path[160];

  pack("pl", "Polski\n");
  assert_int_equal(pnut_language_choose(g_dir, "pl"), 0);
  assert_int_equal(pnut_language_load(g_dir, lang, sizeof(lang)), 0);
  assert_string_equal(lang, "pl");
  pnut_language_apply(g_dir);
  assert_string_equal(getenv("LANG"), "pl");

  assert_int_equal(pnut_language_choose(g_dir, "x/y"), -EINVAL);
  assert_int_equal(pnut_language_choose(g_dir, NULL), 0);
  snprintf(path, sizeof(path), "%s/language", g_dir);
  assert_int_not_equal(access(path, F_OK), 0);
  pnut_language_apply(g_dir);
  assert_null(getenv("LANG"));

  pack("pt_BR", NULL);
  put("language", "pt_BR");
  assert_int_equal(pnut_language_load(g_dir, lang, sizeof(lang)), 0);
  assert_string_equal(lang, "pt_BR");
}

/****************************************************************************
 * Name: test_language_installed
 *
 * Description:
 *   The pack in the slot, by its code and the name it gives itself; none
 *   in an empty slot; a directory that is no pack's is passed over.
 ****************************************************************************/

static void test_language_installed(void **state)
{
  char lang[PNUT_LANGUAGE_MAX];
  char name[PNUT_LANGUAGE_NAME_MAX];
  char path[160];

  assert_int_equal(pnut_language_installed(g_dir, lang, sizeof(lang), name,
                                           sizeof(name)), -ENOENT);
  snprintf(path, sizeof(path), "%s/notes", g_dir);
  assert_int_equal(mkdir(path, 0755), 0);
  put("language", "pl");
  assert_int_equal(pnut_language_installed(g_dir, lang, sizeof(lang), name,
                                           sizeof(name)), -ENOENT);
  pack("fr", "Fran\xc3\xa7" "ais\n");
  assert_int_equal(pnut_language_installed(g_dir, lang, sizeof(lang), name,
                                           sizeof(name)), 0);
  assert_string_equal(lang, "fr");
  assert_string_equal(name, "Fran\xc3\xa7" "ais");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_language_english, setup, teardown),
    cmocka_unit_test_setup_teardown(test_language_pack, setup, teardown),
    cmocka_unit_test_setup_teardown(test_language_installed, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("language", tests, NULL, NULL);
}

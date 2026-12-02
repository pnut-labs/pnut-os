/****************************************************************************
 * pnut-os/tests/unit/test_ui_text.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The system UI's text without a catalogue (RFC 0017): the English, its
 * plural by the English rule, a text in a context without its context
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include <cmocka.h>

#include "text.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void test_text_english(void **state)
{
  static FAR const char * const days[2] =
  {
    NC_("weekday-short", "Sun"), NC_("weekday-short", "Mon")
  };

  char buf[40];

  assert_string_equal(_("Cancel"), "Cancel");
  assert_string_equal(NG_("%u app", "%u apps", 1), "%u app");
  assert_string_equal(NG_("%u app", "%u apps", 0), "%u apps");
  assert_string_equal(NG_("%u app", "%u apps", 2), "%u apps");
  assert_string_equal(C_("month-short", "Nov"), "Nov");
  assert_string_equal(ui_trk(days[1]), "Mon");

  snprintf(buf, sizeof(buf), UI_T_FOLDER_APPS(1), 1u);
  assert_string_equal(buf, "FOLDER \xc2\xb7 1 APP");
  snprintf(buf, sizeof(buf), UI_T_FOLDER_APPS(5), 5u);
  assert_string_equal(buf, "FOLDER \xc2\xb7 5 APPS");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_text_english),
  };

  return cmocka_run_group_tests_name("ui_text", tests, NULL, NULL);
}

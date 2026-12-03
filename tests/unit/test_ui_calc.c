/****************************************************************************
 * pnut-os/tests/unit/test_ui_calc.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Calculator app's screen as the system UI draws it: built by the
 * app's own code (calcapp_build) from a made-up history, sent by a fake
 * app, drawn, and kept as tests/screens/calc-*.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "calcapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CALCULATOR  "org.pnut.calculator"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_READOUT,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM
};

/* The app's state its screen is built from, made up for each test */

static FAR struct calcapp_s *g_d;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void connect_app(void)
{
  input_set_layout(&g_input, "blackberry-q20");
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 32);
}

static void send(void)
{
  calcapp_build(g_d);
  app_send_show(&g_app, &g_d->show);
}

static void line(FAR const char *left, FAR const char *right)
{
  strcpy(g_d->lines[g_d->nlines].left, left);
  strcpy(g_d->lines[g_d->nlines].right, right);
  g_d->nlines++;
}

/* CA1 in Polish: two sums done, the third being typed, what it comes to */

static void sums(void)
{
  calcapp_language(g_d, "pl");
  line("2 \xc3\x97 14,90", "= 29,8");
  line("29,8 + 18", "= 47,8");
  strcpy(g_d->typed, "47,8\xc3\xb7" "3");
  strcpy(g_d->result, "= 15,9333333333");
  send();
}

/* A sum that gives no result: the large line empty, why under it */

static void error(void)
{
  calcapp_language(g_d, "pl");
  line("2 \xc3\x97 14,90", "= 29,8");
  strcpy(g_d->typed, "29,8\xc3\xb7" "0");
  g_d->result[0] = '\0';
  strcpy(g_d->note, "Can\xe2\x80\x99t divide by 0");
  send();
}

static void ask_clear(void)
{
  calcapp_build_clear(g_d);
  app_send_show(&g_app, &g_d->show);
}

static void options(void)
{
  key(KEYMAP_F1, true);
}

static void img_first(void)
{
  save("calc-first");
}

static void img_sums(void)
{
  save("calc");
}

static void img_error(void)
{
  save("calc-error");
}

static void img_options(void)
{
  save("calc-options");
}

static void img_clear(void)
{
  save("calc-clear");
}

static int setup(void **state)
{
  fake_setup(state);
  strcpy(g_named, CALCULATOR);
  g_manifest_name = "Calculator";
  write_manifest(CALCULATOR, "calculator", 2, g_templates);
  g_d = calloc(1, sizeof(*g_d));
  assert_non_null(g_d);
  calcapp_init(g_d);
  return 0;
}

static int teardown(void **state)
{
  free(g_d);
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_calc_first
 *
 * Description:
 *   As first opened (calculator.md's missing designs): no history, the
 *   large line 0, the hint over the touch row, EN · 1.5.
 ****************************************************************************/

static void test_calc_first(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, send },
    { 900, img_first },
    { 950, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_calc_sums
 *
 * Description:
 *   CA1: the history over the hairline, the sum being typed at the right,
 *   what it comes to large, PL · 1,5; Options (Clear history, H); its
 *   Confirm.
 ****************************************************************************/

static void test_calc_sums(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, sums },
    { 900, img_sums },
    { 950, options },
    { 1900, img_options },
    { 1950, options },
    { 2000, ask_clear },
    { 2900, img_clear },
    { 2950, NULL },
  };

  run(steps, 10);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_calc_error
 *
 * Description:
 *   Can't calculate (calculator.md's missing designs): the large line
 *   empty, the sum kept, why under it.
 ****************************************************************************/

static void test_calc_error(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, error },
    { 900, img_error },
    { 950, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_calc_first, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calc_sums, setup, teardown),
    cmocka_unit_test_setup_teardown(test_calc_error, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_calc", tests, NULL, NULL);
}

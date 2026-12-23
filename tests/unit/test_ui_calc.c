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
 * Name: test_calc_ghosts
 *
 * Description:
 *   The app itself, a full refresh due each time: a sum typed and what it
 *   comes to, partial; Enter, the result carried on into the line, full;
 *   the next sum typed on after it, partial.
 ****************************************************************************/

static CODE int (*g_start)(FAR struct pnut_module_s *module,
                           FAR struct pnut_loop_s *loop);
static int g_fulls_at[4];
static bool g_summed;

static void app_started(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  assert_int_equal(g_start(&g_d->module, loop), 0);
}

/* Its module started a little after the step that starts it, as its task
 * is once Service states is asked
 */

static int app_later(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  return pnut_timer_start(loop, 100, 0, app_started, NULL, NULL);
}

static void app_module(FAR struct pnut_loop_s *loop)
{
  g_start = g_d->module.start;
  g_d->module.start = app_later;
  assert_int_equal(pnut_module_add(loop, &g_d->module), 0);
}

static void ghosts_start(void)
{
  input_set_layout(&g_input, "blackberry-q20");
  assert_int_equal(host_start(&g_ui.host, CALCULATOR), 0);
}

static void ghosts_due(int i)
{
  g_ui.display.redraw.partials = REDRAW_FULL_AFTER;
  g_fulls_at[i] = g_fulls;
}

static void ghosts_typed(void)            /* 1+2 */
{
  ghosts_due(0);
  key('w', false);
  key('o', false);
  key('e', false);
}

static void ghosts_enter(void)
{
  g_summed = strcmp(g_d->typed, "1+2") == 0 &&
             strcmp(g_d->result, "= 3") == 0;
  ghosts_due(1);
  key(KEYMAP_ENTER, true);
}

static void ghosts_on(void)               /* +3 */
{
  g_summed = g_summed && strcmp(g_d->typed, "3") == 0 && g_d->nlines == 1;
  ghosts_due(2);
  key('o', false);
  key('r', false);
}

static void ghosts_end(void)
{
  g_summed = g_summed && strcmp(g_d->result, "= 6") == 0;
  g_fulls_at[3] = g_fulls;
}

static void test_calc_ghosts(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, ghosts_start },
    { 1500, ghosts_typed },
    { 4000, ghosts_enter },
    { 5000, ghosts_on },
    { 7500, ghosts_end },
    { 7600, NULL },
  };

  g_before = app_module;
  run(steps, 6);
  assert_true(g_summed);
  assert_int_equal(g_fulls_at[1] - g_fulls_at[0], 0);
  assert_int_equal(g_fulls_at[2] - g_fulls_at[1], 1);
  assert_int_equal(g_fulls_at[3] - g_fulls_at[2], 0);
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
    cmocka_unit_test_setup_teardown(test_calc_ghosts, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_calc", tests, NULL, NULL);
}

/****************************************************************************
 * pnut-os/tests/unit/test_ui_twofold.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Twofold app's screens as the system UI draws them: built by the
 * app's own code (foldapp_build, foldapp_build_ask) from a made-up game,
 * sent by a fake app, drawn, and kept as tests/screens/twofold-*.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "foldapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define TWOFOLD   "org.pnut.twofold"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int g_templates[] =
{
  PNUT_UI_TEMPLATE_UI_TEMPLATE_GRID,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CONFIRM,
  PNUT_UI_TEMPLATE_UI_TEMPLATE_CHOICE
};

/* A game under way on 4 by 4, its tiles from 1 to 9 */

static const uint8_t g_four[16] =
{
  1, 0, 0, 2,
  0, 3, 1, 0,
  5, 6, 2, 0,
  9, 7, 4, 1
};

/* ... on 5 by 5 */

static const uint8_t g_five[25] =
{
  1, 0, 0, 2, 0,
  3, 1, 0, 5, 6,
  0, 0, 9, 12, 4,
  1, 0, 0, 7, 2,
  1, 3, 0, 0, 0
};

/* No move left */

static const uint8_t g_stuck[16] =
{
  2, 3, 4, 1,
  3, 4, 1, 2,
  2, 1, 2, 1,
  1, 2, 6, 2
};

/* The app's state its screens are built from, made up for each test */

static FAR struct foldapp_s *g_d;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void connect_app(void)
{
  app_connect(&g_app);
}

static void open_app(void)
{
  app_open(&g_app, NULL, 32);
}

static void game(uint8_t side, FAR const uint8_t *squares, uint32_t score,
                 uint32_t best4, uint32_t best5, bool undo)
{
  FAR struct fold_s *g = &g_d->game;

  memset(g, 0, sizeof(*g));
  g->side = side;
  memcpy(g->now.squares, squares, side * side);
  g->now.score = score;
  g->best[0] = best4;
  g->best[1] = best5;
  g->moves = 60;
  g->undo = undo;
}

static void send(void)
{
  foldapp_build(g_d);
  app_send_show(&g_app, &g_d->show);
}

static void ask(uint8_t what)
{
  foldapp_build_ask(g_d, what);
  app_send_show(&g_app, &g_d->show);
}

static void board_four(void)
{
  game(4, g_four, 112, 180, 0, true);
  send();
}

static void board_five(void)
{
  game(5, g_five, 236, 180, 236, false);
  send();
}

static void board_stuck(void)
{
  game(4, g_stuck, 57, 80, 0, true);
  send();
}

static void ask_over(void)
{
  ask(FOLDAPP_ASK_OVER);
}

static void ask_new(void)
{
  ask(FOLDAPP_ASK_NEW);
}

static void ask_size(void)
{
  ask(FOLDAPP_ASK_SIZE);
}

static void options(void)
{
  key(KEYMAP_F1, true);
}

static void img_board(void)
{
  save("twofold");
}

static void img_five(void)
{
  save("twofold-5");
}

static void img_over(void)
{
  save("twofold-over");
}

static void img_new(void)
{
  save("twofold-new");
}

static void img_size(void)
{
  save("twofold-size");
}

static void img_options(void)
{
  save("twofold-options");
}

static int setup(void **state)
{
  fake_setup(state);
  strcpy(g_named, TWOFOLD);
  g_manifest_name = "Twofold";
  write_manifest(TWOFOLD, "twofold", 3, g_templates);
  g_d = calloc(1, sizeof(*g_d));
  assert_non_null(g_d);
  foldapp_init(g_d);
  return 0;
}

static int teardown(void **state)
{
  free(g_d);
  return fake_teardown(state);
}

/****************************************************************************
 * Name: test_twofold_board
 *
 * Description:
 *   A game under way on 4 by 4: squares of 52 px, levels bold, 6 and up
 *   inverted, empty squares a thin outline; "Score 112 · Best 180" under
 *   the header, its icon; Options, Undo, Back.  Its Options: New game,
 *   Undo, Board size, with their letters.
 ****************************************************************************/

static void test_twofold_board(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, board_four },
    { 900, img_board },
    { 950, options },
    { 1900, img_options },
    { 1950, NULL },
  };

  run(steps, 7);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_twofold_five
 *
 * Description:
 *   5 by 5: squares of 40 px; nothing to undo, so no Undo on the middle
 *   softkey.
 ****************************************************************************/

static void test_twofold_five(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, board_five },
    { 900, img_five },
    { 950, NULL },
  };

  run(steps, 5);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Name: test_twofold_sheets
 *
 * Description:
 *   No moves left over the board, its points and the best, New game and
 *   Cancel; Start a new game?, its points; Board size, a Choice of 4 × 4
 *   and 5 × 5 with each one's best.
 ****************************************************************************/

static void test_twofold_sheets(void **state)
{
  static const struct step_s over[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, board_stuck },
    { 300, ask_over },
    { 900, img_over },
    { 950, NULL },
  };

  static const struct step_s again[] =
  {
    { 20, connect_app },
    { 60, open_app },
    { 200, board_four },
    { 300, ask_new },
    { 900, img_new },
    { 950, ask_size },
    { 1900, img_size },
    { 1950, NULL },
  };

  run(over, 6);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
  run(again, 8);
  assert_int_equal(g_app.status, PNUT_STATUS_OK);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_twofold_board, setup, teardown),
    cmocka_unit_test_setup_teardown(test_twofold_five, setup, teardown),
    cmocka_unit_test_setup_teardown(test_twofold_sheets, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_twofold", tests, NULL, NULL);
}

/****************************************************************************
 * pnut-os/tests/unit/test_ui_twofold.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Twofold app's screens as the system UI draws them: built by the
 * app's own code (foldapp_build, foldapp_build_ask) from a made-up game,
 * sent by a fake app, drawn, and kept as tests/screens/twofold-*.  And the
 * app itself on the test's loop, started as Menu starts it, played with a
 * key: the template and the app together.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include "fake_app.h"

#include "apptpl.h"
#include "keymap.h"

#include "foldapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define TWOFOLD   "org.pnut.twofold"

/* Fast steering: so many moves, one each so many ms */

#define STEER_MOVES  24
#define STEER_MS     250
#define STEER_FIRST  1500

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

/* The app's state its screens are built from, made up for each test;
 * or the app itself, its game's file, its random source's calls (the
 * first empty square, a 1)
 */

static FAR struct foldapp_s *g_d;
static char g_path[96];
static int g_calls;
static int g_at;                  /* g_updates, g_fulls at a step */
static int g_fulls_at;
static bool g_seen[4];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void connect_app(void)
{
  app_connect(&g_app);
}

static uint32_t first_one(FAR void *arg)
{
  return g_calls++ % 2 == 0 ? 0 : 1;
}

/* The app's module on the loop, before the system UI's, started a little
 * later, as Menu starts its task once Service states is asked: after the
 * step that asks
 */

static CODE int (*g_start)(FAR struct pnut_module_s *module,
                           FAR struct pnut_loop_s *loop);

static void app_started(FAR struct pnut_loop_s *loop,
                        FAR struct pnut_timer_s *timer, FAR void *arg)
{
  assert_int_equal(g_start(&g_d->module, loop), 0);
}

static int app_later(FAR struct pnut_module_s *module,
                     FAR struct pnut_loop_s *loop)
{
  return pnut_timer_start(loop, 100, 0, app_started, NULL, NULL);
}

static void app_module(FAR struct pnut_loop_s *loop)
{
  g_d->path   = g_path;
  g_d->random = first_one;
  g_start = g_d->module.start;
  g_d->module.start = app_later;
  assert_int_equal(pnut_module_add(loop, &g_d->module), 0);
}

static FAR const char *cell_text(int i)
{
  FAR struct tpl_grid_s *g =
    &((FAR struct app_scr_s *)ui_top(&g_ui)->state)->t.grid;

  return lv_label_get_text(lv_obj_get_child(g->cells[i], 0));
}

static FAR const char *status_text(void)
{
  FAR struct tpl_grid_s *g =
    &((FAR struct app_scr_s *)ui_top(&g_ui)->state)->t.grid;

  return lv_label_get_text(g->status);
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
  g_calls = 0;
  memset(g_seen, 0, sizeof(g_seen));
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
 * Name: test_twofold_played
 *
 * Description:
 *   The app started from Menu shows a new game: two 1s, "Score 0 · Best
 *   0".  D: the template tells the move, the app plays it and answers;
 *   the 1s merged into a 2 at the right, a new 1, "Score 2 · Best 2",
 *   drawn in one partial refresh, no full one.
 ****************************************************************************/

static void played_start(void)
{
  assert_int_equal(host_start(&g_ui.host, TWOFOLD), 0);
}

static void played_first(void)
{
  g_seen[0] = strcmp(ui_top(&g_ui)->cls->name, "app") == 0 &&
              strcmp(cell_text(0), "1") == 0 &&
              strcmp(cell_text(1), "1") == 0 &&
              strcmp(cell_text(3), "") == 0 &&
              strcmp(status_text(), "Score 0 \xc2\xb7 Best 0") == 0;
  g_at = g_updates;
  g_fulls_at = g_fulls;
  key('d', false);
}

static void played_moved(void)
{
  g_seen[1] = strcmp(cell_text(3), "2") == 0 &&
              strcmp(cell_text(0), "1") == 0 &&
              strcmp(cell_text(1), "") == 0 &&
              strcmp(status_text(), "Score 2 \xc2\xb7 Best 2") == 0;
  g_seen[2] = g_updates == g_at + 1 && g_fulls == g_fulls_at;
}

static void test_twofold_played(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, played_start },
    { 1500, played_first },
    { 2300, played_moved },
    { 2400, NULL },
  };

  snprintf(g_path, sizeof(g_path), "%s/game", g_dir);
  g_before = app_module;
  run(steps, 4);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);
  assert_true(g_seen[2]);
}

/****************************************************************************
 * Name: test_twofold_steered
 *
 * Description:
 *   Steered fast, a move each 250 ms for 6 s: every move is played, in
 *   its order (the game is the one the same moves make), and drawn within
 *   the key's half second.  Full refreshes come with a move's redraw, five
 *   partial ones between two of them; none is added for them.  The moves
 *   wait for no refresh: an update returns at once here, as the device's
 *   does, whose driver refreshes the panel in a thread of its own.
 ****************************************************************************/

static const char g_ways[] = "dsaw";
static int g_steered;

static void steered_mark(void)
{
  g_ui.display.redraw.partials = 0;
  g_at = g_updates;
  g_fulls_at = g_fulls;
}

static void steered_key(void)
{
  key(g_ways[g_steered++ % 4], false);
}

static void steered_look(void)
{
  int updates = g_updates - g_at;
  int fulls = g_fulls - g_fulls_at;

  /* A window of 500 ms holds two keys or three: fewer redraws than moves,
   * the full ones among them; at least five partial ones before each
   * (more, should the computer stall past an answer's time)
   */

  g_seen[0] = updates > 0 && updates < STEER_MOVES;
  g_seen[1] = fulls >= 1 && updates >= fulls * (REDRAW_FULL_AFTER + 1) +
                                       g_ui.display.redraw.partials;
}

static void step_add(FAR struct step_s *step, uint32_t at,
                     CODE void (*run)(void))
{
  step->at  = at;
  step->run = run;
}

static void test_twofold_steered(void **state)
{
  static const int8_t ways[] =
  {
    FOLD_RIGHT, FOLD_DOWN, FOLD_LEFT, FOLD_UP
  };

  static struct step_s steps[STEER_MOVES + 4];
  struct fold_s game;
  int n = 0;
  int i;

  step_add(&steps[n++], 20, played_start);
  step_add(&steps[n++], STEER_FIRST - 50, steered_mark);
  for (i = 0; i < STEER_MOVES; i++)
    {
      step_add(&steps[n++], STEER_FIRST + i * STEER_MS, steered_key);
    }

  step_add(&steps[n++], STEER_FIRST + i * STEER_MS + 600, steered_look);
  step_add(&steps[n++], STEER_FIRST + i * STEER_MS + 700, NULL);

  g_steered = 0;
  snprintf(g_path, sizeof(g_path), "%s/game", g_dir);
  g_before = app_module;
  run(steps, n);
  assert_true(g_seen[0]);
  assert_true(g_seen[1]);

  g_calls = 0;
  fold_new(&game, 4, first_one, NULL);
  for (i = 0; i < STEER_MOVES; i++)
    {
      fold_move(&game, ways[i % 4], first_one, NULL);
    }

  assert_int_equal(g_d->game.now.score, game.now.score);
  assert_memory_equal(g_d->game.now.squares, game.now.squares, 16);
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
    cmocka_unit_test_setup_teardown(test_twofold_played, setup, teardown),
    cmocka_unit_test_setup_teardown(test_twofold_steered, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_twofold", tests, NULL, NULL);
}

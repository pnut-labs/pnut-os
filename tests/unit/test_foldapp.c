/****************************************************************************
 * pnut-os/tests/unit/test_foldapp.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Twofold app (foldapp.c) against a fake system UI: the board it
 * shows, each move answered with the board, the game kept in its file and
 * restored, Undo, New game and Board size with their sheets, no moves
 * left.  Its new tiles come from a random source the test gives: the
 * first empty square, a 1.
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
#include <unistd.h>
#include <sys/stat.h>

#include <cmocka.h>

#include <pnut/loop.h>
#include <pnut/timer.h>

#include "foldapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FAKE_SHOWS    16
#define FAKE_UPDATES  32

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct step_s
{
  uint32_t at;
  CODE void (*run)(void);
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_dir[] = "/tmp/pnut-foldapp-XXXXXX";
static char g_path[64];
static FAR struct pnut_loop_s *g_loop;
static struct foldapp_s *g_app;
static uint32_t g_keep_delay;     /* The app's, short but for one test */
static int g_calls;               /* The random source's */
static bool g_kept_undo;          /* keep(): a move to undo, its first
                                   * square empty before it */

/* The fake system UI: what the app sent */

static struct pnut_ui_server_s g_ui;
static struct pnut_stream_s g_stream;
static bool g_streaming;
static uint32_t g_level;
static pnut_ui_show_request_t g_shows[FAKE_SHOWS];
static int g_nshows;
static pnut_ui_update_request_t g_updates[FAKE_UPDATES];
static int g_nupdates;
static int g_leaves;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The new tiles: on the first empty square, a 1 */

static uint32_t first_one(FAR void *arg)
{
  return g_calls++ % 2 == 0 ? 0 : 1;
}

static void ui_ready(FAR struct pnut_stream_s *stream, FAR void *arg)
{
}

static void ui_closed(FAR struct pnut_stream_s *stream, int status,
                      FAR void *arg)
{
  g_streaming = false;
}

static void push(FAR const pnut_ui_event_t *ev)
{
  assert_true(g_streaming);
  assert_int_equal(pnut_ui_open_push(&g_ui, &g_stream, ev), 0);
}

static void ui_open(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_open_request_t *in, FAR void *arg)
{
  pnut_ui_event_t ev;

  g_level = in->level;
  assert_int_equal(pnut_ui_open_accept(server, req, &g_stream, ui_ready,
                                       ui_closed, NULL), 0);
  g_streaming = true;
  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_WELCOME_TAG;
  ev.kind.welcome.level = 5;
  ev.kind.welcome.reason = PNUT_UI_WELCOME_REASON_OPENED;
  ev.kind.welcome.languages_count = 1;
  strcpy(ev.kind.welcome.languages[0], "en");
  push(&ev);
}

static void ui_ok(FAR const struct pnut_request_s *req,
                  CODE int (*reply)(FAR struct pnut_ui_server_s *,
                                    FAR const struct pnut_request_s *, int,
                                    FAR const pnut_ui_reply_t *))
{
  pnut_ui_reply_t out;

  memset(&out, 0, sizeof(out));
  reply(&g_ui, req, PNUT_STATUS_OK, &out);
}

static void ui_show(FAR struct pnut_ui_server_s *server,
                    FAR const struct pnut_request_s *req,
                    FAR const pnut_ui_show_request_t *in, FAR void *arg)
{
  assert_true(g_nshows < FAKE_SHOWS);
  g_shows[g_nshows++] = *in;
  ui_ok(req, pnut_ui_show_reply);
}

static void ui_update(FAR struct pnut_ui_server_s *server,
                      FAR const struct pnut_request_s *req,
                      FAR const pnut_ui_update_request_t *in,
                      FAR void *arg)
{
  assert_true(g_nupdates < FAKE_UPDATES);
  g_updates[g_nupdates++] = *in;
  ui_ok(req, pnut_ui_update_reply);
}

static void ui_leave(FAR struct pnut_ui_server_s *server,
                     FAR const struct pnut_request_s *req,
                     FAR const pnut_ui_leave_request_t *in, FAR void *arg)
{
  g_leaves++;
  ui_ok(req, pnut_ui_leave_reply);
}

static const struct pnut_ui_handlers_s g_ui_handlers =
{
  .open    = ui_open,
  .show    = ui_show,
  .update  = ui_update,
  .leave   = ui_leave,
};

/* Events the fake system UI sends */

static void input(uint32_t screen, int action, uint32_t row,
                  uint32_t option)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = screen;
  ev.kind.input.action = action;
  ev.kind.input.row    = row;
  ev.kind.input.option = option;
  push(&ev);
}

static void move(int direction)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = PNUT_UI_EVENT_INPUT_TAG;
  ev.kind.input.screen = FOLDAPP_SCREEN;
  ev.kind.input.action = PNUT_UI_INPUT_ACTION_MOVE;
  ev.kind.input.which_value = PNUT_UI_INPUT_DIRECTION_TAG;
  ev.kind.input.value.direction = direction;
  push(&ev);
}

static void event(pb_size_t kind)
{
  pnut_ui_event_t ev;

  memset(&ev, 0, sizeof(ev));
  ev.which_kind = kind;
  push(&ev);
}

static void option(uint32_t id)
{
  input(FOLDAPP_SCREEN, PNUT_UI_INPUT_ACTION_OPTION_CHOSEN, 0, id);
}

static void step_timer(FAR struct pnut_loop_s *loop,
                       FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR const struct step_s *s = arg;

  if (s->run != NULL)
    {
      s->run();
    }
  else
    {
      pnut_loop_stop(loop, 0);
    }
}

static void run(FAR const struct step_s *steps, int nsteps)
{
  struct pnut_loop_config_s config;
  int i;

  pnut_loop_defaults(&config);
  config.rundir = g_dir;
  config.timers = 64;
  assert_int_equal(pnut_loop_create(&config, &g_loop), 0);
  assert_int_equal(pnut_ui_serve(g_loop, FOLDAPP_UI, 0, &g_ui_handlers,
                                 NULL, &g_ui), 0);
  foldapp_init(g_app);
  g_app->path   = g_path;
  g_app->random = first_one;
  g_app->keep_delay = g_keep_delay;
  assert_int_equal(pnut_module_add(g_loop, &g_app->module), 0);
  for (i = 0; i < nsteps; i++)
    {
      assert_int_equal(pnut_timer_start(g_loop, steps[i].at, 0,
                                        step_timer, (FAR void *)&steps[i],
                                        NULL), 0);
    }

  pnut_loop_run(g_loop);
  pnut_ui_close(&g_ui);
  pnut_loop_destroy(g_loop);
}

/* The game in the file, as the app kept it: 0, or -1 for none */

static int kept(FAR struct fold_s *g)
{
  uint8_t buf[FOLD_SAVED];
  FILE *f = fopen(g_path, "rb");
  size_t got;

  if (f == NULL)
    {
      return -1;
    }

  got = fread(buf, 1, sizeof(buf), f);
  fclose(f);
  return fold_load(g, buf, got) == 0 ? 0 : -1;
}

/* A game written to the file before the app starts: a board of side, the
 * score, the best of its size, moves made
 */

static void keep(uint8_t side, FAR const uint8_t *squares, uint32_t score,
                 uint32_t best, uint32_t moves)
{
  struct fold_s g;
  uint8_t buf[FOLD_SAVED];
  char dir[80];
  FILE *f;

  memset(&g, 0, sizeof(g));
  g.side = side;
  memcpy(g.now.squares, squares, side * side);
  g.now.score = score;
  g.best[side - FOLD_SIDE_MIN] = best;
  g.moves = moves;
  if (g_kept_undo)
    {
      g.undo = true;
      g.before = g.now;
      g.before.squares[0] = 0;
    }

  fold_save(&g, buf);
  snprintf(dir, sizeof(dir), "%s/data", g_dir);
  mkdir(dir, 0700);
  f = fopen(g_path, "wb");
  assert_non_null(f);
  assert_int_equal(fwrite(buf, 1, sizeof(buf), f), sizeof(buf));
  fclose(f);
}

/* The last Update of a kind, or NULL; how many of a kind */

static FAR const pnut_ui_update_request_t *updated(pb_size_t kind)
{
  int i;

  for (i = g_nupdates - 1; i >= 0; i--)
    {
      if (g_updates[i].which_change == kind)
        {
          return &g_updates[i];
        }
    }

  return NULL;
}

static int updates_of(pb_size_t kind)
{
  int n = 0;
  int i;

  for (i = 0; i < g_nupdates; i++)
    {
      n += g_updates[i].which_change == kind;
    }

  return n;
}

static FAR const pnut_ui_grid_t *last_grid(void)
{
  FAR const pnut_ui_update_request_t *u =
    updated(PNUT_UI_UPDATE_REQUEST_GRID_TAG);

  assert_non_null(u);
  assert_int_equal(u->screen, FOLDAPP_SCREEN);
  assert_true(u->now);
  return &u->change.grid;
}

/* A grid's cell: its text, its style */

static void assert_cell(FAR const pnut_ui_grid_t *g, int i,
                        FAR const char *text, int style)
{
  assert_string_equal(g->cells[i].text, text);
  assert_int_equal(g->cells[i].style, style);
}

static int setup(void **state)
{
  strcpy(g_dir, "/tmp/pnut-foldapp-XXXXXX");
  assert_non_null(mkdtemp(g_dir));
  snprintf(g_path, sizeof(g_path), "%s/data/game", g_dir);
  g_app = calloc(1, sizeof(*g_app));
  assert_non_null(g_app);
  g_keep_delay = 20;              /* Written before the steps look */
  g_calls = 0;
  g_kept_undo = false;
  g_streaming = false;
  g_level = 0;
  g_nshows = g_nupdates = g_leaves = 0;
  return 0;
}

static int teardown(void **state)
{
  char cmd[64];

  free(g_app);
  snprintf(cmd, sizeof(cmd), "rm -rf %s", g_dir);
  assert_int_equal(system(cmd), 0);
  return 0;
}

/****************************************************************************
 * Name: test_foldapp_first
 *
 * Description:
 *   As first opened, no game kept: a Grid at catalogue level 5, 4 by 4,
 *   two tiles of 1 (the first empty squares), the rest empty, "Score 0 ·
 *   Best 0"; Undo the primary action, off; Options New game (N), Undo
 *   (U), Board size (B).  Back leaves.
 ****************************************************************************/

static void press_back(void)
{
  input(FOLDAPP_SCREEN, PNUT_UI_INPUT_ACTION_BACK, 0, 0);
}

static void test_foldapp_first(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, press_back },
    { 600, NULL },
  };

  FAR const pnut_ui_show_request_t *in = &g_shows[0];
  FAR const pnut_ui_grid_t *g = &in->content.grid;
  int i;

  run(steps, 2);
  assert_int_equal(g_level, 5);
  assert_int_equal(g_nshows, 1);
  assert_int_equal(in->screen, FOLDAPP_SCREEN);
  assert_false(in->sheet);
  assert_string_equal(in->title, "Twofold");
  assert_string_equal(in->middle, "Undo");
  assert_true(in->middle_off);
  assert_int_equal(in->options_count, 3);
  assert_int_equal(in->options[0].id, FOLDAPP_OPT_NEW);
  assert_string_equal(in->options[0].label, "New game");
  assert_string_equal(in->options[0].letter, "n");
  assert_int_equal(in->options[1].id, FOLDAPP_OPT_UNDO);
  assert_string_equal(in->options[1].letter, "u");
  assert_int_equal(in->options[2].id, FOLDAPP_OPT_SIZE);
  assert_string_equal(in->options[2].label, "Board size");
  assert_string_equal(in->options[2].letter, "b");
  assert_int_equal(in->which_content, PNUT_UI_SHOW_REQUEST_GRID_TAG);
  assert_int_equal(g->rows, 4);
  assert_int_equal(g->columns, 4);
  assert_int_equal(g->cells_count, 16);
  assert_cell(g, 0, "1", PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_cell(g, 1, "1", PNUT_UI_GRID_CELL_STYLE_BOLD);
  for (i = 2; i < 16; i++)
    {
      assert_cell(g, i, "", PNUT_UI_GRID_CELL_STYLE_EMPTY);
    }

  assert_string_equal(g->status, "Score 0 \xc2\xb7 Best 0");
  assert_int_equal(g_leaves, 1);
}

/****************************************************************************
 * Name: test_foldapp_moves
 *
 * Description:
 *   A move is played and answered with the board, drawn at once: the two
 *   1s merged into a 2 at the right, 2 points, a new 1 on the first empty
 *   square; Undo comes on; the game kept in its file.  A move that moves
 *   nothing is answered with the same board, nothing kept.
 ****************************************************************************/

static void moves_right(void)
{
  move(PNUT_UI_INPUT_DIRECTION_RIGHT);
}

static void moves_check(void)
{
  FAR const pnut_ui_grid_t *g = last_grid();
  FAR const pnut_ui_update_request_t *u;
  struct fold_s game;

  assert_int_equal(updates_of(PNUT_UI_UPDATE_REQUEST_GRID_TAG), 1);
  assert_cell(g, 3, "2", PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_cell(g, 0, "1", PNUT_UI_GRID_CELL_STYLE_BOLD);   /* New */
  assert_cell(g, 1, "", PNUT_UI_GRID_CELL_STYLE_EMPTY);
  assert_string_equal(g->status, "Score 2 \xc2\xb7 Best 2");
  u = updated(PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG);
  assert_non_null(u);
  assert_string_equal(u->change.middle.label, "Undo");
  assert_false(u->change.middle.off);

  assert_int_equal(kept(&game), 0);
  assert_int_equal(game.now.squares[3], 2);
  assert_int_equal(game.now.score, 2);
  assert_int_equal(game.moves, 1);
  assert_true(game.undo);

  unlink(g_path);
  move(PNUT_UI_INPUT_DIRECTION_UP);           /* All on the top row */
}

static void moves_still(void)
{
  struct fold_s game;

  assert_int_equal(updates_of(PNUT_UI_UPDATE_REQUEST_GRID_TAG), 2);
  assert_cell(last_grid(), 3, "2", PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_int_equal(updates_of(PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG), 1);
  assert_int_equal(kept(&game), -1);
}

static void test_foldapp_moves(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, moves_right },
    { 300, moves_check },
    { 400, moves_still },
    { 500, NULL },
  };

  run(steps, 4);
}

/****************************************************************************
 * Name: test_foldapp_undo
 *
 * Description:
 *   Undo, the primary action: the board and the score as before the move,
 *   Undo off, kept; Options › Undo with nothing to undo sends nothing.
 ****************************************************************************/

static void undo_move(void)
{
  move(PNUT_UI_INPUT_DIRECTION_RIGHT);
}

static void undo_middle(void)
{
  input(FOLDAPP_SCREEN, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void undo_check(void)
{
  FAR const pnut_ui_grid_t *g = last_grid();
  FAR const pnut_ui_update_request_t *u;
  struct fold_s game;

  assert_cell(g, 0, "1", PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_cell(g, 1, "1", PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_cell(g, 3, "", PNUT_UI_GRID_CELL_STYLE_EMPTY);
  assert_string_equal(g->status, "Score 0 \xc2\xb7 Best 2");
  u = updated(PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG);
  assert_true(u->change.middle.off);
  assert_int_equal(kept(&game), 0);
  assert_false(game.undo);
  assert_int_equal(game.moves, 0);
  g_nupdates = 0;
  option(FOLDAPP_OPT_UNDO);
}

static void undo_none(void)
{
  assert_int_equal(g_nupdates, 0);
}

static void test_foldapp_undo(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, undo_move },
    { 300, undo_middle },
    { 400, undo_check },
    { 500, undo_none },
    { 600, NULL },
  };

  run(steps, 5);
}

/****************************************************************************
 * Name: test_foldapp_restored
 *
 * Description:
 *   A game kept, 5 by 5, is shown as it was at the start: its tiles, 6
 *   and up inverted, its score and best.
 ****************************************************************************/

static void test_foldapp_restored(void **state)
{
  static const uint8_t board[25] =
  {
    1, 2, 3, 4, 5,
    6, 7, 0, 0, 0,
    0, 0, 0, 0, 0,
    0, 0, 0, 0, 0,
    0, 0, 0, 0, 12
  };

  static const struct step_s steps[] =
  {
    { 300, NULL },
  };

  FAR const pnut_ui_grid_t *g = &g_shows[0].content.grid;

  keep(5, board, 81, 120, 30);
  run(steps, 1);
  assert_int_equal(g_nshows, 1);
  assert_int_equal(g->rows, 5);
  assert_int_equal(g->cells_count, 25);
  assert_cell(g, 4, "5", PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_cell(g, 5, "6", PNUT_UI_GRID_CELL_STYLE_INVERTED);
  assert_cell(g, 24, "12", PNUT_UI_GRID_CELL_STYLE_INVERTED);
  assert_cell(g, 7, "", PNUT_UI_GRID_CELL_STYLE_EMPTY);
  assert_string_equal(g->status, "Score 81 \xc2\xb7 Best 120");
  assert_int_equal(g_calls, 0);               /* No new tile */
}

/****************************************************************************
 * Name: test_foldapp_files
 *
 * Description:
 *   A restart between the old file's removal and the new one's rename
 *   leaves the new one alone: it is read.  A file that is not a game: a
 *   new game in its place, written over it at the first move.
 ****************************************************************************/

static void files_move(void)
{
  move(PNUT_UI_INPUT_DIRECTION_DOWN);
}

static void test_foldapp_files(void **state)
{
  static const uint8_t board[16] =
  {
    0, 0, 0, 0,
    0, 4, 0, 0,
    0, 0, 0, 0,
    0, 0, 0, 0
  };

  static const struct step_s steps[] =
  {
    { 300, NULL },
  };

  static const struct step_s moved[] =
  {
    { 200, files_move },
    { 400, NULL },
  };

  char temp[80];
  struct fold_s game;
  FILE *f;

  keep(4, board, 33, 50, 9);
  snprintf(temp, sizeof(temp), "%s.new", g_path);
  assert_int_equal(rename(g_path, temp), 0);
  run(steps, 1);
  assert_cell(&g_shows[0].content.grid, 5, "4",
              PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_string_equal(g_shows[0].content.grid.status,
                      "Score 33 \xc2\xb7 Best 50");

  unlink(temp);
  f = fopen(g_path, "wb");
  assert_non_null(f);
  fputs("not a game at all, nor anything like one", f);
  fclose(f);
  g_nshows = 0;
  run(moved, 2);
  assert_string_equal(g_shows[0].content.grid.status,
                      "Score 0 \xc2\xb7 Best 0");
  assert_cell(&g_shows[0].content.grid, 0, "1",
              PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_int_equal(kept(&game), 0);
  assert_int_equal(game.moves, 1);
}

/****************************************************************************
 * Name: test_foldapp_over
 *
 * Description:
 *   A game kept with no move left: the board, then "No moves left" over
 *   it, its points and the best, New game.  A move meanwhile is answered
 *   with the same board; Undo and the options do nothing under the sheet.
 *   New game: a new board of the size, the best
 *   kept.  A move that leaves no move says so too; Cancel leaves the
 *   board, and Undo takes the move back.
 ****************************************************************************/

static const uint8_t g_stuck[16] =
{
  1, 2, 1, 2,
  2, 1, 2, 1,
  1, 2, 1, 2,
  2, 1, 2, 1
};

static void over_check(void)
{
  FAR const pnut_ui_show_request_t *s = &g_shows[1];

  assert_int_equal(g_nshows, 2);
  assert_true(s->sheet);
  assert_int_equal(s->screen, FOLDAPP_SHEET);
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_CONFIRM_TAG);
  assert_string_equal(s->content.confirm.question, "No moves left");
  assert_string_equal(s->content.confirm.detail,
                      "57 points \xc2\xb7 best 80");
  assert_string_equal(s->content.confirm.confirm, "New game");
  move(PNUT_UI_INPUT_DIRECTION_LEFT);
}

static void over_moved(void)
{
  assert_int_equal(updates_of(PNUT_UI_UPDATE_REQUEST_GRID_TAG), 1);
  assert_cell(last_grid(), 0, "1", PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_cell(last_grid(), 1, "2", PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_int_equal(g_nshows, 2);

  /* Undo and the options, sent as the sheet came: nothing under it */

  input(FOLDAPP_SCREEN, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
  option(FOLDAPP_OPT_NEW);
  option(FOLDAPP_OPT_SIZE);
  input(FOLDAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void over_new(void)
{
  FAR const pnut_ui_grid_t *g = last_grid();
  struct fold_s game;

  assert_int_equal(g_nshows, 2);
  assert_int_equal(updates_of(PNUT_UI_UPDATE_REQUEST_GRID_TAG), 2);

  assert_cell(g, 0, "1", PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_cell(g, 1, "1", PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_cell(g, 2, "", PNUT_UI_GRID_CELL_STYLE_EMPTY);
  assert_string_equal(g->status, "Score 0 \xc2\xb7 Best 80");
  assert_int_equal(kept(&game), 0);
  assert_int_equal(game.moves, 0);
  assert_int_equal(fold_best(&game), 80);
}

static void test_foldapp_over(void **state)
{
  static const struct step_s steps[] =
  {
    { 300, over_check },
    { 400, over_moved },
    { 500, over_new },
    { 600, NULL },
  };

  g_kept_undo = true;
  keep(4, g_stuck, 57, 80, 40);
  run(steps, 4);
}

/* The last move: two 1s at the left of a full board merge, then the new
 * 1 fills the square freed; no move left
 */

static void last_move(void)
{
  move(PNUT_UI_INPUT_DIRECTION_LEFT);
}

static void last_check(void)
{
  FAR const pnut_ui_show_request_t *s = &g_shows[g_nshows - 1];

  assert_int_equal(g_nshows, 2);
  assert_true(s->sheet);
  assert_string_equal(s->content.confirm.question, "No moves left");
  assert_string_equal(s->content.confirm.detail,
                      "12 points \xc2\xb7 best 12");
  assert_cell(last_grid(), 0, "2", PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_cell(last_grid(), 3, "1", PNUT_UI_GRID_CELL_STYLE_BOLD);
  input(FOLDAPP_SHEET, PNUT_UI_INPUT_ACTION_CANCELLED, 0, 0);
  input(FOLDAPP_SCREEN, PNUT_UI_INPUT_ACTION_MIDDLE, 0, 0);
}

static void last_undone(void)
{
  assert_cell(last_grid(), 0, "1", PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_cell(last_grid(), 1, "1", PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_cell(last_grid(), 3, "4", PNUT_UI_GRID_CELL_STYLE_BOLD);
  assert_string_equal(last_grid()->status, "Score 10 \xc2\xb7 Best 12");
  assert_int_equal(g_nshows, 2);
}

static void test_foldapp_last(void **state)
{
  static const uint8_t board[16] =
  {
    1, 1, 3, 4,
    3, 4, 1, 2,
    2, 1, 2, 1,
    1, 2, 1, 2
  };

  static const struct step_s steps[] =
  {
    { 200, last_move },
    { 300, last_check },
    { 400, last_undone },
    { 500, NULL },
  };

  keep(4, board, 10, 0, 5);
  run(steps, 4);
}

/****************************************************************************
 * Name: test_foldapp_new
 *
 * Description:
 *   New game while a game is under way: asked first ("Start a new
 *   game?", its points); Cancel leaves it; confirmed, a new board.  With
 *   no move made, a new board at once.
 ****************************************************************************/

static void new_move(void)
{
  move(PNUT_UI_INPUT_DIRECTION_RIGHT);
  option(FOLDAPP_OPT_NEW);
}

static void new_asked(void)
{
  FAR const pnut_ui_show_request_t *s = &g_shows[1];

  assert_int_equal(g_nshows, 2);
  assert_true(s->sheet);
  assert_string_equal(s->content.confirm.question, "Start a new game?");
  assert_string_equal(s->content.confirm.detail,
                      "This game ends at 2 points.");
  assert_string_equal(s->content.confirm.confirm, "New game");
  input(FOLDAPP_SHEET, PNUT_UI_INPUT_ACTION_CANCELLED, 0, 0);
  g_nupdates = 0;
  option(FOLDAPP_OPT_NEW);
}

static void new_again(void)
{
  assert_int_equal(g_nupdates, 0);
  assert_int_equal(g_nshows, 3);
  input(FOLDAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void new_done(void)
{
  FAR const pnut_ui_grid_t *g = last_grid();

  assert_cell(g, 3, "", PNUT_UI_GRID_CELL_STYLE_EMPTY);
  assert_string_equal(g->status, "Score 0 \xc2\xb7 Best 2");
  assert_true(updated(PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG)->change.middle.off);
  g_nupdates = 0;
  option(FOLDAPP_OPT_NEW);                    /* No move made: at once */
}

static void new_at_once(void)
{
  assert_int_equal(g_nshows, 3);
  assert_int_equal(updates_of(PNUT_UI_UPDATE_REQUEST_GRID_TAG), 1);
}

static void test_foldapp_new(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, new_move },
    { 300, new_asked },
    { 400, new_again },
    { 500, new_done },
    { 600, new_at_once },
    { 700, NULL },
  };

  run(steps, 6);
}

/****************************************************************************
 * Name: test_foldapp_size
 *
 * Description:
 *   Board size: a Choice of 4 × 4 and 5 × 5, each with its best, the
 *   size played chosen.  The same size: nothing.  Another while a game is
 *   under way: asked first; confirmed, a new game on 5 by 5, kept.
 ****************************************************************************/

static void size_ask(void)
{
  move(PNUT_UI_INPUT_DIRECTION_RIGHT);
  option(FOLDAPP_OPT_SIZE);
}

static void size_choice(void)
{
  FAR const pnut_ui_show_request_t *s = &g_shows[1];
  FAR const pnut_ui_choice_t *c = &s->content.choice;

  assert_true(s->sheet);
  assert_int_equal(s->which_content, PNUT_UI_SHOW_REQUEST_CHOICE_TAG);
  assert_string_equal(s->title, "Board size");
  assert_int_equal(c->items_count, 2);
  assert_int_equal(c->items[0].id, 4);
  assert_string_equal(c->items[0].title, "4 \xc3\x97 4");
  assert_string_equal(c->items[0].detail, "Best 2");
  assert_int_equal(c->items[1].id, 5);
  assert_string_equal(c->items[1].title, "5 \xc3\x97 5");
  assert_string_equal(c->items[1].detail, "Best 0");
  assert_int_equal(c->chosen, 4);
  input(FOLDAPP_SHEET, PNUT_UI_INPUT_ACTION_CHOICE_MADE, 4, 0);
  option(FOLDAPP_OPT_SIZE);
  input(FOLDAPP_SHEET, PNUT_UI_INPUT_ACTION_CHOICE_MADE, 5, 0);
}

static void size_asked(void)
{
  FAR const pnut_ui_show_request_t *s = &g_shows[g_nshows - 1];

  assert_int_equal(g_nshows, 4);
  assert_string_equal(s->content.confirm.question,
                      "A new game on 5 \xc3\x97 5?");
  assert_string_equal(s->content.confirm.detail,
                      "This game ends at 2 points.");
  input(FOLDAPP_SHEET, PNUT_UI_INPUT_ACTION_CONFIRMED, 0, 0);
}

static void size_new(void)
{
  FAR const pnut_ui_grid_t *g = last_grid();
  struct fold_s game;

  assert_int_equal(g->rows, 5);
  assert_int_equal(g->cells_count, 25);
  assert_string_equal(g->status, "Score 0 \xc2\xb7 Best 0");
  assert_int_equal(kept(&game), 0);
  assert_int_equal(game.side, 5);
  assert_int_equal(game.best[0], 2);
}

static void test_foldapp_size(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, size_ask },
    { 300, size_choice },
    { 400, size_asked },
    { 500, size_new },
    { 600, NULL },
  };

  run(steps, 5);
}

/****************************************************************************
 * Name: test_foldapp_shown
 *
 * Description:
 *   On top again (Shown): the board shown anew.  Stop: it leaves, its
 *   game kept already.
 ****************************************************************************/

static void shown_events(void)
{
  move(PNUT_UI_INPUT_DIRECTION_RIGHT);
  event(PNUT_UI_EVENT_HIDDEN_TAG);
  event(PNUT_UI_EVENT_SHOWN_TAG);
}

static void shown_stop(void)
{
  event(PNUT_UI_EVENT_STOP_TAG);
}

static void test_foldapp_shown(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, shown_events },
    { 400, shown_stop },
    { 700, NULL },
  };

  struct fold_s game;

  run(steps, 3);
  assert_int_equal(g_nshows, 2);
  assert_string_equal(g_shows[1].content.grid.cells[3].text, "2");
  assert_false(g_shows[1].middle_off);
  assert_int_equal(g_leaves, 1);
  assert_int_equal(kept(&game), 0);
  assert_int_equal(game.now.squares[3], 2);
}

/****************************************************************************
 * Name: test_foldapp_kept_late
 *
 * Description:
 *   A change is written keep_delay after it, with the changes made
 *   meanwhile: two moves, nothing in the file until the delay since the
 *   first has passed, then the game after both.  A third move, and the
 *   loop stops before its write is due: the game written as the app
 *   stops, though it never left.
 ****************************************************************************/

static void late_first(void)
{
  move(PNUT_UI_INPUT_DIRECTION_RIGHT);
}

static void late_second(void)
{
  struct fold_s game;

  assert_int_equal(kept(&game), -1);
  move(PNUT_UI_INPUT_DIRECTION_LEFT);
}

static void late_none_yet(void)
{
  struct fold_s game;

  assert_int_equal(kept(&game), -1);
}

static void late_written(void)
{
  struct fold_s game;

  assert_int_equal(kept(&game), 0);
  assert_int_equal(game.moves, 2);
  move(PNUT_UI_INPUT_DIRECTION_RIGHT);
}

static void late_third_not_yet(void)
{
  struct fold_s game;

  assert_int_equal(kept(&game), 0);
  assert_int_equal(game.moves, 2);
}

static void test_foldapp_kept_late(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, late_first },          /* Its write due at 600 */
    { 300, late_second },
    { 500, late_none_yet },
    { 1000, late_written },       /* The third's due at 1400 */
    { 1100, late_third_not_yet },
    { 1200, NULL },
  };

  struct fold_s game;

  g_keep_delay = 400;
  run(steps, 6);
  assert_int_equal(g_leaves, 0);
  assert_int_equal(kept(&game), 0);
  assert_int_equal(game.moves, 3);
}

/****************************************************************************
 * Name: test_foldapp_kept_retried
 *
 * Description:
 *   A write that failed (its folder read-only) leaves the game still to
 *   write: written as the app stops, once the folder takes it.
 ****************************************************************************/

static void retried_move(void)
{
  move(PNUT_UI_INPUT_DIRECTION_RIGHT);
}

static void retried_failed(void)
{
  char dir[80];
  struct fold_s game;

  assert_int_equal(kept(&game), -1);
  snprintf(dir, sizeof(dir), "%s/data", g_dir);
  assert_int_equal(chmod(dir, 0700), 0);
}

static void test_foldapp_kept_retried(void **state)
{
  static const struct step_s steps[] =
  {
    { 200, retried_move },        /* Its write due at 220, refused */
    { 300, retried_failed },
    { 400, NULL },
  };

  char dir[80];
  struct fold_s game;

  if (geteuid() == 0)
    {
      skip();                     /* Root writes in a read-only folder */
    }

  snprintf(dir, sizeof(dir), "%s/data", g_dir);
  assert_int_equal(mkdir(dir, 0500), 0);
  run(steps, 3);
  assert_int_equal(kept(&game), 0);
  assert_int_equal(game.moves, 1);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_foldapp_first, setup, teardown),
    cmocka_unit_test_setup_teardown(test_foldapp_moves, setup, teardown),
    cmocka_unit_test_setup_teardown(test_foldapp_undo, setup, teardown),
    cmocka_unit_test_setup_teardown(test_foldapp_restored, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_foldapp_files, setup, teardown),
    cmocka_unit_test_setup_teardown(test_foldapp_over, setup, teardown),
    cmocka_unit_test_setup_teardown(test_foldapp_last, setup, teardown),
    cmocka_unit_test_setup_teardown(test_foldapp_new, setup, teardown),
    cmocka_unit_test_setup_teardown(test_foldapp_size, setup, teardown),
    cmocka_unit_test_setup_teardown(test_foldapp_shown, setup, teardown),
    cmocka_unit_test_setup_teardown(test_foldapp_kept_late, setup,
                                    teardown),
    cmocka_unit_test_setup_teardown(test_foldapp_kept_retried, setup,
                                    teardown),
  };

  return cmocka_run_group_tests_name("foldapp", tests, NULL, NULL);
}

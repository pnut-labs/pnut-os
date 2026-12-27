/****************************************************************************
 * pnut-os/tests/unit/test_ui_chess.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Chess app on the real system UI, started as Menu starts it, with its
 * own manifest and pieces as the device's build makes them, and a fake
 * engine in the phone's place: its screens, kept as tests/screens/chess-*,
 * and a whole game played by keys alone, from the empty list to the mate.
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
#include "apps.h"
#include "keymap.h"
#include "text.h"

#include "chessapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define DOT       " \xc2\xb7 "
#define ARROW     " \xe2\x86\x92 "
#define DOTS      "\xe2\x80\xa6"

/* The board the design was drawn with, White to play his 7th move */

#define ITALIAN   "e4 e5 Nf3 Nc6 Bc4 Bc5 c3 Nf6 d3 d6 O-O O-O"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR struct chessapp_s *g_d;
static char g_games[96];
static struct chess_game_s g_kept;
static CODE int (*g_start)(FAR struct pnut_module_s *module,
                           FAR struct pnut_loop_s *loop);
static FAR const char *const *g_replies;
static atomic_int g_thinks;
static atomic_bool g_hold;
static uint32_t g_random;
static int g_partial;             /* g_updates, g_fulls at a step */
static int g_full;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint32_t fixed_random(void)
{
  return g_random;
}

static uint32_t fixed_now(void)
{
  return FAKE_NOW;
}

/* The phone's moves, as the test gives them; the first legal one past them */

static void fake_think(FAR struct chess_engine_s *e,
                       FAR const struct chess_think_s *t,
                       FAR struct chess_result_s *r)
{
  int n = atomic_fetch_add(&g_thinks, 1);
  struct chess_moves_s moves;
  struct chess_pos_s pos = t->pos;
  int i;

  while (atomic_load(&g_hold) && !atomic_load(t->cancel))
    {
      usleep(500);
    }

  memset(r, 0, sizeof(*r));
  chess_legal(&pos, &moves);
  r->move = moves.move[0];
  for (i = 0; g_replies != NULL && g_replies[i] != NULL; i++)
    {
      if (i == n)
        {
          r->move = chess_parse(&pos, g_replies[i]);
        }
    }

  r->best  = r->move;
  r->depth = 1;
}

/* The app's module on the loop, started a little after the system UI, as
 * Menu starts its task once Service states is asked
 */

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
  chessapp_init(g_d);
  g_d->dir         = g_games;
  g_d->now         = fixed_now;
  g_d->random      = fixed_random;
  g_d->brain.think = fake_think;
  g_start = g_d->module.start;
  g_d->module.start = app_later;
  assert_int_equal(pnut_module_add(loop, &g_d->module), 0);
}

/* A game on flash before the app starts */

static void make(int level, int colour, FAR const char *fen,
                 FAR const char *moves, uint32_t last)
{
  char one[16];
  size_t n;

  if (fen != NULL)
    {
      assert_int_equal(chess_game_new_fen(&g_kept, fen), 0);
    }
  else
    {
      chess_game_new(&g_kept);
    }

  g_kept.meta.level  = level;
  g_kept.meta.colour = colour;
  g_kept.meta.last   = last;
  for (; *moves != '\0'; moves += n + (moves[n] == ' '))
    {
      n = strcspn(moves, " ");
      memcpy(one, moves, n);
      one[n] = '\0';
      assert_int_equal(chess_game_play(&g_kept,
                                       chess_parse(&g_kept.pos, one)), 0);
    }
}

static void keep_game(uint16_t number)
{
  uint8_t buf[CHESSSTORE_BUF];
  int n = chess_game_save(&g_kept, buf, sizeof(buf));

  assert_true(n > 0);
  assert_int_equal(chessstore_write(g_games, number, buf, n), 0);
}

static void keep(uint16_t number, int level, int colour,
                 FAR const char *fen, FAR const char *moves, uint32_t last)
{
  make(level, colour, fen, moves, last);
  keep_game(number);
}

static FAR const struct chess_game_s *kept(uint16_t number)
{
  static uint8_t buf[CHESSSTORE_BUF];
  int n = chessstore_read(g_games, number, buf);

  assert_true(n > 0);
  assert_int_equal(chess_game_load(&g_kept, buf, n), 0);
  return &g_kept;
}

/* The board drawn: what a square shows; whether a label says so */

static FAR struct tpl_board_s *board(void)
{
  FAR struct app_scr_s *st = ui_top(&g_ui)->state;

  assert_ptr_equal(ui_top(&g_ui)->cls, &g_scr_app);
  assert_ptr_equal(st->tpl, &g_tpl_board);
  return &st->t.board;
}

static char piece(FAR const char *name)
{
  FAR struct tpl_board_s *b = board();
  bool turned = b->in.row_labels[0] == '1';
  int row = turned ? name[1] - '1' : '8' - name[1];
  int column = turned ? 'h' - name[0] : name[0] - 'a';

  return b->in.squares[row * 8 + column];
}

static bool shown_in(FAR lv_obj_t *obj, FAR const char *text)
{
  uint32_t i;

  if (obj == NULL || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN))
    {
      return false;
    }

  if (lv_obj_check_type(obj, &lv_label_class) &&
      strcmp(lv_label_get_text(obj), text) == 0)
    {
      return true;
    }

  for (i = 0; i < lv_obj_get_child_count(obj); i++)
    {
      if (shown_in(lv_obj_get_child(obj, i), text))
        {
          return true;
        }
    }

  return false;
}

static void shows(FAR const char *text)
{
  if (!shown_in(ui_top(&g_ui)->root, text))
    {
      fail_msg("not shown: %s", text);
    }
}

/* Keys: letters and digits as the keyboard gives them, "e4"; Enter; F1 */

static void type(FAR const char *text)
{
  for (; *text != '\0'; text++)
    {
      key((uint8_t)*text, false);
    }
}

static void enter(void)
{
  key(KEYMAP_ENTER, true);
}

static void f1(void)
{
  key(KEYMAP_F1, true);
}

static void start(void)
{
  assert_int_equal(host_start(&g_ui.host, CHESSAPP_ID), 0);
}

static int setup(void **state)
{
  static char files[] = APPS_DIR;
  char cmd[320];

  fake_setup(state);
  strcpy(g_named, CHESSAPP_ID);
  snprintf(cmd, sizeof(cmd), "cp %s/" CHESSAPP_ID ".manifest %s/", APPS_DIR,
           g_apps);
  assert_int_equal(system(cmd), 0);
  g_files = files;
  snprintf(g_games, sizeof(g_games), "%s/games", g_dir);
  g_d = calloc(1, sizeof(*g_d));
  assert_non_null(g_d);
  g_before  = app_module;
  g_replies = NULL;
  g_random  = 0;
  atomic_store(&g_thinks, 0);
  atomic_store(&g_hold, false);
  return 0;
}

static int teardown(void **state)
{
  int ret;

  atomic_store(&g_hold, false);
  ret = fake_teardown(state);     /* The loop is gone after it */
  chessapp_free(g_d);
  free(g_d);
  return ret;
}

/****************************************************************************
 * Name: test_chess_games
 *
 * Description:
 *   The games: the last changed first, each with the rook, the opponent and
 *   its level, whose move it is, when it last changed; one over; a damaged
 *   file's row; New game with its plus.  Delete asks, over them.  Without
 *   any game, New game alone.  A game of a later version of Chess's: its
 *   row, and why it cannot be opened.
 ****************************************************************************/

static void img_games(void)
{
  save("chess-games");
  f1();
  type("x");
}

static void img_delete(void)
{
  shows("Delete this game?");
  save("chess-delete");
}

static void img_empty(void)
{
  save("chess-games-none");
}

static void newer_open(void)
{
  shows("Game of a newer Chess");
  type("s");
  enter();
}

static void img_newer(void)
{
  shows("Couldn\xe2\x80\x99t open the game");
  save("chess-newer");
}

static void test_chess_games(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, start },
    { 1500, img_games },
    { 2300, img_delete },
    { 2400, NULL },
  };

  static const struct step_s none[] =
  {
    { 20, start },
    { 1500, img_empty },
    { 1600, NULL },
  };

  static const struct step_s newer[] =
  {
    { 20, start },
    { 1500, newer_open },
    { 2300, img_newer },
    { 2400, NULL },
  };

  uint8_t buf[CHESSSTORE_BUF];
  int n;

  run(none, 3);
  keep(1, 3, CHESS_WHITE, NULL, ITALIAN, FAKE_NOW - 1800);
  keep(2, 5, CHESS_BLACK, NULL, "e4 e5 Nf3", FAKE_NOW - 86400);
  make(1, CHESS_WHITE, NULL, "f3 e5 g4 Qh4", FAKE_NOW - 40 * 86400);
  keep_game(3);
  make(8, CHESS_BLACK, NULL, "f3 e5 g4 Qh4", FAKE_NOW - 400 * 86400);
  keep_game(4);
  assert_int_equal(chessstore_write(g_games, 5, (FAR const uint8_t *)"?",
                                    1), 0);
  chessapp_free(g_d);
  run(steps, 4);

  n = chessstore_read(g_games, 1, buf);
  assert_true(n > 0);
  buf[4]++;                       /* The version, after "pchs" */
  assert_int_equal(chessstore_write(g_games, 2, buf, n), 0);
  for (n = 3; n <= 5; n++)
    {
      assert_int_equal(chessstore_delete(g_games, n), 0);
    }

  chessapp_free(g_d);
  run(newer, 4);
}

/****************************************************************************
 * Name: test_chess_new
 *
 * Description:
 *   New game: the level and the colour, a row each, Start in the middle; the
 *   level's sheet.  E opens a row, Enter starts.
 ****************************************************************************/

static void img_new(void)
{
  shows("Start");
  save("chess-new");
  type("e");
}

static void img_level(void)
{
  shows("Level 3");
  save("chess-new-level");
}

static void test_chess_new(void **state)
{
  static const struct step_s steps[] =
  {
    { 20, start },
    { 1500, enter },
    { 2300, img_new },
    { 3000, img_level },
    { 3100, NULL },
  };

  run(steps, 5);
}

/****************************************************************************
 * Name: test_chess_board
 *
 * Description:
 *   The board as a game starts, and its options.  The design's position:
 *   the knight picked up with the cursor, over a square it can go to; then
 *   "Nd2" typed, which both knights can play; the moves so far.
 ****************************************************************************/

static void img_start(void)
{
  save("chess-start");
  f1();
}

static void img_options(void)
{
  save("chess-options");
}

static void board_cursor(void)
{
  type(" ");                      /* On e2 */
  type("dw");
  enter();
}

static void board_over(void)
{
  type("dww");
}

static void img_cursor(void)
{
  shows("Cursor" DOT "knight f3" ARROW "g5?");
  save("chess-cursor");
  key(KEYMAP_F3, true);           /* Cancel */
  type(" ");
  type("Nd2");
}

static void img_typed(void)
{
  shows("Nbd2 or Nfd2? Type b or f");
  save("chess-typed");
  key(KEYMAP_F3, true);           /* Clear */
}

static void board_moves(void)
{
  key(KEYMAP_F2, true);
}

static void img_moves(void)
{
  shows("6. O-O O-O");
  save("chess-moves");
}

static void test_chess_board(void **state)
{
  static const struct step_s first[] =
  {
    { 20, start },
    { 1500, enter },
    { 2300, img_start },
    { 3000, img_options },
    { 3100, NULL },
  };

  static const struct step_s steps[] =
  {
    { 20, start },
    { 1500, enter },
    { 1700, board_cursor },
    { 1900, board_over },
    { 2600, img_cursor },
    { 3400, img_typed },
    { 3600, board_moves },
    { 4300, img_moves },
    { 4400, NULL },
  };

  keep(1, 3, CHESS_WHITE, NULL, "", FAKE_NOW);
  run(first, 5);
  chessapp_free(g_d);
  keep(1, 3, CHESS_WHITE, NULL, ITALIAN, FAKE_NOW);
  run(steps, 9);
}

/****************************************************************************
 * Name: test_chess_thinking
 *
 * Description:
 *   A move played, the phone thinking: the line inverted, Moves; its reply
 *   gives check.  Seen from Black's side, a hint shown.
 ****************************************************************************/

static void think_move(void)
{
  atomic_store(&g_hold, true);
  type("Ng5");
  enter();
}

static void img_thinking(void)
{
  shows("7. Ng5");
  shows("thinking" DOTS);
  save("chess-thinking");
  atomic_store(&g_hold, false);
}

static void img_check(void)
{
  shows("7" DOTS " Bxf2+");
  shows("Check");
  save("chess-check");
}

static void black_hint(void)
{
  f1();
  type("h");
}

static void img_black(void)
{
  shows("Hint" DOT "bishop f8" ARROW "e7");
  save("chess-hint");
}

static void test_chess_thinking(void **state)
{
  static FAR const char *const replies[] =
  {
    "Bxf2", NULL
  };

  static FAR const char *const hints[] =
  {
    "Be7", NULL
  };

  static const struct step_s steps[] =
  {
    { 20, start },
    { 1500, enter },
    { 1700, think_move },
    { 2500, img_thinking },
    { 4600, img_check },
    { 4700, NULL },
  };

  static const struct step_s black[] =
  {
    { 20, start },
    { 1500, enter },
    { 2400, black_hint },
    { 4600, img_black },
    { 4700, NULL },
  };

  g_replies = replies;
  keep(1, 3, CHESS_WHITE, NULL, ITALIAN, FAKE_NOW);
  run(steps, 6);
  chessapp_free(g_d);
  g_replies = hints;
  atomic_store(&g_thinks, 0);
  keep(1, 3, CHESS_BLACK, NULL, "d4 d5 c4 e6 Nc3 Nf6 Bg5", FAKE_NOW);
  run(black, 5);
}

/****************************************************************************
 * Name: test_chess_ends
 *
 * Description:
 *   A pawn's last step typed, what it becomes asked over the board.  A mate:
 *   its words, New in the middle.  Resign asks.
 ****************************************************************************/

static void ends_type(void)
{
  type("b8");
  enter();
}

static void img_promotion(void)
{
  shows("The pawn becomes");
  save("chess-promotion");
}

static void ends_mate(void)
{
  type("Qxf7");
  enter();
}

static void img_mate(void)
{
  shows("4. Qxf7#");
  shows("Checkmate" DOT "you won");
  shows("New");
  save("chess-mate");
}

static void ends_resign(void)
{
  f1();
  type("r");
}

static void img_resign(void)
{
  shows("Resign this game?");
  save("chess-resign");
}

static void test_chess_ends(void **state)
{
  static const struct step_s promotion[] =
  {
    { 20, start },
    { 1500, enter },
    { 1700, ends_type },
    { 2500, img_promotion },
    { 2600, NULL },
  };

  static const struct step_s mate[] =
  {
    { 20, start },
    { 1500, enter },
    { 1700, ends_mate },
    { 2500, img_mate },
    { 2600, NULL },
  };

  static const struct step_s resign[] =
  {
    { 20, start },
    { 1500, enter },
    { 1700, ends_resign },
    { 2500, img_resign },
    { 2600, NULL },
  };

  keep(1, 3, CHESS_WHITE, "6k1/1P3ppp/8/8/8/6P1/5PKP/8 w - - 0 41", "",
       FAKE_NOW);
  run(promotion, 5);
  chessapp_free(g_d);
  keep(1, 3, CHESS_WHITE, NULL, "e4 e5 Bc4 Nc6 Qh5 Nf6", FAKE_NOW);
  run(mate, 5);
  chessapp_free(g_d);
  keep(1, 3, CHESS_WHITE, NULL, ITALIAN, FAKE_NOW);
  run(resign, 5);
}

/****************************************************************************
 * Name: test_chess_played
 *
 * Description:
 *   A whole game by keys alone, from Menu's Games: New game, White chosen,
 *   Start; moves typed with Shift and without, one with the cursor, one
 *   mended with Backspace; the mate.  Then New, and Back to the list, which
 *   has the game.  Each move and its answer are one partial refresh each:
 *   the first is full only when one is due.
 ****************************************************************************/

static void played_menu(void)
{
  /* The tile, as Menu opens it */

  assert_string_equal(g_ui_games.apps[0].id, CHESSAPP_ID);
  start();
}

static void played_new(void)
{
  shows("Against the phone");
  enter();
}

static void played_colour(void)
{
  type("s");
  type("e");
}

static void played_white(void)
{
  shows("Random colour");
  type("s");
  enter();
}

static void played_start(void)
{
  shows("White");
  enter();
}

static void played_first(void)
{
  assert_int_equal(piece("e2"), 'P');
  shows("your move");
  type("e4");
}

static void played_enter(void)
{
  shows("pawn e2" ARROW "e4");
  shows("e4|");
  enter();
}

static void played_second(void)
{
  assert_int_equal(piece("e4"), 'P');
  assert_int_equal(piece("e5"), 'p');
  assert_int_equal(board()->typed.len, 0);
  shows("1" DOTS " e5");
  type("Bc5");                    /* Meant: c4 */
  key(KEYMAP_BACKSPACE, true);
  type("4");
  enter();                        /* All at once: told in turn */
}

static void played_cursor(void)
{
  assert_int_equal(piece("c4"), 'B');
  assert_int_equal(piece("c6"), 'n');
  type(" ");                      /* On e2 */
  type("sa");
  enter();                        /* The queen, on d1 */
}

static void played_cursor_picked(void)
{
  shows("Cursor" DOT "queen d1" ARROW DOTS);
  type("ddddwwww");
  enter();                        /* h5 */
}

static void played_cursor_done(void)
{
  assert_int_equal(piece("h5"), 'Q');
  assert_int_equal(piece("f6"), 'n');
  type(" ");
  type("qxf7");
}

static void played_mate(void)
{
  g_partial = g_updates;
  g_full    = g_fulls;
  enter();
}

static void played_over(void)
{
  assert_int_equal(piece("f7"), 'Q');
  shows("4. Qxf7#");
  shows("Checkmate" DOT "you won");
  assert_int_equal(g_updates - g_partial, 1);
  assert_int_equal(kept(1)->end, CHESS_END_MATE);
  assert_int_equal(g_kept.plies, 7);
  assert_int_equal(g_kept.meta.colour, CHESS_WHITE);
  type("e4");                     /* Nothing takes it now */
  key(KEYMAP_F2, true);
}

static void played_again(void)
{
  shows("Start");
  shows("3 of 8" DOT "up to 5 s");
  key(KEYMAP_F3, true);
}

static void played_list(void)
{
  shows("Phone, level 3");
  shows("You won" DOT "4 moves");
  key(KEYMAP_F3, true);
}

static void played_left(void)
{
  assert_ptr_not_equal(ui_top(&g_ui)->cls, &g_scr_app);
}

static void test_chess_played(void **state)
{
  static FAR const char *const replies[] =
  {
    "e5", "Nc6", "Nf6", NULL
  };

  static const struct step_s steps[] =
  {
    { 20, played_menu },
    { 1500, played_new },
    { 1700, played_colour },
    { 1900, played_white },
    { 2100, played_start },
    { 2300, played_first },
    { 2500, played_enter },
    { 2800, played_second },
    { 3200, played_cursor },
    { 3400, played_cursor_picked },
    { 3700, played_cursor_done },
    { 7000, played_mate },
    { 8000, played_over },
    { 8200, played_again },
    { 8400, played_list },
    { 8700, played_left },
    { 8800, NULL },
  };

  g_replies = replies;
  run(steps, 17);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_chess_games, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chess_new, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chess_board, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chess_thinking, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chess_ends, setup, teardown),
    cmocka_unit_test_setup_teardown(test_chess_played, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_chess", tests, NULL, NULL);
}

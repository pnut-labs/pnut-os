/****************************************************************************
 * pnut-os/tests/unit/test_chesslimits.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Chess's engine at its limits: its source compiled here again, whole,
 * with arrays far smaller than the phone's, so that positions the rules
 * take reach their ends.  A root with more legal moves than the engine
 * keeps, a line as deep as the search may go, the moves' stack full: the
 * search stays inside its arrays and still answers with a legal move.
 *
 * At its own sizes no position is known that has more legal moves than
 * CHESS_MOVES_MAX (241 is the most found, test_chessengine.c), so its
 * bound can only be tested so.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <cmocka.h>

#include "chess.h"
#include "chessengine.h"
#include "chessgame.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The sizes: moves at the root, half-moves deep, moves on the stack */

#undef CHESS_MOVES_MAX
#undef CHESS_PLY_MAX
#define CHESS_MOVES_MAX   64
#define CHESS_PLY_MAX     8
#define STACK             (CHESS_PSEUDO_MAX + 300)

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* Moves made and not yet unmade, now and at most; the moves' stack, and
 * the furthest end of the room a list of moves was given in it
 */

static int g_ply;
static int g_deepest;
static FAR const uint16_t *g_stack;
static long g_furthest;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The rules' functions as the engine below calls them, watched */

static void watch_make(FAR struct chess_pos_s *pos, uint16_t move,
                       FAR struct chess_undo_s *undo)
{
  g_ply++;
  if (g_ply > g_deepest)
    {
      g_deepest = g_ply;
    }

  chess_make(pos, move, undo);
}

static void watch_unmake(FAR struct chess_pos_s *pos,
                         FAR const struct chess_undo_s *undo)
{
  g_ply--;
  chess_unmake(pos, undo);
}

static int watch_pseudo(FAR const struct chess_pos_s *pos, bool noisy,
                        FAR uint16_t *out)
{
  long end = (long)(out - g_stack) + CHESS_PSEUDO_MAX;

  if (end > g_furthest)
    {
      g_furthest = end;
    }

  return chess_pseudo(pos, noisy, out);
}

/* The engine, small, included after this: its functions under names of
 * their own, as the tests link the phone's too
 */

#define chess_engine_new   small_new
#define chess_engine_free  small_free
#define chess_engine_clear small_clear
#define chess_engine_table small_table
#define chess_level        small_level
#define chess_think_game   small_think_game
#define chess_think        small_think
#define chess_think_play   small_think_play
#define chess_accepts_draw small_accepts_draw
#define chess_bench        small_bench
#define chess_make         watch_make
#define chess_unmake       watch_unmake
#define chess_pseudo       watch_pseudo

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include "chessengine.c"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A think on text at level, to depth, nodes at most, watched */

static void watched(FAR struct chess_engine_s *e, FAR const char *text,
                    int level, int depth, uint32_t nodes,
                    FAR struct chess_result_s *r)
{
  static struct chess_think_s t;

  memset(&t, 0, sizeof(t));
  assert_int_equal(chess_fen_read(&t.pos, text), 0);
  t.level = level;
  t.depth = depth;
  t.nodes = nodes;
  t.seed = 1;
  t.only = CHESS_NOMOVE;
  g_ply = 0;
  g_deepest = 0;
  g_furthest = 0;
  g_stack = e->move;
  small_think(e, &t, r);
  assert_int_equal(g_ply, 0);
  assert_true(chess_is_legal(&t.pos, r->move));
}

/****************************************************************************
 * Tests
 ****************************************************************************/

/* 241 legal moves where the root holds 64: the first 64 in order are
 * searched, the rest left out, at every level
 */

static void test_limits_root(FAR void **state)
{
  static const char *const text =
    "kbQ1QQ1K/nbQ4Q/Q4Q2/3Q4/1Q4Q1/4Q3/2Q4Q/Q4Q2 w - - 0 1";

  FAR struct chess_engine_s *e = small_new(CHESS_TABLE_MIN);
  struct chess_moves_s moves;
  struct chess_result_s r;
  struct chess_pos_s pos;
  int level;

  assert_non_null(e);
  assert_int_equal(chess_fen_read(&pos, text), 0);
  assert_true(chess_legal(&pos, &moves) > CHESS_MOVES_MAX);
  for (level = 1; level <= CHESS_LEVEL_MAX; level++)
    {
      watched(e, text, level, 0, 20000, &r);
      assert_int_equal(e->nroot, CHESS_MOVES_MAX);
      assert_true(r.depth >= 1);
      assert_in_range(e->nlast, 1, CHESS_MOVES_MAX);
    }

  small_free(e);
}

/* A line of checks and captures goes past the depth asked, never past
 * CHESS_PLY_MAX
 */

static void test_limits_ply(FAR void **state)
{
  static const char *const where[] =
    {
      "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - "
      "0 1",
      "6N1/2kb4/2q5/8/1KQ5/8/8/8 w - - 0 1",
      "8/8/4k3/8/8/8/8/R3K3 w - - 0 1"
    };

  FAR struct chess_engine_s *e = small_new(CHESS_TABLE_MIN);
  struct chess_result_s r;
  size_t i;

  assert_non_null(e);
  for (i = 0; i < sizeof(where) / sizeof(where[0]); i++)
    {
      watched(e, where[i], 8, 200, 60000, &r);
      assert_int_equal(g_deepest, CHESS_PLY_MAX - 1);
    }

  /* No depth asked for goes past it either: the last half-move the search
   * has room for ends the think
   */

  watched(e, "k7/8/8/p7/P7/8/8/K7 w - - 0 1", 8, 200, 60000, &r);
  assert_int_equal(r.depth, CHESS_PLY_MAX - 2);
  assert_false(r.stopped);

  small_free(e);
}

/* Lists of many moves on both sides: a position is searched on only
 * while the stack has room for the longest list
 */

static void test_limits_stack(FAR void **state)
{
  FAR struct chess_engine_s *e = small_new(CHESS_TABLE_MIN);
  struct chess_result_s r;

  assert_non_null(e);
  watched(e, "q2qk2q/8/1q4q1/8/8/1Q4Q1/8/Q2QK2Q w - - 0 1", 8, 6, 60000,
          &r);
  assert_in_range(g_furthest, STACK - 100, STACK);
  small_free(e);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_limits_root),
    cmocka_unit_test(test_limits_ply),
    cmocka_unit_test(test_limits_stack),
  };

  return cmocka_run_group_tests_name("chesslimits", tests, NULL, NULL);
}

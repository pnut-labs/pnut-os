/****************************************************************************
 * pnut-os/tests/unit/test_fold.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Twofold's game (fold.c): slides and merges each way, one merge a tile a
 * move, the new tiles from a random source the test scripts, the points,
 * the best of each size, the undo, no move left, the game saved.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <string.h>

#include <cmocka.h>

#include "fold.h"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A random source placing a new tile on the last empty square of a
 * game's board, a 1: its calls counted, every other one the square's
 */

struct last_s
{
  FAR struct fold_s *g;
  int calls;
};

/* The random numbers given, in order; past them, 1 */

struct script_s
{
  FAR const uint32_t *v;
  int n;
  int at;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint32_t scripted(FAR void *arg)
{
  FAR struct script_s *s = arg;

  return s->at < s->n ? s->v[s->at++] : 1;
}

/* A random source that places a new tile on the first empty square, a 1:
 * its numbers, 0 then 1, again and again
 */

static uint32_t first_one(FAR void *arg)
{
  FAR int *calls = arg;

  return (*calls)++ % 2 == 0 ? 0 : 1;
}

static uint32_t last_empty(FAR void *arg)
{
  FAR struct last_s *l = arg;
  uint32_t empty = 0;
  int i;

  if (l->calls++ % 2 != 0)
    {
      return 1;
    }

  for (i = 0; i < l->g->side * l->g->side; i++)
    {
      empty += l->g->now.squares[i] == 0;
    }

  return empty - 1;
}

/* A game of side with the board given, row by row, nothing to undo */

static void board(FAR struct fold_s *g, uint8_t side,
                  FAR const uint8_t *squares)
{
  memset(g, 0, sizeof(*g));
  g->side = side;
  memcpy(g->now.squares, squares, side * side);
}

/* The board without its new tile: the square the random source placed it
 * on (first_one's: the first empty one) emptied again
 */

static void unspawn(FAR struct fold_s *g, FAR const uint8_t *before)
{
  int i;

  for (i = 0; i < g->side * g->side; i++)
    {
      if (g->now.squares[i] != 0 && before[i] == 0)
        {
          g->now.squares[i] = 0;
          return;
        }
    }
}

/****************************************************************************
 * Name: test_fold_slides
 *
 * Description:
 *   A tile slides as far as it goes each way, the others behind it; the
 *   new tile comes on an empty square after.
 ****************************************************************************/

static void test_fold_slides(void **state)
{
  static const uint8_t start[16] =
  {
    0, 0, 0, 0,
    0, 3, 0, 0,
    0, 0, 0, 1,
    0, 0, 0, 0
  };

  static const uint8_t up[16] =
  {
    0, 3, 0, 1,
    0, 0, 0, 0,
    0, 0, 0, 0,
    0, 0, 0, 0
  };

  static const uint8_t down[16] =
  {
    0, 0, 0, 0,
    0, 0, 0, 0,
    0, 0, 0, 0,
    0, 3, 0, 1
  };

  static const uint8_t left[16] =
  {
    0, 0, 0, 0,
    3, 0, 0, 0,
    1, 0, 0, 0,
    0, 0, 0, 0
  };

  static const uint8_t right[16] =
  {
    0, 0, 0, 0,
    0, 0, 0, 3,
    0, 0, 0, 1,
    0, 0, 0, 0
  };

  static const uint8_t *const want[4] =
  {
    up, down, left, right
  };

  struct fold_s g;
  uint8_t was[16];
  int calls = 0;
  int way;

  for (way = FOLD_UP; way <= FOLD_RIGHT; way++)
    {
      board(&g, 4, start);
      assert_int_equal(fold_move(&g, way, first_one, &calls), 0);
      memcpy(was, want[way], sizeof(was));
      unspawn(&g, was);
      assert_memory_equal(g.now.squares, want[way], 16);
      assert_int_equal(g.moves, 1);
      assert_true(g.undo);
    }
}

/****************************************************************************
 * Name: test_fold_merges
 *
 * Description:
 *   Two tiles of a level that meet become one of the next, each way; a
 *   merge into level n scores n points; a tile merges once a move: four
 *   alike make two, three make one and one (the pair nearest the edge
 *   first), and a tile made by a merge stays as it is.
 ****************************************************************************/

static int row_left(FAR const uint8_t *row, FAR uint8_t *out)
{
  struct fold_s g;
  struct last_s l;
  uint8_t was[16];
  int points;

  memset(was, 0, sizeof(was));
  memcpy(was, row, 4);
  board(&g, 4, was);
  l.g = &g;
  l.calls = 0;
  points = fold_move(&g, FOLD_LEFT, last_empty, &l);
  assert_int_equal(g.now.squares[15], 1);   /* The new tile */
  memcpy(out, g.now.squares, 4);
  return points;
}

static void test_fold_merges(void **state)
{
  static const uint8_t pair[4] =
  {
    1, 1, 0, 0
  };

  static const uint8_t four[4] =
  {
    2, 2, 2, 2
  };

  static const uint8_t three[4] =
  {
    2, 2, 2, 0
  };

  static const uint8_t made[4] =
  {
    1, 1, 2, 0
  };

  static const uint8_t apart[4] =
  {
    3, 0, 0, 3
  };

  static const uint8_t column[16] =
  {
    0, 4, 0, 0,
    0, 4, 0, 0,
    0, 1, 0, 0,
    0, 1, 0, 0
  };

  struct fold_s g;
  struct last_s l;
  uint8_t out[4];

  l.g = &g;
  l.calls = 0;
  assert_int_equal(row_left(pair, out), 2);
  assert_int_equal(out[0], 2);
  assert_int_equal(out[1], 0);

  assert_int_equal(row_left(four, out), 6);
  assert_int_equal(out[0], 3);
  assert_int_equal(out[1], 3);
  assert_int_equal(out[2], 0);

  assert_int_equal(row_left(three, out), 3);
  assert_int_equal(out[0], 3);
  assert_int_equal(out[1], 2);

  assert_int_equal(row_left(made, out), 2);
  assert_int_equal(out[0], 2);
  assert_int_equal(out[1], 2);

  assert_int_equal(row_left(apart, out), 4);
  assert_int_equal(out[0], 4);

  /* Down a column: the pairs nearest the bottom edge */

  board(&g, 4, column);
  assert_int_equal(fold_move(&g, FOLD_DOWN, last_empty, &l), 5 + 2);
  assert_int_equal(g.now.squares[3 * 4 + 1], 2);
  assert_int_equal(g.now.squares[2 * 4 + 1], 5);
  assert_int_equal(g.now.score, 7);

  /* Right along a row, up a column */

  board(&g, 4, column);
  assert_int_equal(fold_move(&g, FOLD_UP, last_empty, &l), 7);
  assert_int_equal(g.now.squares[1], 5);
  assert_int_equal(g.now.squares[4 + 1], 2);

  board(&g, 4, pair);
  assert_int_equal(fold_move(&g, FOLD_RIGHT, last_empty, &l), 2);
  assert_int_equal(g.now.squares[3], 2);
  assert_int_equal(g.now.squares[0], 0);
}

/****************************************************************************
 * Name: test_fold_spawn
 *
 * Description:
 *   A new tile: on the empty square the first number picks among the
 *   empty ones, a 2 when the second is a multiple of FOLD_TWO_IN, else a
 *   1; none on a full board.  A new game: two tiles, the score 0.
 ****************************************************************************/

static void test_fold_spawn(void **state)
{
  static const uint32_t numbers[] =
  {
    5, 3,                         /* The sixth empty square, a 1 */
    15 + 2, FOLD_TWO_IN * 7,      /* The third of 15, a 2 */
    0, 0
  };

  struct script_s s =
  {
    numbers, sizeof(numbers) / sizeof(numbers[0]), 0
  };

  struct fold_s g;
  int i;

  memset(&g, 0, sizeof(g));
  g.side = 4;
  assert_int_equal(fold_spawn(&g, scripted, &s), 5);
  assert_int_equal(g.now.squares[5], 1);
  assert_int_equal(fold_spawn(&g, scripted, &s), 2);
  assert_int_equal(g.now.squares[2], 2);

  for (i = 0; i < 16; i++)
    {
      g.now.squares[i] = (i % 2) + 1;
    }

  assert_int_equal(fold_spawn(&g, scripted, &s), -1);

  s.at = 0;
  g.best[0] = 40;
  fold_new(&g, 4, scripted, &s);
  assert_int_equal(g.now.squares[5], 1);
  assert_int_equal(g.now.squares[2], 2);
  assert_int_equal(g.now.score, 0);
  assert_int_equal(g.moves, 0);
  assert_false(g.undo);
  assert_int_equal(fold_best(&g), 40);

  fold_new(&g, 7, scripted, &s);   /* Not a size: the smallest */
  assert_int_equal(g.side, 4);
  fold_new(&g, 5, scripted, &s);
  assert_int_equal(g.side, 5);
  assert_int_equal(fold_best(&g), 0);
}

/****************************************************************************
 * Name: test_fold_still
 *
 * Description:
 *   A move that moves no tile changes nothing: no new tile, no move
 *   counted, the undo as it was.
 ****************************************************************************/

static void test_fold_still(void **state)
{
  static const uint8_t start[16] =
  {
    1, 2, 0, 0,
    3, 0, 0, 0,
    0, 0, 0, 0,
    0, 0, 0, 0
  };

  struct fold_s g;
  int calls = 0;

  board(&g, 4, start);
  assert_int_equal(fold_move(&g, FOLD_LEFT, first_one, &calls), FOLD_STILL);
  assert_int_equal(fold_move(&g, FOLD_UP, first_one, &calls), FOLD_STILL);
  assert_int_equal(fold_move(&g, 9, first_one, &calls), FOLD_STILL);
  assert_memory_equal(g.now.squares, start, 16);
  assert_int_equal(calls, 0);
  assert_int_equal(g.moves, 0);
  assert_false(g.undo);
}

/****************************************************************************
 * Name: test_fold_best
 *
 * Description:
 *   The score adds each move's points; its size's best follows it past
 *   the old best, the other size's stays.
 ****************************************************************************/

static void test_fold_best(void **state)
{
  static const uint8_t start[16] =
  {
    3, 3, 0, 0,
    2, 2, 0, 0,
    0, 0, 0, 0,
    0, 0, 0, 0
  };

  struct fold_s g;
  int calls = 0;

  board(&g, 4, start);
  g.best[0] = 5;
  g.best[1] = 99;
  g.now.score = 1;
  assert_int_equal(fold_move(&g, FOLD_LEFT, first_one, &calls), 4 + 3);
  assert_int_equal(g.now.score, 8);
  assert_int_equal(fold_best(&g), 8);
  assert_int_equal(g.best[1], 99);
}

/****************************************************************************
 * Name: test_fold_undo
 *
 * Description:
 *   Undo puts the board and the score back as before the last move, its
 *   new tile gone; once: a second undo does nothing.  A best reached
 *   stays.
 ****************************************************************************/

static void test_fold_undo(void **state)
{
  static const uint8_t start[16] =
  {
    0, 2, 0, 2,
    0, 0, 1, 0,
    0, 0, 0, 0,
    0, 0, 0, 0
  };

  struct fold_s g;
  int calls = 0;

  board(&g, 4, start);
  g.now.score = 10;
  assert_false(fold_undo(&g));
  assert_int_equal(fold_move(&g, FOLD_LEFT, first_one, &calls), 3);
  assert_int_equal(g.now.score, 13);
  assert_int_equal(fold_best(&g), 13);
  assert_int_equal(g.moves, 1);
  assert_true(fold_undo(&g));
  assert_memory_equal(g.now.squares, start, 16);
  assert_int_equal(g.now.score, 10);
  assert_int_equal(g.moves, 0);
  assert_int_equal(fold_best(&g), 13);
  assert_false(fold_undo(&g));
  assert_memory_equal(g.now.squares, start, 16);
}

/****************************************************************************
 * Name: test_fold_stuck
 *
 * Description:
 *   A full board with no two alike side by side: no move left, each way
 *   still; one with a pair, or an empty square, has one.  Playing: a move
 *   made and one left.
 ****************************************************************************/

static void test_fold_stuck(void **state)
{
  static const uint8_t stuck[16] =
  {
    1, 2, 1, 2,
    2, 1, 2, 1,
    1, 2, 1, 2,
    2, 1, 2, 1
  };

  struct fold_s g;
  int calls = 0;
  int way;

  board(&g, 4, stuck);
  assert_false(fold_can_move(&g));
  for (way = FOLD_UP; way <= FOLD_RIGHT; way++)
    {
      assert_int_equal(fold_move(&g, way, first_one, &calls), FOLD_STILL);
    }

  g.moves = 3;
  assert_false(fold_playing(&g));

  g.now.squares[15] = 2;          /* Beside the 2 above it */
  assert_true(fold_can_move(&g));
  assert_true(fold_playing(&g));
  g.now.squares[15] = 0;
  assert_true(fold_can_move(&g));
  g.moves = 0;
  assert_false(fold_playing(&g));
}

/****************************************************************************
 * Name: test_fold_five
 *
 * Description:
 *   On 5 by 5: a row of five slid right, merged from the right edge: the
 *   2s' pair nearest it, the third 2 alone, the 1s' pair; the new tile on
 *   the last of the 21 squares empty; no move left on a full board.
 ****************************************************************************/

static void test_fold_five(void **state)
{
  static const uint8_t start[25] =
  {
    1, 1, 2, 2, 2,
    0, 0, 0, 0, 0,
    0, 0, 0, 0, 0,
    0, 0, 0, 0, 0,
    0, 0, 0, 0, 4
  };

  static const uint32_t last[] =
  {
    20, 1
  };

  struct script_s s =
  {
    last, 2, 0
  };

  struct fold_s g;
  int i;

  board(&g, 5, start);
  assert_int_equal(fold_move(&g, FOLD_RIGHT, scripted, &s), 3 + 2);
  assert_int_equal(g.now.squares[4], 3);
  assert_int_equal(g.now.squares[3], 2);
  assert_int_equal(g.now.squares[2], 2);
  assert_int_equal(g.now.squares[1], 0);
  assert_int_equal(g.now.squares[0], 0);
  assert_int_equal(g.now.squares[24], 4);
  assert_int_equal(g.now.squares[23], 1);
  assert_int_equal(fold_best(&g), 5);
  assert_int_equal(g.best[0], 0);

  for (i = 0; i < 25; i++)
    {
      g.now.squares[i] = (i / 5 + i % 5) % 2 + 1;
    }

  assert_false(fold_can_move(&g));
}

/****************************************************************************
 * Name: test_fold_saved
 *
 * Description:
 *   A game saved and loaded back is the same game; bytes that are not one
 *   (short, another mark or version, a side not of the sizes, a level
 *   past the highest, a tile past the board's side) are refused, the game
 *   left as it was.
 ****************************************************************************/

static void test_fold_saved(void **state)
{
  static const uint8_t start[16] =
  {
    1, 2, 0, 0,
    3, 0, 0, 7,
    0, 0, 0, 0,
    0, 0, 9, 0
  };

  struct fold_s g;
  struct fold_s back;
  uint8_t buf[FOLD_SAVED];
  uint8_t bad[FOLD_SAVED];
  int calls = 0;

  board(&g, 4, start);
  g.best[0] = 1234567;
  g.best[1] = 89;
  g.now.score = 70000;
  assert_true(fold_move(&g, FOLD_DOWN, first_one, &calls) >= 0);
  fold_save(&g, buf);

  memset(&back, 0xff, sizeof(back));
  assert_int_equal(fold_load(&back, buf, sizeof(buf)), 0);
  assert_int_equal(back.side, 4);
  assert_true(back.undo);
  assert_int_equal(back.moves, 1);
  assert_int_equal(back.best[0], 1234567);
  assert_int_equal(back.best[1], 89);
  assert_int_equal(back.now.score, g.now.score);
  assert_memory_equal(back.now.squares, g.now.squares, FOLD_SQUARES);
  assert_int_equal(back.before.score, 70000);
  assert_memory_equal(back.before.squares, g.before.squares, FOLD_SQUARES);

  memset(&back, 0, sizeof(back));
  assert_int_equal(fold_load(&back, buf, sizeof(buf) - 1), -EINVAL);

  memcpy(bad, buf, sizeof(bad));
  bad[0] = 'x';
  assert_int_equal(fold_load(&back, bad, sizeof(bad)), -EINVAL);

  memcpy(bad, buf, sizeof(bad));
  bad[4] = 2;
  assert_int_equal(fold_load(&back, bad, sizeof(bad)), -EINVAL);

  memcpy(bad, buf, sizeof(bad));
  bad[5] = 6;
  assert_int_equal(fold_load(&back, bad, sizeof(bad)), -EINVAL);

  memcpy(bad, buf, sizeof(bad));
  bad[20 + 4 + 3] = FOLD_LEVEL_MAX + 1;
  assert_int_equal(fold_load(&back, bad, sizeof(bad)), -EINVAL);

  memcpy(bad, buf, sizeof(bad));
  bad[20 + 4 + 20] = 1;           /* Square 20: none on 4 by 4 */
  assert_int_equal(fold_load(&back, bad, sizeof(bad)), -EINVAL);
  assert_int_equal(back.side, 0);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_fold_slides),
    cmocka_unit_test(test_fold_merges),
    cmocka_unit_test(test_fold_spawn),
    cmocka_unit_test(test_fold_still),
    cmocka_unit_test(test_fold_best),
    cmocka_unit_test(test_fold_undo),
    cmocka_unit_test(test_fold_stuck),
    cmocka_unit_test(test_fold_five),
    cmocka_unit_test(test_fold_saved),
  };

  return cmocka_run_group_tests_name("fold", tests, NULL, NULL);
}

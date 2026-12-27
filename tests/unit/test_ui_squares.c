/****************************************************************************
 * pnut-os/tests/unit/test_ui_squares.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A Board's squares in pixels (squares.c): where they are for so many rows
 * and columns; each drawn inside itself alone, whatever is on it; a picture
 * as many whole times as big as fits, in the middle; the marks grown with a
 * larger square; ink where it is paper, paper on a picture's ink; the shade
 * dots, or a grey; a square drawn the same again no change.  How they look
 * is test_ui_board.c's, in pictures.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include <cmocka.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pnut/ui.pb.h"

#include "squares.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MARKS_ALL  (PNUT_UI_BOARD_MARK_BOX | \
                    PNUT_UI_BOARD_MARK_TRIANGLES | \
                    PNUT_UI_BOARD_MARK_BRACKETS | \
                    PNUT_UI_BOARD_MARK_PICKED_UP | \
                    PNUT_UI_BOARD_MARK_DASHED)
#define OUTSIDE    0x77           /* No ink a square draws */

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct squares_s g_b;
static struct pictures_s g_set;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A pixel of a square, x and y from its corner */

static uint8_t at(int i, int x, int y)
{
  lv_area_t area;

  squares_area(&g_b, i, &area);
  return g_b.px[(area.y1 + y) * SQUARES_W + area.x1 + x];
}

/* One set, of one picture of so many pixels, all of one kind but for its
 * first, in its top left corner
 */

static void picture(int size, int first, int rest)
{
  size_t row = PICTURES_ROW(size);
  int y;

  free(g_set.cells);
  memset(&g_set, 0, sizeof(g_set));
  strcpy(g_set.set.letters, "a");
  g_set.set.size = size;
  g_set.cells = malloc(size * row);
  assert_non_null(g_set.cells);
  for (y = 0; y < size; y++)
    {
      memset(&g_set.cells[y * row], rest * 0x55, row);
    }

  g_set.cells[0] = (g_set.cells[0] & 0x3f) | first << 6;
}

static struct square_s square(bool shaded, uint8_t marks, int cell)
{
  struct square_s sq;

  memset(&sq, 0, sizeof(sq));
  sq.shaded = shaded;
  sq.marks  = marks;
  sq.cell   = cell;
  sq.set    = &g_set;
  return sq;
}

/* The square of 28 px in the middle of 8 by 8 */

static void draw(FAR const struct square_s *sq)
{
  squares_square(&g_b, 27, sq);
}

/****************************************************************************
 * Name: test_squares_place
 *
 * Description:
 *   8 by 8 with labels: squares of 28 px, at the right edge, under no
 *   margin; without, in the middle.  Others as large as fits, whole pixels,
 *   in the middle; the marks grow at 56 and at 84.  A point's square, and
 *   none off them.
 ****************************************************************************/

static void place(int rows, int columns, bool labelled, int side, int x,
                  int y, int scale)
{
  squares_place(&g_b, rows, columns, labelled);
  assert_int_equal(g_b.side, side);
  assert_int_equal(g_b.x, x);
  assert_int_equal(g_b.y, y);
  assert_int_equal(g_b.scale, scale);
  assert_true(x + columns * side <= SQUARES_W);
  assert_true(y + rows * side <= SQUARES_H);
}

static void test_squares_place(void **state)
{
  place(8, 8, true, 28, 16, 0, 1);
  place(8, 8, false, 28, 8, 0, 1);
  place(6, 5, false, 37, 27, 1, 1);
  place(5, 8, true, 28, 16, 42, 1);
  place(5, 8, false, 29, 4, 39, 1);
  place(4, 4, true, 56, 16, 0, 2);
  place(3, 3, true, 74, 17, 1, 2);
  place(2, 2, false, 112, 8, 0, 3);
  place(1, 8, true, 28, 16, 98, 1);
  place(1, 1, true, 224, 16, 0, 3);

  squares_place(&g_b, 8, 8, true);
  assert_int_equal(squares_at(&g_b, 16, 0), 0);
  assert_int_equal(squares_at(&g_b, 43, 27), 0);
  assert_int_equal(squares_at(&g_b, 44, 28), 9);
  assert_int_equal(squares_at(&g_b, 239, 223), 63);
  assert_int_equal(squares_at(&g_b, 15, 100), -1);
  assert_int_equal(squares_at(&g_b, 100, 224), -1);
  assert_int_equal(squares_at(&g_b, 100, -1), -1);
  squares_place(&g_b, 6, 5, false);
  assert_int_equal(squares_at(&g_b, 27 + 5 * 37, 100), -1);

  /* The frame: on the left alone at 8 by 8 with labels */

  squares_place(&g_b, 8, 8, true);
  assert_int_equal(g_b.px[15], SQUARES_INK);
  assert_int_equal(g_b.px[14], SQUARES_PAPER);
  squares_place(&g_b, 6, 5, false);
  assert_int_equal(g_b.px[26], SQUARES_INK);
  assert_int_equal(g_b.px[27 + 185], SQUARES_INK);
  assert_int_equal(g_b.px[27 + 186], SQUARES_PAPER);
}

/****************************************************************************
 * Name: test_squares_inside
 *
 * Description:
 *   A square with every mark, a picture larger than itself, a letter and
 *   the cursor changes no pixel outside it, at any size; nor does a row's
 *   label.
 ****************************************************************************/

static void test_squares_inside(void **state)
{
  static const uint8_t rows[] =
  {
    8, 6, 4, 3
  };

  static const uint8_t columns[] =
  {
    8, 5, 4, 2
  };

  struct square_s sq = square(true, MARKS_ALL, 0);
  lv_area_t area;
  int last;
  int i;
  int k;

  picture(64, PICTURES_INK, PICTURES_INK);
  for (i = 0; i < 4; i++)
    {
      squares_place(&g_b, rows[i], columns[i], true);
      last = rows[i] * columns[i] - 2;
      for (k = 0; k < 3; k++)
        {
          memset(g_b.px, OUTSIDE, SQUARES_W * SQUARES_H);
          sq.cursor = k == 1;
          sq.marks  = k == 1 ? MARKS_ALL : PNUT_UI_BOARD_MARK_BRACKETS;
          sq.label  = 'g';
          if (k == 2)
            {
              squares_label(&g_b, rows[i] - 1, '8');
              squares_label_area(&g_b, rows[i] - 1, &area);
            }
          else
            {
              squares_square(&g_b, last, &sq);
              squares_area(&g_b, last, &area);
            }

          for (int y = 0; y < SQUARES_H; y++)
            {
              for (int x = 0; x < SQUARES_W; x++)
                {
                  bool in = x >= area.x1 && x <= area.x2 && y >= area.y1 &&
                            y <= area.y2;

                  if ((g_b.px[y * SQUARES_W + x] == OUTSIDE) == in)
                    {
                      printf("%d: %d, %d\n", i, x, y);
                      fail();
                    }
                }
            }
        }
    }
}

/****************************************************************************
 * Name: test_squares_picture
 *
 * Description:
 *   A picture of 22 px in the middle of 28: 1 time as big, 3 px from each
 *   side.  Of 14: 2 times, all of it.  Of 9: 3 times, half a pixel off the
 *   middle.  Of 5: 3 times still.  Of 30: 1 time, cut all round.  Clear
 *   pixels show the shade, paper ones hide it.
 ****************************************************************************/

static void corner(int size, int from, int times)
{
  struct square_s sq = square(false, 0, 0);
  int x;

  picture(size, PICTURES_INK, PICTURES_CLEAR);
  draw(&sq);
  for (x = 0; x < 28; x++)
    {
      assert_int_equal(at(27, x, from), x >= from && x < from + times ?
                                        SQUARES_INK : SQUARES_PAPER);
      assert_int_equal(at(27, from, x), x >= from && x < from + times ?
                                        SQUARES_INK : SQUARES_PAPER);
    }
}

static void test_squares_picture(void **state)
{
  struct square_s sq = square(true, 0, 0);
  int n = 0;
  int x;

  squares_place(&g_b, 8, 8, true);
  corner(22, 3, 1);
  corner(14, 0, 2);
  corner(9, 0, 3);
  corner(5, 6, 3);

  picture(30, PICTURES_CLEAR, PICTURES_INK);
  draw(&sq);
  assert_int_equal(at(27, 0, 0), SQUARES_INK);
  assert_int_equal(at(27, 27, 27), SQUARES_INK);

  picture(22, PICTURES_CLEAR, PICTURES_PAPER);
  draw(&sq);
  assert_int_equal(at(27, 0, 0), SQUARES_INK);      /* The shade's dots */
  assert_int_equal(at(27, 3, 3), SQUARES_INK);      /* ... through it */
  for (x = 4; x < 25; x++)
    {
      assert_int_equal(at(27, x, 10), SQUARES_PAPER);
    }

  /* 2 dots in each 3 by 3, from the corner, or a grey */

  sq.cell = -1;
  draw(&sq);
  for (x = 0; x < 27 * 27; x++)
    {
      n += at(27, x % 27, x / 27) == SQUARES_INK;
    }

  assert_int_equal(n, 2 * 81);
  g_b.grey = true;
  draw(&sq);
  assert_int_equal(at(27, 0, 0), SQUARES_GREY);
  assert_int_equal(at(27, 27, 5), SQUARES_GREY);
  g_b.grey = false;
}

/****************************************************************************
 * Name: test_squares_marks
 *
 * Description:
 *   A mark is ink, and paper on a picture's ink; the brackets are paper on
 *   the triangles too.  The picked-up frame's inner line goes under the
 *   picture.  The cursor is ink over a light and a dark picture as large as
 *   the square, a pixel of paper inside it on the dark.  In a square twice
 *   as big a mark is twice as big.
 ****************************************************************************/

static void test_squares_marks(void **state)
{
  struct square_s sq;

  squares_place(&g_b, 8, 8, true);
  picture(28, PICTURES_INK, PICTURES_INK);

  sq = square(false, PNUT_UI_BOARD_MARK_TRIANGLES, -1);
  draw(&sq);
  assert_int_equal(at(27, 8, 0), SQUARES_INK);
  assert_int_equal(at(27, 9, 0), SQUARES_PAPER);
  assert_int_equal(at(27, 27, 19), SQUARES_INK);
  sq.cell = 0;
  draw(&sq);
  assert_int_equal(at(27, 8, 0), SQUARES_PAPER);
  assert_int_equal(at(27, 9, 0), SQUARES_INK);

  sq = square(false, PNUT_UI_BOARD_MARK_TRIANGLES |
                     PNUT_UI_BOARD_MARK_BRACKETS, -1);
  draw(&sq);
  assert_int_equal(at(27, 0, 0), SQUARES_PAPER);
  assert_int_equal(at(27, 2, 2), SQUARES_INK);
  assert_int_equal(at(27, 8, 0), SQUARES_INK);

  sq = square(true, PNUT_UI_BOARD_MARK_PICKED_UP, -1);
  draw(&sq);
  assert_int_equal(at(27, 1, 14), SQUARES_INK);
  assert_int_equal(at(27, 3, 3), SQUARES_PAPER);    /* No dots */
  assert_int_equal(at(27, 4, 14), SQUARES_INK);
  picture(28, PICTURES_PAPER, PICTURES_PAPER);
  sq.cell = 0;
  draw(&sq);
  assert_int_equal(at(27, 1, 14), SQUARES_INK);
  assert_int_equal(at(27, 4, 14), SQUARES_PAPER);

  sq = square(false, 0, 0);
  sq.cursor = true;
  draw(&sq);
  assert_int_equal(at(27, 2, 14), SQUARES_INK);
  assert_int_equal(at(27, 3, 14), SQUARES_PAPER);
  picture(28, PICTURES_INK, PICTURES_INK);
  draw(&sq);
  assert_int_equal(at(27, 2, 14), SQUARES_INK);
  assert_int_equal(at(27, 3, 14), SQUARES_PAPER);
  assert_int_equal(at(27, 4, 14), SQUARES_INK);

  squares_place(&g_b, 4, 4, true);
  sq = square(false, PNUT_UI_BOARD_MARK_BOX, -1);
  squares_square(&g_b, 5, &sq);
  assert_int_equal(at(5, 17, 28), SQUARES_PAPER);
  assert_int_equal(at(5, 18, 28), SQUARES_INK);
  assert_int_equal(at(5, 21, 28), SQUARES_INK);
  assert_int_equal(at(5, 22, 28), SQUARES_PAPER);
}

/****************************************************************************
 * Name: test_squares_label
 *
 * Description:
 *   A letter in a square's corner: drawn, its tail inside; left out under
 *   the cursor, on a picked-up square and with the triangles.
 ****************************************************************************/

static void test_squares_label(void **state)
{
  struct square_s sq = square(false, 0, -1);

  squares_place(&g_b, 8, 8, true);
  draw(&sq);
  sq.label = 'g';
  assert_true(squares_square(&g_b, 27, &sq));
  assert_false(squares_square(&g_b, 27, &sq));      /* The same again */
  assert_int_equal(at(27, 23, 27), SQUARES_PAPER);  /* Under its tail */
  sq.cursor = true;
  draw(&sq);
  sq.label = 0;
  assert_false(squares_square(&g_b, 27, &sq));
  sq.cursor = false;
  sq.marks  = PNUT_UI_BOARD_MARK_TRIANGLES;
  draw(&sq);
  sq.label = 'g';
  assert_false(squares_square(&g_b, 27, &sq));
  sq.marks = PNUT_UI_BOARD_MARK_PICKED_UP;
  draw(&sq);
  sq.label = 0;
  assert_false(squares_square(&g_b, 27, &sq));

  assert_true(squares_label(&g_b, 3, '5'));
  assert_false(squares_label(&g_b, 3, '5'));
  assert_true(squares_label(&g_b, 3, 0));
  assert_false(squares_label(&g_b, 3, 0));
}

static int setup(void **state)
{
  lv_init();                      /* The letters' */
  memset(&g_b, 0, sizeof(g_b));
  g_b.px = malloc(SQUARES_W * SQUARES_H);
  return g_b.px != NULL ? 0 : -1;
}

static int teardown(void **state)
{
  free(g_b.px);
  free(g_set.cells);
  g_set.cells = NULL;
  lv_deinit();
  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_squares_place, setup, teardown),
    cmocka_unit_test_setup_teardown(test_squares_inside, setup, teardown),
    cmocka_unit_test_setup_teardown(test_squares_picture, setup, teardown),
    cmocka_unit_test_setup_teardown(test_squares_marks, setup, teardown),
    cmocka_unit_test_setup_teardown(test_squares_label, setup, teardown),
  };

  return cmocka_run_group_tests_name("ui_squares", tests, NULL, NULL);
}

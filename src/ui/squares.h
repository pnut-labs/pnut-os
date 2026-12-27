/****************************************************************************
 * pnut-os/src/ui/squares.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_SQUARES_H
#define __PNUT_OS_UI_SQUARES_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <lvgl/lvgl.h>

#include <pnut/compiler.h>

#include "pictures.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A Board's area, over its line: the squares with their labels.  How much
 * ink a pixel has: none, the paper; all, the ink; the shade of a square on
 * a screen that has greys.
 */

#define SQUARES_W      240
#define SQUARES_H      224
#define SQUARES_SIDE   8          /* Rows, and columns, at most */
#define SQUARES_PAPER  0
#define SQUARES_INK    255
#define SQUARES_GREY   60

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A Board's squares in pixels, from the heap: SQUARES_W by SQUARES_H bytes
 * of ink, which LVGL draws as a mask in the ink's colour (squares.c says
 * why).  The board's place in it, a square's side; the marks' and the
 * labels' scale.
 */

struct squares_s
{
  FAR uint8_t *px;
  uint8_t rows;
  uint8_t columns;
  bool labelled;                  /* Its rows have labels at the left */
  bool grey;                      /* The shade a grey, not dots */
  int16_t side;
  int16_t x;
  int16_t y;
  uint8_t scale;
  uint8_t type;
};

/* What a square shows: its shade; a cell of a set (-1: none); the marks
 * (UiBoard.Mark, added up); a label in its corner (0: none), drawn in
 * Small; the cursor on it
 */

struct square_s
{
  bool shaded;
  bool cursor;
  uint8_t marks;
  int cell;
  FAR const struct pictures_s *set;
  uint32_t label;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The board's size and place for so many rows and columns, as large as the
 * area allows, and its frame, all else paper.  b->px is the caller's,
 * SQUARES_W * SQUARES_H bytes; b->grey as set.
 */

void squares_place(FAR struct squares_s *b, uint8_t rows, uint8_t columns,
                   bool labelled);

/* A square, by its number from 0, row by row, drawn as it is now: whether
 * any of its pixels changed.  A row's label at the board's left (0: none):
 * the same.
 */

bool squares_square(FAR struct squares_s *b, int i,
                    FAR const struct square_s *sq);
bool squares_label(FAR struct squares_s *b, int row, uint32_t label);

/* The square at a point of the area, or -1 */

int squares_at(FAR const struct squares_s *b, int32_t x, int32_t y);

/* A square's place in the area; a row's label's */

void squares_area(FAR const struct squares_s *b, int i, FAR lv_area_t *area);
void squares_label_area(FAR const struct squares_s *b, int row,
                        FAR lv_area_t *area);

#endif /* __PNUT_OS_UI_SQUARES_H */

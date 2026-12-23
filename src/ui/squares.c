/****************************************************************************
 * pnut-os/src/ui/squares.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A Board's squares in pixels (tpl_board.c): the shade, an app's picture,
 * the app's marks, a label, the cursor, each on whole pixels inside its own
 * square.  They are put together here, pixel by pixel, not drawn over each
 * other by LVGL: a mark is ink on paper but paper on a picture's ink, which
 * no layers give, and a square drawn the same again changes nothing, which
 * is what an Update asks to be told.
 *
 * What is kept is how much ink a pixel has.  LVGL draws it as a mask in
 * the ink's colour over the paper's, so that both are the theme's.
 *
 * The marks' measures are those of a square of 28 px, the first device's
 * for 8 by 8.  In a larger one they keep to its edges and its middle, 2 or
 * 3 times as big from 56 and 84 px on.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <string.h>

#include "pnut/ui.pb.h"

#include "squares.h"
#include "theme.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The square the marks are measured in, and the most they grow; the rows'
 * labels' column, whose last pixel is the board's frame, and how much of
 * their letters fits it
 */

#define SQUARE         28
#define SQUARE_SCALE   3
#define SQUARE_COLUMN  16
#define SQUARE_TYPE    2

/* The marks, by the pixels from the square's edges: the cursor's band; the
 * picked-up frame, its outer band and its inner line; the dashed one's
 * band, 3 on and 2 off; the triangles' and the brackets' legs, a bracket's
 * width; the box in the middle and its line
 */

#define SQUARE_CURSOR  3
#define SQUARE_OUTER   2
#define SQUARE_INNER   4
#define SQUARE_DASH    1
#define SQUARE_DASHES  2
#define SQUARE_ON      3
#define SQUARE_PERIOD  5
#define SQUARE_CORNER  9
#define SQUARE_BRACKET 8
#define SQUARE_BAR     2
#define SQUARE_BOX     10
#define SQUARE_LINE    2

/* A label's corner: its paper at least so wide, a pixel each side of the
 * letter; its baseline so far above the square's last pixel, so that a
 * letter's tail stays inside
 */

#define SQUARE_LABEL_W 7
#define SQUARE_LABEL_D 3
#define SQUARE_LABEL_U 8          /* A letter's height, for its paper */

/* A letter of Small, at most */

#define GLYPH_MAX      16

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A letter's pixels, from its pen and its baseline as LVGL has them */

struct glyph_s
{
  uint8_t bits[GLYPH_MAX * GLYPH_MAX];
  int16_t w;                      /* 0: no letter */
  int16_t h;
  int16_t left;                   /* From the pen */
  int16_t up;                     /* Its rows above the baseline */
  int16_t wide;                   /* The pen's step */
};

/* What a pixel holds so far, back to front */

struct pixel_s
{
  uint8_t ink;
  uint8_t picture;                /* Of the picture there, if any */
  bool mark;                      /* A mark's, or a label's */
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void glyph_get(FAR struct glyph_s *g, uint32_t cp)
{
  lv_font_glyph_dsc_t dsc;
  FAR lv_draw_buf_t *buf;
  int x;
  int y;

  memset(g, 0, sizeof(*g));
  if (cp == 0 || !lv_font_get_glyph_dsc(&g_ui_small, &dsc, cp, 0) ||
      dsc.box_w == 0 || dsc.box_h == 0 || dsc.box_w > GLYPH_MAX ||
      dsc.box_h > GLYPH_MAX)
    {
      return;
    }

  buf = lv_draw_buf_create(dsc.box_w, dsc.box_h, LV_COLOR_FORMAT_A8,
                           LV_STRIDE_AUTO);
  if (buf == NULL)
    {
      return;
    }

  if (lv_font_get_glyph_bitmap(&dsc, buf) != NULL)
    {
      g->w    = dsc.box_w;
      g->h    = dsc.box_h;
      g->left = dsc.ofs_x;
      g->up   = dsc.ofs_y + dsc.box_h;
      g->wide = dsc.adv_w;
      for (y = 0; y < g->h; y++)
        {
          for (x = 0; x < g->w; x++)
            {
              g->bits[y * GLYPH_MAX + x] =
                buf->data[y * buf->header.stride + x] >= 0x80;
            }
        }
    }

  lv_draw_buf_destroy(buf);
}

/* Whether a letter has ink so far from its pen and above its baseline */

static bool glyph_ink(FAR const struct glyph_s *g, int x, int up)
{
  x -= g->left;
  up = g->up - up;
  return x >= 0 && x < g->w && up >= 0 && up < g->h &&
         g->bits[up * GLYPH_MAX + x] != 0;
}

/* A pixel of the area set: changed says so, and is kept when it does not */

static void squares_put(FAR struct squares_s *b, int x, int y, uint8_t ink,
                        FAR bool *changed)
{
  FAR uint8_t *px;

  if (x >= 0 && x < SQUARES_W && y >= 0 && y < SQUARES_H)
    {
      px = &b->px[y * SQUARES_W + x];
      *changed = *changed || *px != ink;
      *px = ink;
    }
}

/* A mark's pixel over what is there: paper on a picture's ink, or it would
 * be lost; ink on all else
 */

static void pixel_mark(FAR struct pixel_s *p)
{
  p->ink  = p->picture == PICTURES_INK ? SQUARES_PAPER : SQUARES_INK;
  p->mark = true;
}

static void pixel_paper(FAR struct pixel_s *p)
{
  p->ink     = SQUARES_PAPER;
  p->mark    = false;
  p->picture = PICTURES_CLEAR;
}

/* Whether the dashed frame has ink there: along its outer edge, clockwise
 * from the top left corner, 3 on and 2 off.  x and y in the marks' pixels,
 * of which a side has n.
 */

static bool square_dash(int x, int y, int n)
{
  int side = n - 1 - 2 * SQUARE_DASH;     /* A side's steps */
  int last = n - 1 - SQUARE_DASH;
  int inner = SQUARE_DASH + SQUARE_DASHES - 1;
  int at;

  x = LV_CLAMP(SQUARE_DASH, x, last);
  y = LV_CLAMP(SQUARE_DASH, y, last);
  if (y <= inner && x < last)
    {
      at = x - SQUARE_DASH;
    }
  else if (x >= n - 1 - inner && y < last)
    {
      at = side + y - SQUARE_DASH;
    }
  else if (y >= n - 1 - inner)
    {
      at = 2 * side + last - x;
    }
  else
    {
      at = 3 * side + last - y;
    }

  return at % SQUARE_PERIOD < SQUARE_ON;
}

/* A pixel of a square, x and y from its corner */

static uint8_t square_pixel(FAR const struct squares_s *b,
                            FAR const struct square_s *sq,
                            FAR const struct glyph_s *g, int x, int y)
{
  struct pixel_s p;
  int side = b->side;
  int k = b->scale;
  int n = (side + k - 1) / k;     /* The marks' pixels, along a side */
  int left = x / k;
  int right = (side - 1 - x) / k;
  int top = y / k;
  int low = (side - 1 - y) / k;
  int depth = LV_MIN(LV_MIN(left, right), LV_MIN(top, low));
  int from;
  int times;
  int size;
  int u;
  int v;

  memset(&p, 0, sizeof(p));

  /* The shade: 2 dots in each 3 by 3 pixels, from the square's corner, so
   * that every shaded square is alike.  Of the screen's own pixels: they
   * do not grow.
   */

  if (sq->shaded)
    {
      p.ink = b->grey ? SQUARES_GREY :
              x % 3 == y % 3 && x % 3 < 2 ? SQUARES_INK : SQUARES_PAPER;
    }

  /* The two thin frames, on paper of their own: among the dots their lines
   * would be lost.  The picked-up one's inner line goes under the piece.
   */

  if ((sq->marks & PNUT_UI_BOARD_MARK_PICKED_UP) != 0 &&
      depth <= SQUARE_INNER)
    {
      p.ink  = depth == SQUARE_INNER ? SQUARES_INK : SQUARES_PAPER;
      p.mark = depth == SQUARE_INNER;
    }

  if ((sq->marks & PNUT_UI_BOARD_MARK_DASHED) != 0 &&
      depth <= SQUARE_DASH + SQUARE_DASHES)
    {
      pixel_paper(&p);
    }

  /* The picture in the middle, as many times as big as fits */

  if (sq->cell >= 0)
    {
      size  = sq->set->set.size;
      times = LV_CLAMP(1, side / size, SQUARE_SCALE);
      from  = (side - size * times) / 2;    /* Under 0: cut all round */
      if (x >= from && y >= from && x < from + size * times &&
          y < from + size * times)
        {
          p.picture = pictures_pixel(sq->set, sq->cell, (x - from) / times,
                                     (y - from) / times);
          if (p.picture != PICTURES_CLEAR)
            {
              p.ink  = p.picture == PICTURES_INK ? SQUARES_INK :
                                                   SQUARES_PAPER;
              p.mark = false;
            }
        }
    }

  /* The marks over it */

  if (((sq->marks & PNUT_UI_BOARD_MARK_PICKED_UP) != 0 &&
       depth < SQUARE_OUTER) ||
      ((sq->marks & PNUT_UI_BOARD_MARK_TRIANGLES) != 0 &&
       (left + top < SQUARE_CORNER || right + low < SQUARE_CORNER)))
    {
      pixel_mark(&p);
    }

  if ((sq->marks & PNUT_UI_BOARD_MARK_DASHED) != 0 &&
      depth >= SQUARE_DASH && depth < SQUARE_DASH + SQUARE_DASHES &&
      square_dash(x < side / 2 ? left : n - 1 - right,
                  y < side / 2 ? top : n - 1 - low, n))
    {
      pixel_mark(&p);
    }

  if ((sq->marks & PNUT_UI_BOARD_MARK_BOX) != 0)
    {
      from = (side - SQUARE_BOX * k) / 2;
      if (x >= from && y >= from && x < from + SQUARE_BOX * k &&
          y < from + SQUARE_BOX * k)
        {
          u = (x - from) / k;
          v = (y - from) / k;
          if (LV_MIN(LV_MIN(u, v), SQUARE_BOX - 1 - LV_MAX(u, v)) <
              SQUARE_LINE)
            {
              pixel_mark(&p);
            }
          else if (p.picture == PICTURES_CLEAR)
            {
              p.ink = SQUARES_PAPER;        /* No dots inside */
            }
        }
    }

  /* The label, on paper of its own, from the bottom right corner */

  if (g->w > 0)
    {
      u = (side - 1 - x) / b->type;
      v = (side - 1 - y) / b->type;
      size = LV_MAX(SQUARE_LABEL_W, g->w + 2);
      if (u < size && v < LV_MAX(SQUARE_LABEL_U, g->up) + SQUARE_LABEL_D)
        {
          pixel_paper(&p);
          if (glyph_ink(g, size - 2 - u, v - SQUARE_LABEL_D + 1))
            {
              pixel_mark(&p);
            }
        }
    }

  /* The brackets, over the triangles and the label too: in paper on
   * their ink
   */

  if ((sq->marks & PNUT_UI_BOARD_MARK_BRACKETS) != 0 &&
      ((LV_MIN(left, top) < SQUARE_BAR &&
        LV_MAX(left, top) < SQUARE_BRACKET) ||
       (LV_MIN(right, low) < SQUARE_BAR &&
        LV_MAX(right, low) < SQUARE_BRACKET)))
    {
      p.ink = p.ink == SQUARES_INK &&
              (p.mark || p.picture == PICTURES_INK) ? SQUARES_PAPER :
                                                      SQUARES_INK;
    }

  /* The cursor over all, solid; a pixel of paper inside it where the
   * picture's ink would touch it, or a dark picture as large as its square
   * would hide it
   */

  if (sq->cursor && depth < SQUARE_CURSOR)
    {
      p.ink = SQUARES_INK;
    }
  else if (sq->cursor && depth == SQUARE_CURSOR &&
           p.picture == PICTURES_INK)
    {
      p.ink = SQUARES_PAPER;
    }

  return p.ink;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void squares_place(FAR struct squares_s *b, uint8_t rows, uint8_t columns,
                   bool labelled)
{
  int column = labelled ? SQUARE_COLUMN : 1;    /* Its frame's alone */
  int room = SQUARES_W - column - (labelled ? 0 : 1);
  bool changed = false;
  int w;
  int h;
  int i;

  b->rows     = rows;
  b->columns  = columns;
  b->labelled = labelled;
  b->side     = LV_MIN(room / columns, SQUARES_H / rows);
  b->scale    = LV_CLAMP(1, b->side / SQUARE, SQUARE_SCALE);
  b->type     = LV_MIN(b->scale, SQUARE_TYPE);
  w = columns * b->side;
  h = rows * b->side;
  b->x = labelled ? (SQUARES_W - column - w) / 2 + column :
                    (SQUARES_W - w) / 2;
  b->y = (SQUARES_H - h) / 2;
  memset(b->px, SQUARES_PAPER, SQUARES_W * SQUARES_H);

  /* The frame, a pixel round the squares, where the area has one: 8 by 8
   * with labels, on its left alone; the header's and the line's rules are
   * above and below it, the screen's edge at its right
   */

  for (i = -1; i <= w; i++)
    {
      squares_put(b, b->x + i, b->y - 1, SQUARES_INK, &changed);
      squares_put(b, b->x + i, b->y + h, SQUARES_INK, &changed);
    }

  for (i = 0; i < h; i++)
    {
      squares_put(b, b->x - 1, b->y + i, SQUARES_INK, &changed);
      squares_put(b, b->x + w, b->y + i, SQUARES_INK, &changed);
    }
}

bool squares_square(FAR struct squares_s *b, int i,
                    FAR const struct square_s *sq)
{
  struct glyph_s g;
  bool changed = false;
  int left = b->x + i % b->columns * b->side;
  int top = b->y + i / b->columns * b->side;
  int x;
  int y;

  /* The label is left out where the cursor, the picked-up frame or the
   * triangles take its corner: half covered, c, d and g are alike
   */

  glyph_get(&g, sq->cursor ||
                (sq->marks & (PNUT_UI_BOARD_MARK_PICKED_UP |
                              PNUT_UI_BOARD_MARK_TRIANGLES)) != 0 ?
                0 : sq->label);
  for (y = 0; y < b->side; y++)
    {
      for (x = 0; x < b->side; x++)
        {
          squares_put(b, left + x, top + y, square_pixel(b, sq, &g, x, y),
                      &changed);
        }
    }

  return changed;
}

bool squares_label(FAR struct squares_s *b, int row, uint32_t label)
{
  struct glyph_s g;
  lv_area_t area;
  bool changed = false;
  int pen;
  int low;                        /* The letter's paper's last row, as in a
                                   * square */
  int x;
  int y;

  /* In the middle of its row and of the column, a capital or a figure 8
   * px high
   */

  glyph_get(&g, label);
  squares_label_area(b, row, &area);
  pen = area.x1 + (lv_area_get_width(&area) - (g.wide - 1) * b->type) / 2;
  low = area.y1 + (b->side + SQUARE_LABEL_U * b->type) / 2 +
        SQUARE_LABEL_D * b->type - 1;
  for (y = area.y1; y <= area.y2; y++)
    {
      for (x = area.x1; x <= area.x2; x++)
        {
          squares_put(b, x, y, g.w > 0 && x >= pen && y <= low &&
                               glyph_ink(&g, (x - pen) / b->type,
                                         (low - y) / b->type -
                                         SQUARE_LABEL_D + 1) ?
                               SQUARES_INK : SQUARES_PAPER, &changed);
        }
    }

  return changed;
}

int squares_at(FAR const struct squares_s *b, int32_t x, int32_t y)
{
  x -= b->x;
  y -= b->y;
  if (x < 0 || y < 0 || x >= b->columns * b->side || y >= b->rows * b->side)
    {
      return -1;
    }

  return y / b->side * b->columns + x / b->side;
}

void squares_area(FAR const struct squares_s *b, int i, FAR lv_area_t *area)
{
  area->x1 = b->x + i % b->columns * b->side;
  area->y1 = b->y + i / b->columns * b->side;
  area->x2 = area->x1 + b->side - 1;
  area->y2 = area->y1 + b->side - 1;
}

void squares_label_area(FAR const struct squares_s *b, int row,
                        FAR lv_area_t *area)
{
  area->x1 = b->x - SQUARE_COLUMN;
  area->x2 = b->x - 2;
  area->y1 = b->y + row * b->side;
  area->y2 = area->y1 + b->side - 1;
}

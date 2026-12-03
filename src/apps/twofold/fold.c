/****************************************************************************
 * pnut-os/src/apps/twofold/fold.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Twofold's game (fold.h): the board's moves, the new tiles, the undo,
 * the game saved as bytes.  No input or output of its own.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "fold.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A game saved: its mark and version, then the side, undo, a byte unused,
 * the moves, the best of each size, the board now and before (each its
 * score, then its squares)
 */

#define FOLD_MAGIC        "ptfd"
#define FOLD_VERSION      1
#define FOLD_AT_MOVES     8
#define FOLD_AT_BEST      12
#define FOLD_AT_NOW       (FOLD_AT_BEST + 4 * FOLD_SIZES)
#define FOLD_BOARD        (4 + FOLD_SQUARES)

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void fold_put32(FAR uint8_t *p, uint32_t v)
{
  p[0] = v & 0xff;
  p[1] = (v >> 8) & 0xff;
  p[2] = (v >> 16) & 0xff;
  p[3] = (v >> 24) & 0xff;
}

static uint32_t fold_get32(FAR const uint8_t *p)
{
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
         (uint32_t)p[3] << 24;
}

/* The square of a line's i-th place, a line being counted from the edge
 * the tiles slide to: for UP, column n from the top
 */

static int fold_at(uint8_t side, int way, int n, int i)
{
  switch (way)
    {
      case FOLD_UP:
        return i * side + n;

      case FOLD_DOWN:
        return (side - 1 - i) * side + n;

      case FOLD_LEFT:
        return n * side + i;

      default:
        return n * side + side - 1 - i;
    }
}

/* One line slid to its edge: the tiles packed, two of a level meeting
 * merged into one of the next (a tile merged once, the pair nearest the
 * edge first); the points scored, whether a square changed
 */

static uint32_t fold_line(FAR struct fold_board_s *b, uint8_t side,
                          int way, int n, FAR bool *moved)
{
  uint8_t out[FOLD_SIDE_MAX];
  uint32_t points = 0;
  bool merged = false;
  uint8_t level;
  int k = 0;
  int i;

  memset(out, 0, sizeof(out));
  for (i = 0; i < side; i++)
    {
      level = b->squares[fold_at(side, way, n, i)];
      if (level == 0)
        {
          continue;
        }

      if (k > 0 && out[k - 1] == level && !merged &&
          level < FOLD_LEVEL_MAX)
        {
          out[k - 1] = level + 1;
          points += level + 1;
          merged = true;
        }
      else
        {
          out[k++] = level;
          merged = false;
        }
    }

  for (i = 0; i < side; i++)
    {
      if (b->squares[fold_at(side, way, n, i)] != out[i])
        {
          b->squares[fold_at(side, way, n, i)] = out[i];
          *moved = true;
        }
    }

  return points;
}

static FAR uint32_t *fold_best_of(FAR struct fold_s *g)
{
  return &g->best[g->side - FOLD_SIDE_MIN];
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int fold_spawn(FAR struct fold_s *g, fold_random_t random, FAR void *arg)
{
  int squares = g->side * g->side;
  int empty = 0;
  int pick;
  int i;

  for (i = 0; i < squares; i++)
    {
      empty += g->now.squares[i] == 0;
    }

  if (empty == 0)
    {
      return -1;
    }

  pick = random(arg) % empty;
  for (i = 0; i < squares; i++)
    {
      if (g->now.squares[i] == 0 && pick-- == 0)
        {
          break;
        }
    }

  g->now.squares[i] = random(arg) % FOLD_TWO_IN == 0 ? 2 : 1;
  return i;
}

void fold_new(FAR struct fold_s *g, uint8_t side, fold_random_t random,
              FAR void *arg)
{
  if (side < FOLD_SIDE_MIN || side > FOLD_SIDE_MAX)
    {
      side = FOLD_SIDE_MIN;
    }

  g->side  = side;
  g->undo  = false;
  g->moves = 0;
  memset(&g->now, 0, sizeof(g->now));
  memset(&g->before, 0, sizeof(g->before));
  fold_spawn(g, random, arg);
  fold_spawn(g, random, arg);
}

int fold_move(FAR struct fold_s *g, int way, fold_random_t random,
              FAR void *arg)
{
  struct fold_board_s was = g->now;
  uint32_t points = 0;
  bool moved = false;
  int n;

  if (way < FOLD_UP || way > FOLD_RIGHT)
    {
      return FOLD_STILL;
    }

  for (n = 0; n < g->side; n++)
    {
      points += fold_line(&g->now, g->side, way, n, &moved);
    }

  if (!moved)
    {
      return FOLD_STILL;
    }

  g->before = was;
  g->undo   = true;
  g->moves++;
  g->now.score += points;
  if (g->now.score > *fold_best_of(g))
    {
      *fold_best_of(g) = g->now.score;
    }

  fold_spawn(g, random, arg);
  return (int)points;
}

bool fold_can_move(FAR const struct fold_s *g)
{
  FAR const uint8_t *sq = g->now.squares;
  int r;
  int c;

  for (r = 0; r < g->side; r++)
    {
      for (c = 0; c < g->side; c++)
        {
          if (sq[r * g->side + c] == 0 ||
              (c + 1 < g->side &&
               sq[r * g->side + c] == sq[r * g->side + c + 1]) ||
              (r + 1 < g->side &&
               sq[r * g->side + c] == sq[(r + 1) * g->side + c]))
            {
              return true;
            }
        }
    }

  return false;
}

bool fold_playing(FAR const struct fold_s *g)
{
  return g->moves > 0 && fold_can_move(g);
}

bool fold_undo(FAR struct fold_s *g)
{
  if (!g->undo)
    {
      return false;
    }

  g->now  = g->before;
  g->undo = false;
  if (g->moves > 0)
    {
      g->moves--;
    }

  return true;
}

uint32_t fold_best(FAR const struct fold_s *g)
{
  return g->best[g->side - FOLD_SIDE_MIN];
}

void fold_save(FAR const struct fold_s *g, FAR uint8_t *out)
{
  int i;

  memset(out, 0, FOLD_SAVED);
  memcpy(out, FOLD_MAGIC, 4);
  out[4] = FOLD_VERSION;
  out[5] = g->side;
  out[6] = g->undo ? 1 : 0;
  fold_put32(out + FOLD_AT_MOVES, g->moves);
  for (i = 0; i < FOLD_SIZES; i++)
    {
      fold_put32(out + FOLD_AT_BEST + 4 * i, g->best[i]);
    }

  fold_put32(out + FOLD_AT_NOW, g->now.score);
  memcpy(out + FOLD_AT_NOW + 4, g->now.squares, FOLD_SQUARES);
  fold_put32(out + FOLD_AT_NOW + FOLD_BOARD, g->before.score);
  memcpy(out + FOLD_AT_NOW + FOLD_BOARD + 4, g->before.squares,
         FOLD_SQUARES);
}

int fold_load(FAR struct fold_s *g, FAR const uint8_t *in, size_t len)
{
  struct fold_s was;
  int squares;
  int i;

  if (len < FOLD_SAVED || memcmp(in, FOLD_MAGIC, 4) != 0 ||
      in[4] != FOLD_VERSION || in[5] < FOLD_SIDE_MIN ||
      in[5] > FOLD_SIDE_MAX || in[6] > 1)
    {
      return -EINVAL;
    }

  memset(&was, 0, sizeof(was));
  was.side  = in[5];
  was.undo  = in[6] != 0;
  was.moves = fold_get32(in + FOLD_AT_MOVES);
  for (i = 0; i < FOLD_SIZES; i++)
    {
      was.best[i] = fold_get32(in + FOLD_AT_BEST + 4 * i);
    }

  was.now.score = fold_get32(in + FOLD_AT_NOW);
  memcpy(was.now.squares, in + FOLD_AT_NOW + 4, FOLD_SQUARES);
  was.before.score = fold_get32(in + FOLD_AT_NOW + FOLD_BOARD);
  memcpy(was.before.squares, in + FOLD_AT_NOW + FOLD_BOARD + 4,
         FOLD_SQUARES);

  /* Every tile a level, none past the board's squares */

  squares = was.side * was.side;
  for (i = 0; i < FOLD_SQUARES; i++)
    {
      if (was.now.squares[i] > FOLD_LEVEL_MAX ||
          was.before.squares[i] > FOLD_LEVEL_MAX ||
          (i >= squares &&
           (was.now.squares[i] != 0 || was.before.squares[i] != 0)))
        {
          return -EINVAL;
        }
    }

  *g = was;
  return 0;
}

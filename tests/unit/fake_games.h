/****************************************************************************
 * pnut-os/tests/unit/fake_games.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Two made-up apps' games for the Board's tests, draughts and reversi: as
 * little of their rules as the tests play, each taking the squares the
 * system UI tells of and giving its board.  In one a move is from a square
 * to another, and goes on while there is a piece to take; in the other a
 * piece is placed.  Both number the squares as UiBoard does, from 0 here.
 */

#ifndef __PNUT_OS_TESTS_UNIT_FAKE_GAMES_H
#define __PNUT_OS_TESTS_UNIT_FAKE_GAMES_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pnut/ui.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define GAME_NONE   (-1)

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct game_s
{
  bool reversi;                   /* Or draughts */
  char at[65];                    /* The pieces, "." none */
  char side;                      /* To play: 'w' or 'b', 'D' or 'L' */
  int picked;                     /* A square, or GAME_NONE */
  bool run;                       /* A piece took one and may take on */
  int from;                       /* The last move's */
  int to;
  int moves;
};

/****************************************************************************
 * Inline Functions
 ****************************************************************************/

static inline char game_at(FAR const struct game_s *g, int row, int column)
{
  return row >= 0 && row < 8 && column >= 0 && column < 8 ?
         g->at[row * 8 + column] : '#';
}

/* Draughts: whether the piece on a square may go to another; the square
 * between when it takes one, else GAME_NONE.  Men go one way, kings both.
 */

static inline bool game_goes(FAR const struct game_s *g, int from, int to,
                             FAR int *takes)
{
  int rows = to / 8 - from / 8;
  int columns = to % 8 - from % 8;
  char piece = g->at[from];
  char over;

  *takes = GAME_NONE;
  if (g->at[to] != '.' || (rows != columns && rows != -columns) ||
      (piece == 'w' && rows > 0) || (piece == 'b' && rows < 0))
    {
      return false;
    }

  if (rows == 1 || rows == -1)
    {
      return !g->run;
    }

  if (rows != 2 && rows != -2)
    {
      return false;
    }

  *takes = (from + to) / 2;
  over = g->at[*takes];
  return over != '.' && tolower(over) != g->side;
}

static inline bool game_takes_on(FAR const struct game_s *g, int from)
{
  int takes;
  int to;

  for (to = 0; to < 64; to++)
    {
      if (game_goes(g, from, to, &takes) && takes != GAME_NONE)
        {
          return true;
        }
    }

  return false;
}

/* Reversi: the stones a stone placed there turns, one way or all, turned if
 * asked; how many
 */

static inline int game_turns(FAR struct game_s *g, int square, bool turn)
{
  int total = 0;
  int row;
  int column;
  int n;
  int i;

  for (row = -1; g->at[square] == '.' && row <= 1; row++)
    {
      for (column = -1; column <= 1; column++)
        {
          for (n = 0; row != 0 || column != 0; n++)
            {
              char c = game_at(g, square / 8 + (n + 1) * row,
                               square % 8 + (n + 1) * column);

              if (c == '.' || c == '#')
                {
                  n = 0;
                  break;
                }

              if (c == g->side)
                {
                  break;
                }
            }

          total += n;
          for (i = 1; turn && i <= n; i++)
            {
              g->at[square + i * (8 * row + column)] = g->side;
            }
        }
    }

  return total;
}

static inline void game_start(FAR struct game_s *g, bool reversi)
{
  int i;

  memset(g, 0, sizeof(*g));
  g->reversi = reversi;
  g->picked  = GAME_NONE;
  g->from    = GAME_NONE;
  g->to      = GAME_NONE;
  g->side    = reversi ? 'D' : 'w';
  memset(g->at, '.', 64);
  if (reversi)
    {
      g->at[27] = g->at[36] = 'L';
      g->at[28] = g->at[35] = 'D';
      return;
    }

  for (i = 0; i < 64; i++)
    {
      if ((i / 8 + i % 8) % 2 == 1 && (i < 24 || i >= 40))
        {
          g->at[i] = i < 24 ? 'b' : 'w';
        }
    }
}

/* What the owner did, a SQUARE_CHOSEN or a PIECE_MOVED: whether anything
 * came of it
 */

static inline bool game_take(FAR struct game_s *g,
                             FAR const pnut_ui_input_t *in)
{
  int square = in->square - 1;
  int from = in->from - 1;
  int takes;

  if (g->reversi)
    {
      if (in->action != PNUT_UI_INPUT_ACTION_SQUARE_CHOSEN ||
          game_turns(g, square, false) == 0)
        {
          return false;
        }

      game_turns(g, square, true);
      g->at[square] = g->side;
      g->side = g->side == 'D' ? 'L' : 'D';
      g->to = square;
      g->moves++;
      return true;
    }

  if (in->action == PNUT_UI_INPUT_ACTION_SQUARE_CHOSEN || from < 0 ||
      tolower(g->at[square]) == g->side)
    {
      if (g->run || tolower(g->at[square]) != g->side)
        {
          return false;           /* Not a piece of the side's */
        }

      g->picked = g->picked == square ? GAME_NONE : square;
      return true;
    }

  if (tolower(g->at[from]) != g->side || (g->run && from != g->picked) ||
      !game_goes(g, from, square, &takes))
    {
      return false;
    }

  g->at[square] = square < 8 || square >= 56 ? toupper(g->at[from]) :
                                               g->at[from];
  g->at[from] = '.';
  g->from   = from;
  g->to     = square;
  g->picked = GAME_NONE;
  if (takes != GAME_NONE)
    {
      g->at[takes] = '.';
      g->run = true;
      if (game_takes_on(g, square))
        {
          g->picked = square;
          return true;
        }
    }

  g->run  = false;
  g->side = g->side == 'w' ? 'b' : 'w';
  g->moves++;
  return true;
}

/* The game's board, as its app sends it; answers the serial it names */

static inline void game_board(FAR struct game_s *g, FAR pnut_ui_board_t *b,
                              uint32_t answers)
{
  int takes = GAME_NONE;
  int i;

  memset(b, 0, sizeof(*b));
  b->rows    = 8;
  b->columns = 8;
  b->answers = answers;
  b->shade   = PNUT_UI_BOARD_SHADE_SHADED;
  strcpy(b->pictures, g->reversi ? "stones" : "men");
  strcpy(b->squares, g->at);
  strcpy(b->row_labels, g->reversi ? "12345678" : "87654321");
  strcpy(b->column_labels, "abcdefgh");
  b->marks.size = 64;
  for (i = 0; i < 64; i++)
    {
      if (g->reversi ? game_turns(g, i, false) > 0 :
          g->picked != GAME_NONE && game_goes(g, g->picked, i, &takes))
        {
          b->marks.bytes[i] |= PNUT_UI_BOARD_MARK_BOX;
          if (!g->reversi && takes != GAME_NONE)
            {
              b->marks.bytes[takes] |= PNUT_UI_BOARD_MARK_TRIANGLES;
            }
        }

      if (i == g->picked)
        {
          b->marks.bytes[i] |= PNUT_UI_BOARD_MARK_PICKED_UP;
        }

      if (i == g->from || i == g->to)
        {
          b->marks.bytes[i] |= PNUT_UI_BOARD_MARK_BRACKETS;
        }
    }

  b->has_line = true;
  snprintf(b->line.left, sizeof(b->line.left), "%d moves", g->moves);
  strcpy(b->line.right, g->side == 'w' || g->side == 'D' ? "your move" :
                                                          "their move");
  b->line.inverted = g->side == 'b' || g->side == 'L';
  strcpy(b->right, g->picked != GAME_NONE ? "Cancel" : "");
}

#endif /* __PNUT_OS_TESTS_UNIT_FAKE_GAMES_H */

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
 *
 * Both take moves typed, in a notation made up for them: a square's letter
 * and number, "f5"; in draughts, where two pieces could go there, the
 * letter of the one that does before it or after it, "cd4", "d4c", or its
 * whole square, "c3-d4".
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
  bool notation;                  /* Moves may be typed, */
  char typed[17];                 /* ... what is so far, */
  FAR const char *said;           /* ... and what is said of it, or NULL */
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

/* The moves a text could be: how many; the last one's squares, from is
 * GAME_NONE in reversi; all the squares a piece could come from, a bit each
 */

static inline int game_read(FAR struct game_s *g, FAR const char *text,
                            FAR int *from, FAR int *to, FAR uint64_t *froms)
{
  char at[2][2];                  /* Two squares' letters and numbers */
  int count = 0;
  int last;
  int takes;
  int n = 0;
  int i;

  *from  = GAME_NONE;
  *froms = 0;
  memset(at, 0, sizeof(at));
  for (; *text != '\0'; text++)
    {
      if (*text >= 'a' && *text <= 'h' && n < 2)
        {
          at[n++][0] = *text;
        }
      else if (isdigit((unsigned char)*text) && n > 0 && at[n - 1][1] == 0)
        {
          at[n - 1][1] = *text;
        }
      else if (*text != '-')
        {
          return 0;
        }
    }

  last = n > 0 && at[n - 1][1] == 0 ? 0 : n - 1;
  if (n == 0 || at[last][1] == 0)
    {
      return 0;                   /* No square yet */
    }

  *to = at[last][0] - 'a' +
        8 * (g->reversi ? at[last][1] - '1' : '8' - at[last][1]);
  if (g->reversi)
    {
      return n == 1 && game_turns(g, *to, false) > 0;
    }

  for (i = 0; i < 64; i++)
    {
      if (tolower(g->at[i]) == g->side &&
          (n == 1 || (i % 8 == at[1 - last][0] - 'a' &&
                      (at[1 - last][1] == 0 ||
                       i / 8 == '8' - at[1 - last][1]))) &&
          game_goes(g, i, *to, &takes))
        {
          *from   = i;
          *froms |= (uint64_t)1 << i;
          count++;
        }
    }

  return count;
}

/* What the owner typed, so far or submitted: whether it was played */

static inline bool game_text(FAR struct game_s *g,
                             FAR const pnut_ui_text_t *in)
{
  pnut_ui_input_t move;
  uint64_t froms;
  int from;
  int to;
  int n;

  snprintf(g->typed, sizeof(g->typed), "%s", in->text);
  g->said = NULL;
  if (!in->submitted)
    {
      return false;
    }

  n = game_read(g, in->text, &from, &to, &froms);
  if (n != 1)
    {
      g->said = n > 1 ? "Which of them?" : "No such move";
      return false;
    }

  memset(&move, 0, sizeof(move));
  move.action = g->reversi ? PNUT_UI_INPUT_ACTION_SQUARE_CHOSEN :
                             PNUT_UI_INPUT_ACTION_PIECE_MOVED;
  move.from   = from + 1;
  move.square = to + 1;
  g->typed[0] = '\0';
  return game_take(g, &move);
}

/* What the text typed so far means, on the board: the squares a piece could
 * come from, dashed, and the one it goes to; and in the line
 */

static inline void game_meant(FAR struct game_s *g, FAR pnut_ui_board_t *b)
{
  uint64_t froms;
  char files[2] = "";
  int from;
  int to;
  int n;
  int i;

  n = game_read(g, g->typed, &from, &to, &froms);
  if (n > 0)
    {
      b->marks.bytes[to] |= PNUT_UI_BOARD_MARK_BOX;
    }

  for (i = 63; i >= 0; i--)
    {
      if ((froms >> i & 1) != 0)
        {
          b->marks.bytes[i] |= PNUT_UI_BOARD_MARK_DASHED;
          files[1] = files[0];
          files[0] = 'a' + i % 8;
        }
    }

  b->line.left[0] = '\0';
  if (g->said != NULL)
    {
      strcpy(b->line.left, g->said);
    }
  else if (n == 2)
    {
      snprintf(b->line.left, sizeof(b->line.left),
               "%c%d or %c%d? Type %c or %c", files[0], 8 - from / 8,
               files[1], 8 - from / 8, files[0], files[1]);
    }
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
  if (g->notation)
    {
      strcpy(b->accept, g->reversi ? "abcdefgh12345678" :
                                     "abcdefgh12345678-");
      if (g->typed[0] != '\0')
        {
          game_meant(g, b);
        }
    }
}

#endif /* __PNUT_OS_TESTS_UNIT_FAKE_GAMES_H */

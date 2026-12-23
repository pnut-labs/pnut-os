/****************************************************************************
 * pnut-os/tests/unit/chess_ref.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_TESTS_UNIT_CHESS_REF_H
#define __PNUT_OS_TESTS_UNIT_CHESS_REF_H

/* A second chess move generator, the tests' own, to check Chess's
 * (src/apps/chess) against: written another way on purpose, slow and
 * plain.  An 8 by 8 board of signed pieces, every square tried as a
 * target of every piece by its geometry, a move made on a copy, and kept
 * when no piece of the other side then reaches the king.  Nothing of it
 * is shared with chess.c but the numbering of squares and pieces' types.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdint.h>

#include "chess.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define REF_MOVES_MAX     256

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A position: sq[n] for square n (a1 0, h8 63), a type, negative for
 * Black's; the side to move (1 White, -1 Black); castling as chess.h's
 * bits; the square a pawn just passed, or -1
 */

struct ref_s
{
  int8_t sq[64];
  int side;
  int castle;
  int ep;
};

/* A move: from, to, the promotion's type or 0 */

struct ref_move_s
{
  uint8_t from;
  uint8_t to;
  uint8_t promo;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* A position of chess.c's, as this generator holds it */

void ref_from(FAR struct ref_s *r, FAR const struct chess_pos_s *pos);

/* The legal moves into out (REF_MOVES_MAX): their number */

int ref_moves(FAR const struct ref_s *r, FAR struct ref_move_s *out);

/* A move made: the position after it */

void ref_play(FAR const struct ref_s *r, FAR const struct ref_move_s *m,
              FAR struct ref_s *out);

/* The leaves of the tree of legal moves depth plies deep */

uint64_t ref_perft(FAR const struct ref_s *r, int depth);

#endif /* __PNUT_OS_TESTS_UNIT_CHESS_REF_H */

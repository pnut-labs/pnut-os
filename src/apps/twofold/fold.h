/****************************************************************************
 * pnut-os/src/apps/twofold/fold.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_TWOFOLD_FOLD_H
#define __PNUT_OS_APPS_TWOFOLD_FOLD_H

/* Twofold's game, a slide-and-merge number puzzle of its own: a square
 * board of 4 or 5 a side, its tiles levels 1, 2, 3 and on.  A move slides
 * every tile one way as far as it goes; two tiles of a level that meet
 * become one of the next level, each tile merging once a move at most,
 * and a merge into level n scores n points.  After a move that moved a
 * tile, a new tile comes on an empty square: a 1, or one time in
 * FOLD_TWO_IN a 2.  One move can be undone.  There is no tile to reach:
 * the game goes on until no move is left.  The best score of each board
 * size is kept.  Pure: the random numbers are the caller's.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The boards' sides, their squares at most, a new tile's odds of being a
 * 2, the highest level a tile reaches (the board's squares + 1 at most)
 */

#define FOLD_SIDE_MIN     4
#define FOLD_SIDE_MAX     5
#define FOLD_SIZES        (FOLD_SIDE_MAX - FOLD_SIDE_MIN + 1)
#define FOLD_SQUARES      (FOLD_SIDE_MAX * FOLD_SIDE_MAX)
#define FOLD_TWO_IN       8
#define FOLD_LEVEL_MAX    (FOLD_SQUARES + 2)

/* A move that moved no tile */

#define FOLD_STILL        (-1)

/* A game saved (fold_save): its bytes */

#define FOLD_SAVED        78

/****************************************************************************
 * Public Types
 ****************************************************************************/

enum fold_way_e
{
  FOLD_UP = 0,
  FOLD_DOWN,
  FOLD_LEFT,
  FOLD_RIGHT
};

/* A random number, as many bits as it gives up to 32 */

typedef CODE uint32_t (*fold_random_t)(FAR void *arg);

/* A board: its squares row by row, side to a row, a tile's level or 0
 * for none; the score it was reached with
 */

struct fold_board_s
{
  uint8_t squares[FOLD_SQUARES];
  uint32_t score;
};

/* A game: its board's side, the board now and before the last move (to
 * undo, while undo is set); the moves made (less those undone), the best
 * score of each size, the smallest first
 */

struct fold_s
{
  uint8_t side;
  bool undo;
  struct fold_board_s now;
  struct fold_board_s before;
  uint32_t moves;
  uint32_t best[FOLD_SIZES];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* A new game on a board of side (FOLD_SIDE_MIN to FOLD_SIDE_MAX; another
 * is the smallest): empty but for two new tiles, the score 0, nothing to
 * undo; the best scores kept
 */

void fold_new(FAR struct fold_s *g, uint8_t side, fold_random_t random,
              FAR void *arg);

/* A move one way: the tiles slid and merged, the score and its size's
 * best raised, a new tile placed, the board before it kept to undo.  The
 * points the move scored, or FOLD_STILL when it moved no tile (then
 * nothing changes).
 */

int fold_move(FAR struct fold_s *g, int way, fold_random_t random,
              FAR void *arg);

/* Whether any move would move a tile: an empty square, or two of a level
 * side by side
 */

bool fold_can_move(FAR const struct fold_s *g);

/* Whether a game is under way: a move made, and one left */

bool fold_playing(FAR const struct fold_s *g);

/* The last move undone (its tile gone, its points taken off; a best it
 * reached kept): whether there was one
 */

bool fold_undo(FAR struct fold_s *g);

/* The best score of the board's size */

uint32_t fold_best(FAR const struct fold_s *g);

/* A new tile on an empty square: its square, or -1 for none empty */

int fold_spawn(FAR struct fold_s *g, fold_random_t random, FAR void *arg);

/* A game into FOLD_SAVED bytes, little-endian; out of them: 0, or
 * -EINVAL for bytes that are not a game (g left as it was)
 */

void fold_save(FAR const struct fold_s *g, FAR uint8_t *out);
int fold_load(FAR struct fold_s *g, FAR const uint8_t *in, size_t len);

#endif /* __PNUT_OS_APPS_TWOFOLD_FOLD_H */

/****************************************************************************
 * pnut-os/src/apps/chess/chessengine.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_CHESS_CHESSENGINE_H
#define __PNUT_OS_APPS_CHESS_CHESSENGINE_H

/* Chess's engine, all of it its own: an evaluation of its own numbers
 * and an alpha-beta search, deepened one half-move at a time, with
 * quiescence on captures and promotions, a transposition table, check
 * extension and the draws of the rules.  Levels 1 to 8 are the design
 * note's table (chess_level()).
 *
 * chess_think() is a plain function for the app's background job: it
 * takes a copy of what it needs (chess_think_s), allocates nothing,
 * logs nothing, takes no lock, and returns when its level is done, its
 * time is up, or the caller's cancel flag is set, which it reads at
 * every position it looks at.  Cancelled, it still returns a legal move:
 * the best of the last half-move it searched to the end, or of the moves
 * looked at if it was stopped before the first ended.
 *
 * Levels 1 to 5 choose at random among the moves within their margin.
 * Levels 6 to 8 play the best move found, but in a game's opening vary
 * it, so that two games do not open alike (chess_think_s.vary).
 *
 * The phone's turn, for the app:
 *
 *   1. chess_think_game(t, g) copies the game into the think, with
 *      claims and vary set; the app fills level, seed (a new one each
 *      turn, at random), clock and cancel;
 *   2. chess_think(e, t, r), on the job;
 *   3. chess_think_play(g, r), back on the loop, unless the think was
 *      cancelled: it claims a draw or plays the move.  The app never
 *      calls chess_game_claim() for the phone.
 *
 * A hint for the owner is steps 1 and 2 on the owner's turn, with vary
 * set back to 0: r->best is then the best move found, not one a little
 * below it.  claims stays set, as the owner may claim too.
 *
 * A draw may be claimed when a position stands a third time or 50 moves
 * have gone by, but nobody need do so (the rules, chessgame.h).  The
 * phone does only when it is losing, by the same number as it accepts a
 * draw offered (CHESS_DRAW_ACCEPT).  A little worse, it plays on: the
 * owner may claim, and a position's fifth time ends the game by itself.
 * In the search:
 *
 * - Later in the lines searched, a position that stood before is a draw,
 *   at every level: whichever side it suits makes it come again and
 *   claims.  So is, at levels 6 to 8, one where 50 moves are reached.
 * - A claim the phone may make at this turn, now or with its move, is
 *   not counted: best_score says how it stands if it does not claim,
 *   which is what chess_think_play() asks.
 * - Past 50 moves the game goes on because nobody claimed: every level
 *   plays on for the position's own sake.
 *
 * The phone never resigns.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "chess.h"
#include "chessgame.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CHESS_LEVEL_MIN   1
#define CHESS_LEVEL_MAX   8

/* Scores are centipawns, for the side to move.  A mate in n half-moves
 * scores CHESS_MATE - n for the side that mates and n - CHESS_MATE for
 * the side mated; any score beyond CHESS_MATE_MIN is a mate.
 */

#define CHESS_MATE        30000
#define CHESS_MATE_MIN    (CHESS_MATE - 256)

/* Half-moves a search goes from its position at most, quiescence and
 * check extensions included: the depth of its recursion
 */

#define CHESS_PLY_MAX     64

/* Keys of the positions before the one searched a think keeps at most:
 * 150 half-moves without a capture or a pawn's move end a game drawn
 * (75 moves), so no repetition reaches further back
 */

#define CHESS_HISTORY_MAX 152

/* The phone takes a draw, one offered or one it may claim, when its own
 * search scores the position at this or below, for itself: a pawn and a
 * half down, clearly worse.  Never otherwise, but for a claim where a
 * draw is all it can hold (chess_think_play()); it never resigns.
 */

#define CHESS_DRAW_ACCEPT (-150)

/* The opening varied (chess_think_s.vary): for how many of each side's
 * first moves in a game from the start position, and by how much
 */

#define CHESS_VARY_MOVES  8
#define CHESS_VARY        15

/* The least a transposition table takes when memory is short
 * (chess_engine_new() halves down to it); the size the app asks for is
 * PNUT_APP_CHESS_TABLE_KB
 */

#define CHESS_TABLE_MIN   (32 * 1024)

/* The positions chessbench measures (chess_bench()) */

#define CHESS_BENCH_COUNT 6

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A clock in milliseconds, from any start, never going back: the
 * monotonic clock on the phone, a fake in the tests
 */

typedef CODE uint32_t (*chess_clock_t)(FAR void *arg);

/* A level (the design note's table): how deep it searches (0: by time
 * alone), the margin of its mistakes on purpose (0: none), its longest
 * think
 */

struct chess_level_s
{
  uint8_t depth;                /* Half-moves, then captures */
  uint16_t margin;              /* Centipawns: a move is chosen at
                                 * random among those this close to the
                                 * best */
  uint32_t ms;                  /* The longest think */
};

/* What a think is asked: a copy, the job's own while it runs */

struct chess_think_s
{
  struct chess_pos_s pos;       /* The position, the phone to move */

  /* The keys of the positions before it (chess_game_s.hashes), the
   * last last, back to the last capture or pawn move at most
   */

  uint64_t history[CHESS_HISTORY_MAX];
  uint16_t nhistory;
  uint8_t level;                /* CHESS_LEVEL_MIN to _MAX */
  uint8_t depth;                /* 0: the level's; else this depth,
                                 * the level's time ignored */
  uint32_t seed;                /* The random choices', the mistakes'
                                 * and the opening's: the same seed, the
                                 * same choice, for the same search */
  uint32_t ms;                  /* 0: the level's longest think; else at
                                 * most this (the shorter of the two) */
  uint32_t nodes;               /* 0: no limit; else stop after about
                                 * so many positions (tests, bench) */
  uint16_t only;                /* CHESS_NOMOVE, or the one move to
                                 * search (its score, for a hint), with
                                 * no mistakes; one not legal here is
                                 * left out and every move searched */
  bool claims;                  /* The thinker may claim a draw by 50
                                 * moves, so it counts on one to come
                                 * where it stands worse: true for the
                                 * phone, whose turn chess_think_play()
                                 * plays.  The other side is always taken
                                 * to. */
  uint8_t vary;                 /* Centipawns the move played may fall
                                 * short of the best, at random by the
                                 * seed, at the levels with no margin of
                                 * their own (0: not at all): CHESS_VARY
                                 * in a game's opening.  A mate or a move
                                 * better by more is always played. */
  chess_clock_t clock;          /* NULL: no time limit; a level by time
                                 * alone then stops at 5 half-moves,
                                 * unless nodes bounds it */
  FAR void *clock_arg;
  FAR atomic_bool *cancel;      /* NULL, or set to stop at once: atomic,
                                 * as the loop sets it while the job
                                 * reads it (RFC 0023) */
};

/* What it found.  move is legal whenever the position has a legal move;
 * CHESS_NOMOVE only when it has none (mate or stalemate).
 */

struct chess_result_s
{
  uint16_t move;                /* The move to play */
  int16_t score;                /* Its score, for the side to move */
  uint16_t best;                /* The best move found, before any
                                 * mistake on purpose; move itself where
                                 * the opening is varied */
  int16_t best_score;           /* Its score: where the opening is varied,
                                 * up to vary below the best there is, so
                                 * a claim, or a draw accepted, is judged
                                 * by that much less */
  uint8_t depth;                /* The last half-move searched to the
                                 * end: 0 if none was (the move is then
                                 * the best of those looked at) */
  bool stopped;                 /* Cancelled, or out of time or nodes,
                                 * before the level's depth */
  uint16_t choices;             /* Moves within the level's margin */
  uint32_t nodes;               /* Positions looked at */
  uint32_t ms;                  /* By the clock, 0 without one */
};

/* An entry of the transposition table, public for the tests: the key's
 * top 16 bits, the best move found (only ever used to order the moves
 * generated, so any 16 bits are safe), the score (a mate's counted from
 * this position), the depth, the bound (bits 0 and 1: 1 at most, 2 at
 * least, 3 exact) and the think it was written in (bits 2 to 7).
 * Entries go by four in a bucket, the bucket the key's low bits.
 */

struct chess_entry_s
{
  uint16_t check;
  uint16_t move;
  int16_t score;
  uint8_t depth;
  uint8_t flags;                /* 0: empty */
};

/* The engine: its table and the search's own memory, about 45 KB and
 * the table.  Opaque; one think at a time.
 */

struct chess_engine_s;

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* An engine with a transposition table of at most table bytes (a power
 * of two of 32-byte buckets; less than one bucket: no table), allocated
 * once: the heap, which is PSRAM on the phone.  Short of memory, the
 * table is halved down to CHESS_TABLE_MIN, then left out.  NULL when the
 * engine itself cannot be allocated.
 */

FAR struct chess_engine_s *chess_engine_new(size_t table);
void chess_engine_free(FAR struct chess_engine_s *e);

/* A new game: the table, and the order of moves learnt, are emptied at
 * the next think's start, on the job, never on the loop (256 KB of PSRAM
 * takes time): it then thinks as a new engine would.  Called while no
 * think runs, as is every function here but chess_think() itself.
 */

void chess_engine_clear(FAR struct chess_engine_s *e);

/* The table and its size in bytes (0: none), for the tests */

size_t chess_engine_table(FAR struct chess_engine_s *e,
                          FAR void **table);

/* A level's limits (level clamped to 1 to 8) */

FAR const struct chess_level_s *chess_level(int level);

/* A think on a game's position: t's position and history from g, claims
 * set, vary set in the opening of a game from the start position, the
 * rest cleared (level 1, no clock), for the app to fill
 */

void chess_think_game(FAR struct chess_think_s *t,
                      FAR const struct chess_game_s *g);

/* The search: the move for t's position into r.  Runs until the level
 * is done, the time or nodes are up, or *t->cancel is set.
 */

void chess_think(FAR struct chess_engine_s *e,
                 FAR const struct chess_think_s *t,
                 FAR struct chess_result_s *r);

/* The phone's turn on g, from its think r on g as it stands: a draw
 * claimed if one may be and the phone is losing, now or with a move,
 * which is then played; else r's move played.  Losing is a best_score
 * that accepts a draw (chess_accepts_draw()), or 0, a draw being all it
 * can hold, with the board itself (chess_evaluate()) as much against it.
 * A think that ended no half-move (depth 0) cannot tell: its move is
 * played.  0, and g says what came of it (its plies, result and end);
 * -EINVAL when r's move is not legal in g, -EPERM once the game is over.
 * It takes about 600 bytes of the caller's stack, for a list of moves.
 */

int chess_think_play(FAR struct chess_game_s *g,
                     FAR const struct chess_result_s *r);

/* Whether the phone takes a draw, its search's score for the position
 * being score (chess_result_s.best_score, the phone to move, of a think
 * that ended a half-move at least): the app asks it of one offered,
 * chess_think_play() of one to claim
 */

bool chess_accepts_draw(int score);

/* chesseval.c: the position's static score for the side to move */

int chess_evaluate(FAR const struct chess_pos_s *pos);

/* chessbench's positions: the FEN of bench position i (0 to
 * CHESS_BENCH_COUNT - 1) and the depth it is searched to
 */

FAR const char *chess_bench(int i, FAR int *depth);

#endif /* __PNUT_OS_APPS_CHESS_CHESSENGINE_H */

/****************************************************************************
 * pnut-os/src/apps/chess/chessengine.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Chess's search (chessengine.h), all of it our own.
 *
 * - Deepened one half-move at a time from 1, each iteration's root moves
 *   ordered by the last one's scores.  Negamax alpha-beta with a
 *   principal variation: the first move of a node with the whole window,
 *   the rest with a null window, searched again if they beat it.
 * - Quiescence at the end: captures and queen promotions with the score
 *   standing as it is; every move when in check.
 * - A move that checks extends the search a half-move.
 * - Moves ordered: the table's move, captures by most valuable victim
 *   then least valuable attacker, two killers a half-move, then the
 *   history of quiet moves that cut off.
 * - The transposition table: buckets of four 8-byte entries, 16 bits of
 *   the key checked besides the index.  Its move is only ever used to
 *   order the moves generated here, so a wrong entry costs order or a
 *   score, never an illegal move.
 * - Draws: a position seen before (in the game or the search), as the
 *   side it suits makes it come again and claims; a dead position (the
 *   rules'); 150 half-moves without a capture or pawn move, or 100 when
 *   both sides claim.  A side that alone may claim takes 0 or better,
 *   and the search goes on, as it need not claim.  In a game past 100
 *   already nobody did, so its moves are searched as if nobody will; so
 *   are the levels with margins, always.
 * - A draw the thinker may claim at the root, or with the move it makes
 *   there, is not its score: a move that brings a position a third time,
 *   or the 100th half-move, is searched on, only the other side free to
 *   claim.  The score then says how the thinker stands if it does not
 *   claim, which is what chess_think_play() asks.
 * - Levels: by depth with mistakes on purpose at 1 to 5, by time at 6
 *   to 8.  Every root move of a level with a margin gets its exact score
 *   when it may be within the margin of the best, so the choice among
 *   them is made on true numbers.
 * - The opening at 6 to 8 is varied by a random bonus of a few
 *   centipawns on each root move, and the best sum played: no exact
 *   score is needed but that move's, so it takes no longer, where a
 *   margin of 15 centipawns takes a third more positions.
 *
 * Every array is in the engine (the heap: PSRAM on the phone), none in
 * the recursion's frames, and the recursion stops at CHESS_PLY_MAX.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "chessengine.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SQ88(s)           ((s) + ((s) & ~7))

#define INF               32000

/* Moves on the search's own stack: about 50 a half-move along the line
 * searched; a node generates only with CHESS_PSEUDO_MAX free, else
 * scores its position as it stands.  The tests make it smaller.
 */

#ifndef STACK
#  define STACK           6144
#endif

/* Positions between looks at the clock */

#define POLL              256

/* The deepest iteration of a level by time; the share of its time (%)
 * after which no iteration starts, as the next would rarely end in time
 */

#define DEPTH_TIMED       48
#define DEPTH_UNTIMED     5     /* The same level with no clock */
#define TIME_NEXT         40

/* Half-moves without a capture or pawn move, and times a position has
 * stood: a draw may be claimed, the game is drawn by itself
 */

#define CLAIM_HALFMOVES   100
#define AUTO_HALFMOVES    150
#define CLAIM_REPEATS     3
#define AUTO_REPEATS      5

/* What the draws say of a position (chess_draw()) */

#define DRAW_NONE         0
#define DRAW_NOW          1     /* It scores 0 */
#define DRAW_CLAIM        2     /* 0 at least for the side to move */

/* The table: entries a bucket, bounds */

#define BUCKET            4
#define BOUND_UPPER       1
#define BOUND_LOWER       2
#define BOUND_EXACT       3

/* Move order */

#define ORDER_TABLE       (1 << 30)
#define ORDER_TAKE        (1 << 24)
#define ORDER_KILLER      (1 << 22)
#define ORDER_UNDER       (-(1 << 22))  /* Promotions short of a queen */
#define HISTORY_MAX       16000

/* The random choices, when the seed is 0; a number to mix a seed's and a
 * move's bits with (a prime near 2^32 over the golden ratio)
 */

#define SEED_ZERO         0x6b43a9b5u
#define MIX               0x9e3779b1u

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct chess_engine_s
{
  /* The table, kept from think to think */

  FAR struct chess_entry_s *table;
  uint32_t mask;                /* Buckets - 1 */
  uint8_t gen;
  bool clear;

  /* A think's */

  FAR const struct chess_think_s *t;
  struct chess_pos_s pos;
  uint32_t nodes;
  uint32_t start;
  uint32_t hard;                /* Ms from start to stop at, 0 none */
  bool stop;
  bool claims;                  /* This iteration reckons with claims
                                 * by 50 moves */
  bool mine;                    /* The thinker's own among them */
  bool held;                    /* The thinker may claim at the root,
                                 * before it moves */
  int vary;                     /* A root move's bonus at most */
  int top;                      /* The stack's first free move */
  int nkeys;
  uint64_t keys[CHESS_HISTORY_MAX + CHESS_PLY_MAX];
  uint16_t killer[CHESS_PLY_MAX][2];
  int16_t history[16][64];      /* A piece's quiet move to a square */
  uint16_t move[STACK];
  int32_t order[STACK];

  /* The root's moves: this iteration's scores, and the last complete
   * iteration's, best first; exact: the score is exact, not a bound
   */

  int nroot;
  uint16_t root[CHESS_MOVES_MAX];
  int16_t score[CHESS_MOVES_MAX];
  bool exact[CHESS_MOVES_MAX];
  int nlast;
  uint16_t last[CHESS_MOVES_MAX];
  int16_t lastscore[CHESS_MOVES_MAX];
  bool lastexact[CHESS_MOVES_MAX];
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The design note's levels: depth, margin, longest think.  Levels 1 and 2
 * normally answer well before theirs; at 500 ms, one position of the bench
 * ran out of time on the phone before its first half-move was done, and
 * the move played was then hardly a choice.
 */

static const struct chess_level_s g_levels[CHESS_LEVEL_MAX] =
{
  {
    1, 300, 2000
  },
  {
    1, 150, 2000
  },
  {
    2, 80, 5000
  },
  {
    3, 40, 5000
  },
  {
    4, 15, 5000
  },
  {
    0, 0, 5000
  },
  {
    0, 0, 10000
  },
  {
    0, 0, 20000
  }
};

/* chessbench's positions: the start, then the Chess Programming Wiki's
 * perft positions 2 to 6 (published facts), at depths for about 260,000
 * positions in all: some 13 s on the phone at 20,000 a second, a guess
 */

static const char *const g_bench[CHESS_BENCH_COUNT] =
{
  CHESS_FEN_START,
  "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
  "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
  "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1",
  "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8",
  "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - "
  "0 10"
};

static const uint8_t g_bench_depth[CHESS_BENCH_COUNT] =
{
  6, 4, 6, 5, 5, 4
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static uint32_t chess_now(FAR struct chess_engine_s *e)
{
  return e->t->clock(e->t->clock_arg);
}

/* Whether the search must stop: cancelled, out of nodes, out of time.
 * Called at every position, the clock every POLL of them.
 */

static bool chess_stopping(FAR struct chess_engine_s *e)
{
  FAR const struct chess_think_s *t = e->t;

  if (e->stop)
    {
      return true;
    }

  /* The flag stands alone, nothing is handed over with it: relaxed */

  if ((t->cancel != NULL &&
       atomic_load_explicit(t->cancel, memory_order_relaxed)) ||
      (t->nodes != 0 && e->nodes >= t->nodes) ||
      (e->hard != 0 && (e->nodes & (POLL - 1)) == 0 &&
       chess_now(e) - e->start >= e->hard))
    {
      e->stop = true;
    }

  return e->stop;
}

/* Whether the side to move is mated, asked only past 100 half-moves: a
 * mate on the move that makes 50 or 75 moves stands
 */

static bool chess_mated(FAR struct chess_pos_s *pos)
{
  return chess_in_check(pos) && !chess_can_move(pos);
}

/* How many times the position has stood before, in the game or on the
 * line searched, since the last capture or pawn move: most at most
 */

static int chess_seen(FAR struct chess_engine_s *e, int most)
{
  int lo = e->nkeys - e->pos.halfmove;
  int n = 0;
  int i;

  for (i = e->nkeys - 4; i >= 0 && i >= lo && n < most; i -= 2)
    {
      n += e->keys[i] == e->pos.hash;
    }

  return n;
}

/* How the draws stand at a position ply half-moves from the root, by the
 * times it stood before.  After the root's own move:
 *
 *   4       drawn by itself, the fifth time
 *   2 or 3  the other side may claim: 0 at least for it.  The thinker
 *           may too, with its move: not counted, left to the caller
 *   1       a draw, as the side it suits makes it come again; but where
 *           the thinker may claim before it moves (held), as 2 or 3
 *
 * Any later, once or more is a draw.  50 moves come after these.
 */

static int chess_draw(FAR struct chess_engine_s *e, int ply)
{
  FAR struct chess_pos_s *pos = &e->pos;
  int seen;

  if (pos->halfmove >= AUTO_HALFMOVES)
    {
      return chess_mated(pos) ? DRAW_NONE : DRAW_NOW;
    }

  seen = chess_seen(e, ply > 1 ? 1 : AUTO_REPEATS - 1);
  if (seen > 0 && (ply > 1 || seen >= AUTO_REPEATS - 1 ||
                   (seen < CLAIM_REPEATS - 1 && !e->held)))
    {
      return DRAW_NOW;
    }

  if (pos->count[0] + pos->count[1] <= 6 && chess_dead(pos))
    {
      return DRAW_NOW;
    }

  if (seen > 0)
    {
      return DRAW_CLAIM;
    }

  /* 50 moves: with both sides claiming, whichever stands worse does */

  if (e->claims && pos->halfmove >= CLAIM_HALFMOVES && !chess_mated(pos))
    {
      return e->mine ? DRAW_NOW :
             (ply & 1) != 0 ? DRAW_CLAIM : DRAW_NONE;
    }

  return DRAW_NONE;
}

/* The table: the entry for key, or NULL */

static FAR struct chess_entry_s *chess_probe(FAR struct chess_engine_s *e,
                                          uint64_t key)
{
  FAR struct chess_entry_s *b;
  uint16_t check = (uint16_t)(key >> 48);
  int i;

  if (e->table == NULL)
    {
      return NULL;
    }

  b = &e->table[((uint32_t)key & e->mask) * BUCKET];
  for (i = 0; i < BUCKET; i++)
    {
      if (b[i].flags != 0 && b[i].check == check)
        {
          return &b[i];
        }
    }

  return NULL;
}

/* A score into the table and out: a mate counted from the position, not
 * from the root
 */

static int chess_to_table(int score, int ply)
{
  return score >= CHESS_MATE_MIN ? score + ply :
         score <= -CHESS_MATE_MIN ? score - ply : score;
}

static int chess_from_table(int score, int ply)
{
  return score >= CHESS_MATE_MIN ? score - ply :
         score <= -CHESS_MATE_MIN ? score + ply : score;
}

/* A result into the table: over the entry of the same key, an empty one,
 * or the shallowest and oldest of the bucket
 */

static void chess_store(FAR struct chess_engine_s *e, uint64_t key,
                        int score, int depth, int bound, uint16_t move,
                        int ply)
{
  FAR struct chess_entry_s *b;
  FAR struct chess_entry_s *to = NULL;
  uint16_t check = (uint16_t)(key >> 48);
  int worst = INF;
  int value;
  int i;

  if (e->table == NULL)
    {
      return;
    }

  b = &e->table[((uint32_t)key & e->mask) * BUCKET];
  for (i = 0; i < BUCKET; i++)
    {
      if (b[i].flags == 0 || b[i].check == check)
        {
          to = &b[i];
          break;
        }

      value = b[i].depth - 4 * ((e->gen - (b[i].flags >> 2)) & 63);
      if (value < worst)
        {
          worst = value;
          to = &b[i];
        }
    }

  if (move == CHESS_NOMOVE && to->flags != 0 && to->check == check)
    {
      move = to->move;
    }

  to->check = check;
  to->move = move;
  to->score = (int16_t)chess_to_table(score, ply);
  to->depth = (uint8_t)(depth > 255 ? 255 : depth);
  to->flags = (uint8_t)(bound | e->gen << 2);
}

/* The moves from base, n of them, given their order's scores */

static void chess_order(FAR struct chess_engine_s *e, int base, int n,
                        uint16_t first, int ply)
{
  FAR const uint8_t *b = e->pos.board;
  uint16_t m;
  int promo;
  int victim;
  int32_t s;
  int i;

  for (i = base; i < base + n; i++)
    {
      m = e->move[i];
      promo = chess_promotion(m);
      if (m == first)
        {
          s = ORDER_TABLE;
        }
      else if (promo != 0 && promo != CHESS_QUEEN)
        {
          s = ORDER_UNDER;
        }
      else if (promo != 0 || chess_captures(m))
        {
          victim = CHESS_KIND(m) == CHESS_ENPASSANT ? CHESS_PAWN :
                   CHESS_TYPE(b[SQ88(CHESS_TO(m))]);
          s = ORDER_TAKE + (victim + (promo != 0 ? CHESS_QUEEN : 0)) * 16 -
              CHESS_TYPE(b[SQ88(CHESS_FROM(m))]);
        }
      else if (m == e->killer[ply][0])
        {
          s = ORDER_KILLER + 1;
        }
      else if (m == e->killer[ply][1])
        {
          s = ORDER_KILLER;
        }
      else
        {
          s = e->history[b[SQ88(CHESS_FROM(m))] & 15][CHESS_TO(m)];
        }

      e->order[i] = s;
    }
}

/* The best ordered move left from i to end, swapped to i */

static uint16_t chess_pick(FAR struct chess_engine_s *e, int i, int end)
{
  int best = i;
  int32_t s;
  uint16_t m;
  int k;

  for (k = i + 1; k < end; k++)
    {
      if (e->order[k] > e->order[best])
        {
          best = k;
        }
    }

  m = e->move[best];
  s = e->order[best];
  e->move[best] = e->move[i];
  e->order[best] = e->order[i];
  e->move[i] = m;
  e->order[i] = s;
  return m;
}

/* A quiet move that cut off, remembered for the half-move and the piece */

static void chess_cutoff(FAR struct chess_engine_s *e, uint16_t m,
                         int depth, int ply)
{
  FAR int16_t *h;
  int i;
  int k;

  if (chess_captures(m) || chess_promotion(m) != 0)
    {
      return;
    }

  if (e->killer[ply][0] != m)
    {
      e->killer[ply][1] = e->killer[ply][0];
      e->killer[ply][0] = m;
    }

  h = &e->history[e->pos.board[SQ88(CHESS_FROM(m))] & 15][CHESS_TO(m)];
  *h += depth * depth;
  if (*h > HISTORY_MAX)
    {
      for (i = 0; i < 16; i++)
        {
          for (k = 0; k < 64; k++)
            {
              e->history[i][k] /= 2;
            }
        }
    }
}

/* Captures and queen promotions until the position is quiet; every move
 * when in check.  The caller has counted the position.
 */

static int chess_quiesce(FAR struct chess_engine_s *e, int alpha,
                         int beta, int ply)
{
  FAR struct chess_pos_s *pos = &e->pos;
  struct chess_undo_s undo;
  bool check;
  uint16_t m;
  int legal = 0;
  int score;
  int best;
  int base;
  int n;
  int i;

  if (chess_stopping(e))
    {
      return 0;
    }

  if (ply >= CHESS_PLY_MAX - 1 || e->top + CHESS_PSEUDO_MAX > STACK)
    {
      return chess_evaluate(pos);
    }

  check = chess_in_check(pos);
  if (check)
    {
      best = ply - CHESS_MATE;
    }
  else
    {
      best = chess_evaluate(pos);
      if (best >= beta)
        {
          return best;
        }

      if (best > alpha)
        {
          alpha = best;
        }
    }

  base = e->top;
  n = chess_pseudo(pos, !check, &e->move[base]);
  e->top += n;
  chess_order(e, base, n, CHESS_NOMOVE, ply);
  for (i = 0; i < n; i++)
    {
      m = chess_pick(e, base + i, base + n);
      if (!check && chess_promotion(m) != 0 &&
          chess_promotion(m) != CHESS_QUEEN)
        {
          continue;
        }

      chess_make(pos, m, &undo);
      if (chess_exposed(pos))
        {
          chess_unmake(pos, &undo);
          continue;
        }

      legal++;
      e->nodes++;
      score = -chess_quiesce(e, -beta, -alpha, ply + 1);
      chess_unmake(pos, &undo);
      if (e->stop)
        {
          e->top = base;
          return 0;
        }

      if (score > best)
        {
          best = score;
          if (score > alpha)
            {
              alpha = score;
              if (alpha >= beta)
                {
                  break;
                }
            }
        }
    }

  e->top = base;
  return check && legal == 0 ? ply - CHESS_MATE : best;
}

/* The search proper: the position's score to depth half-moves, between
 * alpha and beta; pv: a node of the principal variation, whose window is
 * open
 */

static int chess_search(FAR struct chess_engine_s *e, int alpha, int beta,
                        int depth, int ply, bool pv)
{
  FAR struct chess_pos_s *pos = &e->pos;
  FAR struct chess_entry_s *hit;
  struct chess_undo_s undo;
  uint16_t first = CHESS_NOMOVE;
  uint16_t best_move = CHESS_NOMOVE;
  uint16_t m;
  bool check;
  bool counts;
  int draw;
  int legal = 0;
  int alpha0;
  int score;
  int best = -INF;
  int bound;
  int base;
  int n;
  int i;

  e->nodes++;
  if (chess_stopping(e))
    {
      return 0;
    }

  draw = chess_draw(e, ply);
  if (draw == DRAW_NOW)
    {
      return 0;
    }

  /* No mate found here can be sooner than one already in hand */

  if (alpha < ply - CHESS_MATE)
    {
      alpha = ply - CHESS_MATE;
    }

  if (beta > CHESS_MATE - ply - 1)
    {
      beta = CHESS_MATE - ply - 1;
    }

  if (draw == DRAW_CLAIM)
    {
      best = 0;
      if (alpha < 0)
        {
          alpha = 0;
        }
    }

  if (alpha >= beta)
    {
      return alpha;
    }

  check = chess_in_check(pos);
  if (check)
    {
      depth++;
    }

  if (depth <= 0)
    {
      score = chess_quiesce(e, alpha, beta, ply);
      return score > best ? score : best;
    }

  if (ply >= CHESS_PLY_MAX - 1 || e->top + CHESS_PSEUDO_MAX > STACK)
    {
      score = chess_evaluate(pos);
      return score > best ? score : best;
    }

  /* The table's keys know nothing of the half-moves counted, nor of the
   * times a position stood, so its scores are neither used nor written
   * where a claim is reckoned with or the count's draw may lie within
   * the depth: its move only
   */

  counts = draw == DRAW_CLAIM ||
           pos->halfmove + depth >=
           (e->claims ? CLAIM_HALFMOVES : AUTO_HALFMOVES);
  hit = chess_probe(e, pos->hash);
  if (hit != NULL)
    {
      first = hit->move;
      if (!pv && !counts && hit->depth >= depth)
        {
          score = chess_from_table(hit->score, ply);
          bound = hit->flags & 3;
          if (bound == BOUND_EXACT ||
              (bound == BOUND_LOWER && score >= beta) ||
              (bound == BOUND_UPPER && score <= alpha))
            {
              return score;
            }
        }
    }

  alpha0 = alpha;
  base = e->top;
  n = chess_pseudo(pos, false, &e->move[base]);
  e->top += n;
  chess_order(e, base, n, first, ply);
  for (i = 0; i < n; i++)
    {
      m = chess_pick(e, base + i, base + n);
      chess_make(pos, m, &undo);
      if (chess_exposed(pos))
        {
          chess_unmake(pos, &undo);
          continue;
        }

      legal++;
      e->keys[e->nkeys++] = undo.hash;
      if (legal == 1)
        {
          score = -chess_search(e, -beta, -alpha, depth - 1, ply + 1, pv);
        }
      else
        {
          score = -chess_search(e, -alpha - 1, -alpha, depth - 1, ply + 1,
                                false);
          if (score > alpha && score < beta)
            {
              score = -chess_search(e, -beta, -alpha, depth - 1, ply + 1,
                                    true);
            }
        }

      e->nkeys--;
      chess_unmake(pos, &undo);
      if (e->stop)
        {
          e->top = base;
          return 0;
        }

      if (score > best)
        {
          best = score;
          best_move = m;
          if (score > alpha)
            {
              alpha = score;
              if (alpha >= beta)
                {
                  chess_cutoff(e, m, depth, ply);
                  break;
                }
            }
        }
    }

  e->top = base;
  if (legal == 0)
    {
      return check ? ply - CHESS_MATE : 0;
    }

  if (!counts)
    {
      bound = best <= alpha0 ? BOUND_UPPER :
              best >= beta ? BOUND_LOWER : BOUND_EXACT;
      chess_store(e, pos->hash, best, depth, bound, best_move, ply);
    }

  return best;
}

/* What root move m, scored s, gets on top at random where the think
 * varies: 0 to vary centipawns, the same all through a think, for its
 * seed.  Nothing for a mate, given or taken: the nearest, or the
 * furthest, stays the best.
 */

static int chess_bonus(FAR struct chess_engine_s *e, uint16_t m, int s)
{
  uint32_t x = e->t->seed != 0 ? e->t->seed : SEED_ZERO;

  if (e->vary == 0 || s >= CHESS_MATE_MIN || s <= -CHESS_MATE_MIN)
    {
      return 0;
    }

  x = (x ^ x >> 16) * MIX + m;
  x = (x ^ x >> 15) * MIX;
  x = (x ^ x >> 16) * MIX;
  return (int)((x >> 16) % (e->vary + 1));
}

/* One iteration at the root, to depth: true when it ended.  With a
 * margin, a move gets its exact score whenever it may be within margin
 * of the best so far; else (a bound only) it is known to be further.
 * A think that varies compares the moves by their scores with their
 * bonus: the same searches as without, only their windows moved.
 * r takes the best move found before a stop, where it is known to be
 * better than what r holds.
 */

static bool chess_root(FAR struct chess_engine_s *e, int depth,
                       int margin, FAR struct chess_result_s *r)
{
  FAR struct chess_pos_s *pos = &e->pos;
  struct chess_undo_s undo;
  int best = -INF;
  int at = -1;
  int lo = -INF;
  int s;
  int i;
  int k;

  for (i = 0; i < e->nroot; i++)
    {
      chess_make(pos, e->root[i], &undo);
      e->keys[e->nkeys++] = undo.hash;
      if (i == 0)
        {
          s = -chess_search(e, -INF, INF, depth - 1, 1, true);
        }
      else
        {
          lo = best - margin - (margin != 0) -
               chess_bonus(e, e->root[i], best);
          s = -chess_search(e, -lo - 1, -lo, depth - 1, 1, false);
          if (s > lo && !e->stop)
            {
              s = -chess_search(e, -INF, -lo, depth - 1, 1, true);
            }
        }

      e->nkeys--;
      chess_unmake(pos, &undo);
      if (e->stop)
        {
          /* A move proved better than the last iteration's best at this
           * depth is better: taken, where no margin wants every score.
           * Before any iteration has ended, the best of the moves
           * searched is all there is, whatever the margin.
           */

          if (at >= 0 && (e->nlast == 0 || (margin == 0 && at > 0)))
            {
              r->best = e->root[at];
              r->best_score = (int16_t)(best - chess_bonus(e, r->best,
                                                           best));
            }

          return false;
        }

      e->exact[i] = i == 0 || s > lo;
      s += chess_bonus(e, e->root[i], s);
      e->score[i] = (int16_t)s;
      if (s > best)
        {
          best = s;
          at = i;
        }
    }

  /* Best first for the next iteration, ties in the order searched: a
   * move with an exact score beat every bound before it.  The scores are
   * kept as the last complete iteration's.
   */

  for (i = 1; i < e->nroot; i++)
    {
      uint16_t m = e->root[i];
      int16_t v = e->score[i];
      bool x = e->exact[i];

      for (k = i; k > 0 && e->score[k - 1] < v; k--)
        {
          e->root[k] = e->root[k - 1];
          e->score[k] = e->score[k - 1];
          e->exact[k] = e->exact[k - 1];
        }

      e->root[k] = m;
      e->score[k] = v;
      e->exact[k] = x;
    }

  e->nlast = e->nroot;
  memcpy(e->last, e->root, e->nroot * sizeof(e->root[0]));
  memcpy(e->lastscore, e->score, e->nroot * sizeof(e->score[0]));
  memcpy(e->lastexact, e->exact, e->nroot * sizeof(e->exact[0]));
  r->best = e->root[0];
  r->best_score = (int16_t)(e->score[0] -
                            chess_bonus(e, r->best, e->score[0]));
  return true;
}

/* Whether root move i of the last complete iteration has an exact score
 * within margin of the best's
 */

static bool chess_within(FAR struct chess_engine_s *e, int i, int margin)
{
  return e->lastexact[i] && e->lastscore[i] >= e->lastscore[0] - margin;
}

/* The root's legal moves, in the table's and the captures' order: their
 * number, CHESS_MOVES_MAX at most, as chess_legal()'s
 */

static int chess_root_moves(FAR struct chess_engine_s *e, uint16_t only)
{
  FAR struct chess_pos_s *pos = &e->pos;
  FAR struct chess_entry_s *hit = chess_probe(e, pos->hash);
  struct chess_undo_s undo;
  uint16_t m;
  int n;
  int i;

  n = chess_pseudo(pos, false, e->move);
  chess_order(e, 0, n, hit != NULL ? hit->move : CHESS_NOMOVE, 0);
  e->nroot = 0;
  for (i = 0; i < n && e->nroot < CHESS_MOVES_MAX; i++)
    {
      m = chess_pick(e, i, n);
      chess_make(pos, m, &undo);
      if (!chess_exposed(pos) && (only == CHESS_NOMOVE || m == only))
        {
          e->root[e->nroot++] = m;
        }

      chess_unmake(pos, &undo);
    }

  return e->nroot;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR struct chess_engine_s *chess_engine_new(size_t table)
{
  FAR struct chess_engine_s *e;
  size_t buckets = 1;

  e = calloc(1, sizeof(*e));
  if (e == NULL)
    {
      return NULL;
    }

  if (table < BUCKET * sizeof(struct chess_entry_s))
    {
      return e;
    }

  while (buckets <= table / (2 * BUCKET * sizeof(struct chess_entry_s)))
    {
      buckets *= 2;
    }

  for (; ; )
    {
      e->table = calloc(buckets * BUCKET, sizeof(struct chess_entry_s));
      if (e->table != NULL)
        {
          e->mask = (uint32_t)(buckets - 1);
          break;
        }

      buckets /= 2;
      if (buckets * BUCKET * sizeof(struct chess_entry_s) < CHESS_TABLE_MIN)
        {
          break;
        }
    }

  return e;
}

void chess_engine_free(FAR struct chess_engine_s *e)
{
  if (e != NULL)
    {
      free(e->table);
      free(e);
    }
}

void chess_engine_clear(FAR struct chess_engine_s *e)
{
  e->clear = true;
}

size_t chess_engine_table(FAR struct chess_engine_s *e,
                          FAR void **table)
{
  *table = e->table;
  return e->table == NULL ? 0 :
         ((size_t)e->mask + 1) * BUCKET * sizeof(struct chess_entry_s);
}

FAR const struct chess_level_s *chess_level(int level)
{
  if (level < CHESS_LEVEL_MIN)
    {
      level = CHESS_LEVEL_MIN;
    }
  else if (level > CHESS_LEVEL_MAX)
    {
      level = CHESS_LEVEL_MAX;
    }

  return &g_levels[level - 1];
}

void chess_think_game(FAR struct chess_think_s *t,
                      FAR const struct chess_game_s *g)
{
  int n = g->plies;

  memset(t, 0, sizeof(*t));
  t->pos = g->pos;
  if (n > g->pos.halfmove)
    {
      n = g->pos.halfmove;
    }

  if (n > CHESS_HISTORY_MAX)
    {
      n = CHESS_HISTORY_MAX;
    }

  memcpy(t->history, &g->hashes[g->plies - n], n * sizeof(t->history[0]));
  t->nhistory = (uint16_t)n;
  t->level = CHESS_LEVEL_MIN;
  t->only = CHESS_NOMOVE;
  t->claims = true;
  if (!g->custom && g->plies < 2 * CHESS_VARY_MOVES)
    {
      t->vary = CHESS_VARY;
    }
}

void chess_think(FAR struct chess_engine_s *e,
                 FAR const struct chess_think_s *t,
                 FAR struct chess_result_s *r)
{
  FAR const struct chess_level_s *level = chess_level(t->level);
  bool timed = t->depth == 0 && level->depth == 0;
  bool only = t->only != CHESS_NOMOVE;
  int margin = only ? 0 : level->margin;
  int depth;
  int max;
  int n;
  int i;
  int k;
  uint32_t x;

  memset(r, 0, sizeof(*r));
  e->t = t;
  e->pos = t->pos;
  e->nodes = 0;
  e->stop = false;
  e->top = 0;
  e->nlast = 0;
  e->nkeys = t->nhistory < CHESS_HISTORY_MAX ? t->nhistory :
             CHESS_HISTORY_MAX;
  memcpy(e->keys, t->history, e->nkeys * sizeof(e->keys[0]));
  e->vary = margin == 0 && !only ? t->vary : 0;
  e->held = e->pos.halfmove >= CLAIM_HALFMOVES ||
            chess_seen(e, CLAIM_REPEATS - 1) == CLAIM_REPEATS - 1;
  e->start = t->clock != NULL ? chess_now(e) : 0;
  e->hard = t->depth != 0 ? 0 : level->ms;
  if (t->ms != 0 && (e->hard == 0 || t->ms < e->hard))
    {
      e->hard = t->ms;
    }

  if (t->clock == NULL)
    {
      e->hard = 0;
    }

  if (e->clear && e->table != NULL)
    {
      memset(e->table, 0, ((size_t)e->mask + 1) * BUCKET *
                          sizeof(struct chess_entry_s));
    }

  e->gen = (e->gen + 1) & 63;
  memset(e->killer, 0, sizeof(e->killer));
  for (i = 0; i < 16; i++)
    {
      for (k = 0; k < 64; k++)
        {
          e->history[i][k] = e->clear ? 0 : e->history[i][k] / 4;
        }
    }

  e->clear = false;
  n = chess_root_moves(e, t->only);
  if (n == 0 && only)
    {
      only = false;
      n = chess_root_moves(e, CHESS_NOMOVE);
    }

  if (n == 0)
    {
      r->score = (int16_t)(chess_in_check(&e->pos) ? -CHESS_MATE : 0);
      r->best_score = r->score;
      return;
    }

  /* A legal move from the start, whatever stops the search */

  r->move = r->best = e->root[0];
  max = t->depth != 0 ? t->depth : level->depth;
  if (timed)
    {
      max = t->clock != NULL || t->nodes != 0 ? DEPTH_TIMED : DEPTH_UNTIMED;
    }

  if (max > CHESS_PLY_MAX - 2)
    {
      max = CHESS_PLY_MAX - 2;
    }

  if (n == 1 && !only && t->depth == 0)
    {
      max = 1;
    }

  for (depth = 1; depth <= max; depth++)
    {
      if (depth > 1 && timed && e->hard != 0 &&
          (uint64_t)(chess_now(e) - e->start) * 100 >=
          (uint64_t)e->hard * TIME_NEXT)
        {
          break;
        }

      /* The first iteration leaves the claims out: when every move is
       * then a draw claimed, the ones that lose nothing come first
       */

      e->claims = depth > 1 && margin == 0 &&
                  e->pos.halfmove < CLAIM_HALFMOVES;
      e->mine = t->claims && e->pos.halfmove < CLAIM_HALFMOVES - 1;
      if (!chess_root(e, depth, margin, r))
        {
          break;
        }

      r->depth = (uint8_t)depth;

      /* A mate found as near as it can be: deeper finds none nearer */

      if ((r->best_score >= CHESS_MATE_MIN &&
           CHESS_MATE - r->best_score <= depth) ||
          (r->best_score <= -CHESS_MATE_MIN &&
           CHESS_MATE + r->best_score <= depth))
        {
          break;
        }
    }

  r->stopped = e->stop;
  r->move = r->best;
  r->score = r->best_score;

  /* The mistake on purpose: any move of the last complete iteration
   * within the margin of its best, by the seed
   */

  if (margin != 0 && e->nlast > 0)
    {
      n = 0;
      for (i = 0; i < e->nlast; i++)
        {
          if (chess_within(e, i, margin))
            {
              n++;
            }
        }

      x = t->seed != 0 ? t->seed : SEED_ZERO;
      x ^= x << 13;
      x ^= x >> 17;
      x ^= x << 5;
      k = (int)(x % (uint32_t)n);
      for (i = 0; i < e->nlast; i++)
        {
          if (chess_within(e, i, margin) && k-- == 0)
            {
              r->move = e->last[i];
              r->score = e->lastscore[i];
              break;
            }
        }

      r->choices = (uint16_t)n;
    }

  r->nodes = e->nodes;
  r->ms = t->clock != NULL ? chess_now(e) - e->start : 0;
}

bool chess_accepts_draw(int score)
{
  return score <= CHESS_DRAW_ACCEPT;
}

int chess_think_play(FAR struct chess_game_s *g,
                     FAR const struct chess_result_s *r)
{
  struct chess_moves_s moves;
  int i;

  if (g->result == CHESS_ONGOING && !chess_is_legal(&g->pos, r->move))
    {
      return -EINVAL;
    }

  /* Losing, and a claim allowed: now, with the move to play, or with any
   * other (at the 100th half-move the move to play may be a pawn's).  A
   * think that ended no half-move cannot tell.
   */

  if (r->depth > 0 &&
      (chess_accepts_draw(r->best_score) ||
       (r->best_score == 0 && chess_accepts_draw(chess_evaluate(&g->pos)))))
    {
      if (chess_game_claim(g, CHESS_NOMOVE) == 0 ||
          chess_game_claim(g, r->move) == 0)
        {
          return 0;
        }

      chess_legal(&g->pos, &moves);
      for (i = 0; i < moves.n; i++)
        {
          if (chess_game_claim(g, moves.move[i]) == 0)
            {
              return 0;
            }
        }
    }

  return chess_game_play(g, r->move);
}

FAR const char *chess_bench(int i, FAR int *depth)
{
  if (i < 0 || i >= CHESS_BENCH_COUNT)
    {
      return NULL;
    }

  *depth = g_bench_depth[i];
  return g_bench[i];
}

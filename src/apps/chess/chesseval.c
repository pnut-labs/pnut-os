/****************************************************************************
 * pnut-os/src/apps/chess/chesseval.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Chess's evaluation (chessengine.h): what a position is worth to the
 * side to move, in centipawns, with no search.  The terms are the usual
 * ones of chess programs; their numbers are chosen here, taken from no
 * other program, a starting point for tuning by play:
 *
 * - material, worth a little more in the endgame for pawns and the heavy
 *   pieces, a little less for the minor ones;
 * - where each piece stands, from short formulas of its file and rank
 *   worked out by the compiler into const tables;
 * - mobility, lite: the share each piece reaches of the squares it
 *   could reach on an empty board, the first squares worth the most: a
 *   piece shut in is a fault, one free already gains little more;
 * - king safety, lite: the pawns in front of a king at home, files open
 *   beside it, and the pieces bearing on the squares around it;
 * - pawns: doubled, isolated, and passed by how far they have gone;
 * - the bishop pair, rooks on open files, the move itself;
 * - a bare king driven to the edge, and a lead with no pawns to win
 *   with, two knights alone among them, taken as drawish.
 *
 * Middlegame and endgame scores are blended by the pieces left (a queen
 * 4, a rook 2, a knight or bishop 1, 24 in all at the start).  Black's
 * terms are White's with the board turned, so a position and its mirror
 * with the colours swapped score the same.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdlib.h>

#include "chessengine.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SQ64(q)           (((q) + ((q) & 7)) >> 1)
#define OFF(q)            ((q) & 0x88)

#define PHASE_MAX         24

/* A file's or rank's distance from the board's edge (0 to 3), and a
 * square's from the corners (0 to 6, the centre the highest)
 */

#define EDGE(x)           ((x) < 4 ? (x) : 7 - (x))
#define CEN(f, r)         (EDGE(f) + EDGE(r))
#define DIAG(f, r)        ((f) == (r) || (f) + (r) == 7)
#define MID(f, r)         (EDGE(f) == 3 && ((r) == 3 || (r) == 4))
#define BESIDE(f, r)      (EDGE(f) == 2 && ((r) == 3 || (r) == 4))

/* Where each piece stands, for White (file f, rank r, 0 to 7; Black's
 * square is read turned)
 */

#define P_MG(f, r)        ((r) == 0 || (r) == 7 ? 0 : \
                           5 * ((r) - 1) + 13 * MID(f, r) + \
                           5 * BESIDE(f, r) - \
                           4 * (EDGE(f) == 3 && (r) == 1))
#define P_EG(f, r)        ((r) == 0 || (r) == 7 ? 0 : 10 * ((r) - 1))
#define N_MG(f, r)        (9 * CEN(f, r) - 30 - 6 * ((r) == 0))
#define N_EG(f, r)        (8 * CEN(f, r) - 25)
#define B_MG(f, r)        (4 * CEN(f, r) - 10 + 7 * DIAG(f, r) - \
                           5 * ((r) == 0))
#define B_EG(f, r)        (3 * CEN(f, r) - 9)
#define R_MG(f, r)        (14 * ((r) == 6) + 5 * (EDGE(f) == 3) - \
                           3 * (EDGE(f) == 0))
#define R_EG(f, r)        (8 * ((r) == 6))
#define Q_MG(f, r)        (2 * CEN(f, r) - 6)
#define Q_EG(f, r)        (5 * CEN(f, r) - 14)
#define K_HOME(f)         ((f) == 1 || (f) == 2 || (f) == 6 ? 24 : \
                           (f) == 0 || (f) == 7 ? 12 : (f) == 4 ? 0 : -6)
#define K_MG(f, r)        ((r) == 0 ? K_HOME(f) : -15 * (r) - 5)
#define K_EG(f, r)        (9 * CEN(f, r) - 30)
#define NONE(f, r)        0

#define ROW(F, r)         F(0, r), F(1, r), F(2, r), F(3, r), \
                          F(4, r), F(5, r), F(6, r), F(7, r)
#define TABLE(F)          { ROW(F, 0), ROW(F, 1), ROW(F, 2), ROW(F, 3), \
                            ROW(F, 4), ROW(F, 5), ROW(F, 6), ROW(F, 7) }

/* Mobility, for a piece that reaches n of the most squares it can, max:
 * from none for a piece shut in up to all for one with every square, on
 * a parabola flat at its end, so that half the squares are worth three
 * quarters of the way
 */

#define SHARE(n, max)     ((n) >= (max) ? 100 : \
                           100 * (n) * (2 * (max) - (n)) / ((max) * (max)))
#define MOB(n, max, none, all) \
                          ((none) + ((all) - (none)) * SHARE(n, max) / 100)
#define MOBILITY(max, none, all) \
                          { ROW4(max, none, all, 0), \
                            ROW4(max, none, all, 4), \
                            ROW4(max, none, all, 8), \
                            ROW4(max, none, all, 12), \
                            ROW4(max, none, all, 16), \
                            ROW4(max, none, all, 20), \
                            ROW4(max, none, all, 24) }
#define ROW4(max, none, all, n) \
                          MOB(n, max, none, all), \
                          MOB((n) + 1, max, none, all), \
                          MOB((n) + 2, max, none, all), \
                          MOB((n) + 3, max, none, all)

#define REACH_MAX         28    /* A queen's 27, and none */

#define KING_ZONE_MIN     2     /* Pieces bearing on a king's squares
                                 * before they count */

/* Pawns, bishops, rooks, the move */

#define DOUBLED_MG        12
#define DOUBLED_EG        18
#define ISOLATED_MG       10
#define ISOLATED_EG       14
#define PAIR_MG           26
#define PAIR_EG           40
#define OPEN_MG           18
#define OPEN_EG           8
#define HALF_MG           9
#define HALF_EG           4
#define TEMPO             9

/* King safety, middlegame: a pawn one or two squares in front of a king
 * at home, a file beside it with none of its pawns, each unit of attack
 * on the squares around it
 */

#define SHIELD_NEAR       10
#define SHIELD_FAR        5
#define KING_OPEN         14
#define KING_ATTACK       6

/* A lead with no pawns and less than this much more besides is drawish:
 * divided by DRAWISH
 */

#define DRAWISH_LEAD      400
#define DRAWISH           4

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* What the pawn pass works out for a side */

struct pawns_s
{
  uint8_t count[8];             /* Pawns on each file */
  int8_t lowest[8];             /* The rank of the one furthest back
                                 * (White's view), 8 for none */
  int8_t highest[8];            /* Furthest up, -1 for none */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const int16_t g_value_mg[7] =
{
  0, 92, 318, 334, 488, 962, 0
};

static const int16_t g_value_eg[7] =
{
  0, 118, 296, 318, 530, 1004, 0
};

static const uint8_t g_phase[7] =
{
  0, 0, 1, 1, 2, 4, 0
};

static const int16_t g_place_mg[7][64] =
{
  TABLE(NONE), TABLE(P_MG), TABLE(N_MG), TABLE(B_MG), TABLE(R_MG),
  TABLE(Q_MG), TABLE(K_MG)
};

static const int16_t g_place_eg[7][64] =
{
  TABLE(NONE), TABLE(P_EG), TABLE(N_EG), TABLE(B_EG), TABLE(R_EG),
  TABLE(Q_EG), TABLE(K_EG)
};

/* Mobility by type and squares reached, middlegame and endgame.  Shut in,
 * a minor piece loses about a third of a pawn; a rook loses more in the
 * endgame, where it lives by its lines, and a queen seldom is shut in.
 * Every square reached gives back less than that.
 */

static const int8_t g_mob_mg[7][REACH_MAX] =
{
  MOBILITY(1, 0, 0), MOBILITY(1, 0, 0), MOBILITY(8, -34, 11),
  MOBILITY(13, -31, 17), MOBILITY(14, -19, 13), MOBILITY(27, -15, 9),
  MOBILITY(1, 0, 0)
};

static const int8_t g_mob_eg[7][REACH_MAX] =
{
  MOBILITY(1, 0, 0), MOBILITY(1, 0, 0), MOBILITY(8, -38, 12),
  MOBILITY(13, -36, 18), MOBILITY(14, -45, 16), MOBILITY(27, -41, 19),
  MOBILITY(1, 0, 0)
};

/* A piece's weight bearing on a king's squares */

static const int8_t g_attack[7] =
{
  0, 0, 2, 2, 3, 5, 0
};

/* Passed pawns by the ranks gone (White's view: rank 1 to 6) */

static const int16_t g_passed_mg[8] =
{
  0, 3, 6, 12, 24, 42, 68, 0
};

static const int16_t g_passed_eg[8] =
{
  0, 8, 14, 26, 46, 78, 120, 0
};

static const int8_t g_knight[8] =
{
  33, 31, 18, 14, -14, -18, -31, -33
};

static const int8_t g_lines[8] =
{
  17, 15, -15, -17, 16, 1, -1, -16   /* Diagonals, then straight */
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A side's pawns by file */

static void chess_pawns(FAR const struct chess_pos_s *pos, int side,
                        FAR struct pawns_s *p)
{
  int i;
  int q;
  int f;
  int r;

  for (f = 0; f < 8; f++)
    {
      p->count[f] = 0;
      p->lowest[f] = 8;
      p->highest[f] = -1;
    }

  for (i = 1; i < pos->count[side]; i++)
    {
      q = pos->list[side][i];
      if (CHESS_TYPE(pos->board[q]) != CHESS_PAWN)
        {
          continue;
        }

      f = q & 7;
      r = q >> 4;
      p->count[f]++;
      if (r < p->lowest[f])
        {
          p->lowest[f] = r;
        }

      if (r > p->highest[f])
        {
          p->highest[f] = r;
        }
    }
}

/* Whether 0x88 square q is one of the nine around king k */

static bool chess_by_king(int q, int k)
{
  int df = (q & 7) - (k & 7);
  int dr = (q >> 4) - (k >> 4);

  return df >= -1 && df <= 1 && dr >= -1 && dr <= 1;
}

/* side's pawn structure, passed pawns and king shelter: into mg and eg,
 * for side
 */

static void chess_eval_pawns(FAR const struct chess_pos_s *pos, int side,
                             FAR const struct pawns_s *mine,
                             FAR const struct pawns_s *theirs,
                             FAR int *mg, FAR int *eg)
{
  int i;
  int q;
  int f;
  int r;
  int rel;
  int k;
  bool blocked;

  for (f = 0; f < 8; f++)
    {
      if (mine->count[f] > 1)
        {
          *mg -= DOUBLED_MG * (mine->count[f] - 1);
          *eg -= DOUBLED_EG * (mine->count[f] - 1);
        }

      if (mine->count[f] > 0 &&
          (f == 0 || mine->count[f - 1] == 0) &&
          (f == 7 || mine->count[f + 1] == 0))
        {
          *mg -= ISOLATED_MG * mine->count[f];
          *eg -= ISOLATED_EG * mine->count[f];
        }
    }

  /* Passed: no pawn of the other side ahead on its file or beside it */

  for (i = 1; i < pos->count[side]; i++)
    {
      q = pos->list[side][i];
      if (CHESS_TYPE(pos->board[q]) != CHESS_PAWN)
        {
          continue;
        }

      f = q & 7;
      r = q >> 4;
      blocked = false;
      for (k = f - 1; k <= f + 1; k++)
        {
          if (k < 0 || k > 7 || theirs->count[k] == 0)
            {
              continue;
            }

          if (side == CHESS_WHITE ? theirs->highest[k] > r :
                                    theirs->lowest[k] < r)
            {
              blocked = true;
            }
        }

      if (!blocked)
        {
          rel = side == CHESS_WHITE ? r : 7 - r;
          *mg += g_passed_mg[rel];
          *eg += g_passed_eg[rel];
        }
    }

  /* The king's shelter, while it stays on its first two ranks */

  k = pos->list[side][0];
  r = side == CHESS_WHITE ? k >> 4 : 7 - (k >> 4);
  if (r <= 1)
    {
      for (f = (k & 7) - 1; f <= (k & 7) + 1; f++)
        {
          if (f < 0 || f > 7)
            {
              continue;
            }

          if (mine->count[f] == 0)
            {
              *mg -= KING_OPEN;
              continue;
            }

          /* The pawn of the file nearest the king's front */

          rel = side == CHESS_WHITE ? mine->lowest[f] :
                                      7 - mine->highest[f];
          if (rel == r + 1)
            {
              *mg += SHIELD_NEAR;
            }
          else if (rel == r + 2)
            {
              *mg += SHIELD_FAR;
            }
        }
    }
}

/* side's pieces: where they stand, their mobility, their weight on the
 * other king's squares, rooks on open files, the bishop pair; material
 * into mat (middlegame values, for the drawish test)
 */

static void chess_eval_pieces(FAR const struct chess_pos_s *pos, int side,
                              FAR const struct pawns_s *mine,
                              FAR const struct pawns_s *theirs,
                              FAR int *mg, FAR int *eg, FAR int *phase,
                              FAR int *mat)
{
  FAR const uint8_t *b = pos->board;
  int them = pos->list[side ^ 1][0];
  int bishops = 0;
  int attackers = 0;
  int units = 0;
  int i;
  int d;
  int q;
  int t;
  int sq;
  int type;
  int reach;
  int near;

  for (i = 0; i < pos->count[side]; i++)
    {
      q = pos->list[side][i];
      type = CHESS_TYPE(b[q]);
      sq = SQ64(q);
      if (side == CHESS_BLACK)
        {
          sq ^= 56;
        }

      *mg += g_value_mg[type] + g_place_mg[type][sq];
      *eg += g_value_eg[type] + g_place_eg[type][sq];
      *phase += g_phase[type];
      if (type != CHESS_PAWN && type != CHESS_KING)
        {
          *mat += g_value_mg[type];
        }

      if (type == CHESS_PAWN || type == CHESS_KING)
        {
          continue;
        }

      /* The squares it reaches, not its own side's */

      reach = 0;
      near = 0;
      if (type == CHESS_KNIGHT)
        {
          for (d = 0; d < 8; d++)
            {
              t = q + g_knight[d];
              if (!OFF(t) && (b[t] == 0 || CHESS_SIDE(b[t]) != side))
                {
                  reach++;
                  near += chess_by_king(t, them);
                }
            }
        }
      else
        {
          for (d = type == CHESS_ROOK ? 4 : 0;
               d < (type == CHESS_BISHOP ? 4 : 8); d++)
            {
              for (t = q + g_lines[d]; !OFF(t); t += g_lines[d])
                {
                  if (b[t] != 0 && CHESS_SIDE(b[t]) == side)
                    {
                      break;
                    }

                  reach++;
                  near += chess_by_king(t, them);
                  if (b[t] != 0)
                    {
                      break;
                    }
                }
            }
        }

      *mg += g_mob_mg[type][reach];
      *eg += g_mob_eg[type][reach];
      if (near > 0)
        {
          attackers++;
          units += g_attack[type] * near;
        }

      if (type == CHESS_BISHOP)
        {
          bishops++;
        }
      else if (type == CHESS_ROOK && mine->count[q & 7] == 0)
        {
          if (theirs->count[q & 7] == 0)
            {
              *mg += OPEN_MG;
              *eg += OPEN_EG;
            }
          else
            {
              *mg += HALF_MG;
              *eg += HALF_EG;
            }
        }
    }

  if (bishops >= 2)
    {
      *mg += PAIR_MG;
      *eg += PAIR_EG;
    }

  if (attackers >= KING_ZONE_MIN)
    {
      *mg += KING_ATTACK * units;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int chess_evaluate(FAR const struct chess_pos_s *pos)
{
  struct pawns_s pawns[2];
  int mg[2] =
    {
      0, 0
    };

  int eg[2] =
    {
      0, 0
    };

  int mat[2] =
    {
      0, 0
    };

  int phase = 0;
  int score;
  int side;
  int strong;
  int k;
  int w;
  int l;
  bool knights;

  chess_pawns(pos, CHESS_WHITE, &pawns[CHESS_WHITE]);
  chess_pawns(pos, CHESS_BLACK, &pawns[CHESS_BLACK]);
  for (side = 0; side < 2; side++)
    {
      chess_eval_pieces(pos, side, &pawns[side], &pawns[side ^ 1],
                        &mg[side], &eg[side], &phase, &mat[side]);
      chess_eval_pawns(pos, side, &pawns[side], &pawns[side ^ 1],
                       &mg[side], &eg[side]);
    }

  if (phase > PHASE_MAX)
    {
      phase = PHASE_MAX;
    }

  mg[pos->side] += TEMPO;
  score = ((mg[0] - mg[1]) * phase +
           (eg[0] - eg[1]) * (PHASE_MAX - phase)) / PHASE_MAX;

  /* The side ahead, and the endings: a bare king driven to the edge and
   * the kings brought together; a lead with nothing to win with.  Two
   * knights alone cannot force mate (no other pieces add up to them).
   */

  strong = score >= 0 ? CHESS_WHITE : CHESS_BLACK;
  knights = pos->count[strong] == 3 &&
            mat[strong] == 2 * g_value_mg[CHESS_KNIGHT];
  if (pos->count[strong ^ 1] == 1 && !knights &&
      mat[strong] >= g_value_mg[CHESS_ROOK])
    {
      w = pos->list[strong][0];
      l = pos->list[strong ^ 1][0];
      k = 10 * (6 - CEN(l & 7, l >> 4)) +
          4 * (14 - abs((w & 7) - (l & 7)) - abs((w >> 4) - (l >> 4)));
      score += strong == CHESS_WHITE ? k : -k;
    }
  else if (pawns[strong].count[0] + pawns[strong].count[1] +
           pawns[strong].count[2] + pawns[strong].count[3] +
           pawns[strong].count[4] + pawns[strong].count[5] +
           pawns[strong].count[6] + pawns[strong].count[7] == 0 &&
           (knights || mat[strong] - mat[strong ^ 1] < DRAWISH_LEAD))
    {
      score /= DRAWISH;
    }

  return pos->side == CHESS_WHITE ? score : -score;
}

/****************************************************************************
 * pnut-os/tests/unit/chess_ref.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The tests' second chess move generator (chess_ref.h): slow, plain, and
 * unlike chess.c in every part.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdlib.h>
#include <string.h>

#include "chess_ref.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int ref_sign(int v)
{
  return (v > 0) - (v < 0);
}

/* Whether the squares strictly between a and b, on one line, are empty */

static bool ref_clear(FAR const struct ref_s *r, int a, int b)
{
  int fx = (b % 8) - (a % 8);
  int fy = (b / 8) - (a / 8);
  int sx = ref_sign(fx);
  int sy = ref_sign(fy);
  int x = a % 8 + sx;
  int y = a / 8 + sy;

  while (x != b % 8 || y != b / 8)
    {
      if (r->sq[y * 8 + x] != 0)
        {
          return false;
        }

      x += sx;
      y += sy;
    }

  return true;
}

/* Whether the piece on a reaches b by its geometry, b's occupant aside;
 * a pawn only as it takes
 */

static bool ref_reach(FAR const struct ref_s *r, int a, int b)
{
  int piece = r->sq[a];
  int dx = abs((b % 8) - (a % 8));
  int dy = abs((b / 8) - (a / 8));

  if (a == b)
    {
      return false;
    }

  switch (abs(piece))
    {
      case CHESS_PAWN:
        return dx == 1 && (b / 8) - (a / 8) == ref_sign(piece);

      case CHESS_KNIGHT:
        return dx * dy == 2;

      case CHESS_BISHOP:
        return dx == dy && ref_clear(r, a, b);

      case CHESS_ROOK:
        return (dx == 0 || dy == 0) && ref_clear(r, a, b);

      case CHESS_QUEEN:
        return (dx == dy || dx == 0 || dy == 0) && ref_clear(r, a, b);

      case CHESS_KING:
        return dx <= 1 && dy <= 1;

      default:
        return false;
    }
}

/* Whether a piece of side (1, -1) reaches square s */

static bool ref_attacked(FAR const struct ref_s *r, int s, int side)
{
  int a;

  for (a = 0; a < 64; a++)
    {
      if (r->sq[a] * side > 0 && ref_reach(r, a, s))
        {
          return true;
        }
    }

  return false;
}

static int ref_king(FAR const struct ref_s *r, int side)
{
  int s;

  for (s = 0; s < 64; s++)
    {
      if (r->sq[s] == CHESS_KING * side)
        {
          return s;
        }
    }

  return -1;
}

/* Whether the piece on a, of the side to move, may go to b if its king
 * could be left in check (castling apart)
 */

static bool ref_can(FAR const struct ref_s *r, int a, int b)
{
  int piece = r->sq[a];
  int dx = (b % 8) - (a % 8);
  int dy = (b / 8) - (a / 8);
  int dir = r->side;

  if (r->sq[b] * r->side > 0)
    {
      return false;
    }

  if (abs(piece) != CHESS_PAWN)
    {
      return ref_reach(r, a, b);
    }

  if (dx == 0 && dy == dir)
    {
      return r->sq[b] == 0;
    }

  if (dx == 0 && dy == 2 * dir && a / 8 == (dir > 0 ? 1 : 6))
    {
      return r->sq[b] == 0 && r->sq[a + 8 * dir] == 0;
    }

  if (abs(dx) == 1 && dy == dir)
    {
      return r->sq[b] * r->side < 0 || b == r->ep;
    }

  return false;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void ref_from(FAR struct ref_s *r, FAR const struct chess_pos_s *pos)
{
  uint8_t p;
  int s;

  for (s = 0; s < 64; s++)
    {
      p = chess_at(pos, s);
      r->sq[s] = p == 0 ? 0 : CHESS_SIDE(p) == CHESS_WHITE ?
                 CHESS_TYPE(p) : -CHESS_TYPE(p);
    }

  r->side = pos->side == CHESS_WHITE ? 1 : -1;
  r->castle = pos->castle;
  r->ep = pos->ep == 0xff ? -1 : (pos->ep >> 4) * 8 + (pos->ep & 7);
}

void ref_play(FAR const struct ref_s *r, FAR const struct ref_move_s *m,
              FAR struct ref_s *out)
{
  int piece = r->sq[m->from];
  int s;

  *out = *r;
  out->ep = -1;
  if (abs(piece) == CHESS_PAWN)
    {
      if (m->to == r->ep)
        {
          out->sq[m->to - 8 * r->side] = 0;
        }

      if (abs(m->to - m->from) == 16)
        {
          out->ep = (m->to + m->from) / 2;
        }
    }

  out->sq[m->to] = m->promo != 0 ? m->promo * r->side : piece;
  out->sq[m->from] = 0;

  /* Castling: the king two files over, the rook beside it */

  if (abs(piece) == CHESS_KING && abs(m->to - m->from) == 2)
    {
      int rook = m->to > m->from ? m->from + 3 : m->from - 4;

      out->sq[(m->to + m->from) / 2] = out->sq[rook];
      out->sq[rook] = 0;
    }

  /* A right goes with its king's or rook's square left, or taken */

  for (s = 0; s < 2; s++)
    {
      int sq = s == 0 ? m->from : m->to;

      if (sq == 4)
        {
          out->castle &= ~(CHESS_WK | CHESS_WQ);
        }
      else if (sq == 60)
        {
          out->castle &= ~(CHESS_BK | CHESS_BQ);
        }
      else if (sq == 0)
        {
          out->castle &= ~CHESS_WQ;
        }
      else if (sq == 7)
        {
          out->castle &= ~CHESS_WK;
        }
      else if (sq == 56)
        {
          out->castle &= ~CHESS_BQ;
        }
      else if (sq == 63)
        {
          out->castle &= ~CHESS_BK;
        }
    }

  out->side = -r->side;
}

int ref_moves(FAR const struct ref_s *r, FAR struct ref_move_s *out)
{
  struct ref_move_s m;
  struct ref_s after;
  int n = 0;
  int last = r->side > 0 ? 7 : 0;
  int home = r->side > 0 ? 4 : 60;
  int right = r->side > 0 ? CHESS_WK : CHESS_BK;
  int a;
  int b;
  int k;

  for (a = 0; a < 64; a++)
    {
      if (r->sq[a] * r->side <= 0)
        {
          continue;
        }

      for (b = 0; b < 64; b++)
        {
          if (!ref_can(r, a, b))
            {
              continue;
            }

          for (k = 0; k < 4; k++)
            {
              m.from = a;
              m.to = b;
              m.promo = 0;
              if (abs(r->sq[a]) == CHESS_PAWN && b / 8 == last)
                {
                  m.promo = CHESS_KNIGHT + k;
                }

              ref_play(r, &m, &after);
              if (!ref_attacked(&after, ref_king(&after, r->side),
                                -r->side))
                {
                  out[n++] = m;
                }

              if (m.promo == 0)
                {
                  break;
                }
            }
        }
    }

  /* Castling, the king's side then the queen's */

  for (k = 0; k < 2; k++)
    {
      int rook = k == 0 ? home + 3 : home - 4;
      int to = k == 0 ? home + 2 : home - 2;
      int step = k == 0 ? 1 : -1;

      if ((r->castle & (right << k)) == 0 ||
          r->sq[home] != CHESS_KING * r->side ||
          r->sq[rook] != CHESS_ROOK * r->side || !ref_clear(r, home, rook) ||
          ref_attacked(r, home, -r->side) ||
          ref_attacked(r, home + step, -r->side) ||
          ref_attacked(r, to, -r->side))
        {
          continue;
        }

      out[n].from = home;
      out[n].to = to;
      out[n].promo = 0;
      n++;
    }

  return n;
}

uint64_t ref_perft(FAR const struct ref_s *r, int depth)
{
  struct ref_move_s moves[REF_MOVES_MAX];
  struct ref_s after;
  uint64_t total = 0;
  int n;
  int i;

  n = ref_moves(r, moves);
  if (depth <= 1)
    {
      return depth == 1 ? n : 1;
    }

  for (i = 0; i < n; i++)
    {
      ref_play(r, &moves[i], &after);
      total += ref_perft(&after, depth - 1);
    }

  return total;
}

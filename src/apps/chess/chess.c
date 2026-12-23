/****************************************************************************
 * pnut-os/src/apps/chess/chess.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Chess's board (chess.h): the pieces on a 0x88 board and in lists, the
 * moves generated and filtered to the legal ones, made and unmade, the
 * hash keys, check, mate, stalemate, the dead positions.  Every move is
 * found as a move that would be legal if the king could be left in check,
 * then made, the king looked at, and unmade: slow beside the tricks an
 * engine uses, simple to trust.  tests/unit/test_chess.c checks it against
 * a generator of another make by counting moves (perft).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "chess.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A 0x88 square from 0 to 63 and back; one off the board */

#define SQ88(s)           ((s) + ((s) & ~7))
#define SQ64(q)           (((q) + ((q) & 7)) >> 1)
#define OFF(q)            ((q) & 0x88)
#define NOSQ              0xff

/* The hash keys, our own: key i is i scrambled by a multiply and
 * xor-shift mixer with our own constants, worked out by the compiler, so
 * the table is const (in flash on the phone) and the same on every
 * phone.  It is part of the LoRa format (chess_check_byte()): the
 * constants, the shifts and the keys' order never change.
 *
 * The keys' order is chess_key()'s (chess.h).
 */

#define KEY_IN(i)         ((uint64_t)(i) * 0xdb9f1fe7b8ae37a5ull + \
                           0xae99f92875585197ull)
#define KEY_XS(x, s)      ((x) ^ ((x) >> (s)))
#define KEY_MIX(x)        KEY_XS(KEY_XS(KEY_XS(x, 31) * \
                                        0x89c65e5e0f2e119bull, 29) * \
                                 0x4e4a3aff803e39bdull, 32)
#define KEY(i)            KEY_MIX(KEY_IN(i))
#define KEY4(i)           KEY(i), KEY((i) + 1), KEY((i) + 2), KEY((i) + 3)
#define KEY16(i)          KEY4(i), KEY4((i) + 4), KEY4((i) + 8), \
                          KEY4((i) + 12)
#define KEY64(i)          KEY16(i), KEY16((i) + 16), KEY16((i) + 32), \
                          KEY16((i) + 48)
#define KEY256(i)         KEY64(i), KEY64((i) + 64), KEY64((i) + 128), \
                          KEY64((i) + 192)

#define KEY_SIDE          768
#define KEY_CASTLE        769
#define KEY_EP            785

#define PIECE_KEY(p, q)   g_keys[(CHESS_SIDE(p) * 6 + CHESS_TYPE(p) - 1) * \
                                 64 + SQ64(q)]

/* A move's piece of promotion */

#define PROMOTED(k)       (CHESS_KNIGHT + ((k) - CHESS_PROMOTE) % 4)

/* Pseudo-legal moves of one piece at most: a queen's 27 */

#define PIECE_MOVES       32

/* A side's pawns, rooks and queens, as chess_material() gives them */

#define MATERIAL_PAWN     1
#define MATERIAL_ROOK     2
#define MATERIAL_QUEEN    4

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const uint64_t g_keys[CHESS_KEYS] =
{
  KEY256(0), KEY256(256), KEY256(512), KEY16(768), KEY4(784), KEY4(788),
  KEY(792)
};

static const int8_t g_knight[8] =
{
  33, 31, 18, 14, -14, -18, -31, -33
};

static const int8_t g_king[8] =
{
  17, 16, 15, 1, -1, -15, -16, -17
};

static const int8_t g_diagonal[4] =
{
  17, 15, -15, -17
};

static const int8_t g_straight[4] =
{
  16, 1, -1, -16
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The castling rights a move from or to a square keeps: a king or a rook
 * leaving home, or a rook taken there, loses its side's
 */

static uint8_t chess_keeps(int q)
{
  switch (q)
    {
      case 0x00:
        return 15 & ~CHESS_WQ;

      case 0x04:
        return 15 & ~(CHESS_WK | CHESS_WQ);

      case 0x07:
        return 15 & ~CHESS_WK;

      case 0x70:
        return 15 & ~CHESS_BQ;

      case 0x74:
        return 15 & ~(CHESS_BK | CHESS_BQ);

      case 0x77:
        return 15 & ~CHESS_BK;

      default:
        return 15;
    }
}

/* Whether 0x88 square q is attacked by side's pieces: looked at from the
 * square, on the board alone (the lists may be out of step with it, as
 * while chess_ep_legal() tries a capture)
 */

static bool chess_hit(FAR const struct chess_pos_s *pos, int q, int side)
{
  FAR const uint8_t *b = pos->board;
  uint8_t mine = side == CHESS_WHITE ? 0 : CHESS_BLACKS;
  uint8_t p;
  int d;
  int t;
  int i;

  /* A pawn takes forwards: White's attacking q stands a rank below it */

  d = side == CHESS_WHITE ? -16 : 16;
  for (i = -1; i <= 1; i += 2)
    {
      t = q + d + i;
      if (!OFF(t) && b[t] == (CHESS_PAWN | mine))
        {
          return true;
        }
    }

  for (i = 0; i < 8; i++)
    {
      t = q + g_knight[i];
      if (!OFF(t) && b[t] == (CHESS_KNIGHT | mine))
        {
          return true;
        }

      t = q + g_king[i];
      if (!OFF(t) && b[t] == (CHESS_KING | mine))
        {
          return true;
        }
    }

  for (i = 0; i < 4; i++)
    {
      for (t = q + g_diagonal[i]; !OFF(t); t += g_diagonal[i])
        {
          p = b[t];
          if (p != 0)
            {
              if (p == (CHESS_BISHOP | mine) || p == (CHESS_QUEEN | mine))
                {
                  return true;
                }

              break;
            }
        }

      for (t = q + g_straight[i]; !OFF(t); t += g_straight[i])
        {
          p = b[t];
          if (p != 0)
            {
              if (p == (CHESS_ROOK | mine) || p == (CHESS_QUEEN | mine))
                {
                  return true;
                }

              break;
            }
        }
    }

  return false;
}

/* The pieces' lists and the board kept in step, with the hash: a piece
 * put on an empty square, taken off one, moved to an empty one.  An
 * empty square's slot is 0, so that a move made and unmade leaves the
 * position as it was bit for bit.
 */

static void chess_put(FAR struct chess_pos_s *pos, int q, uint8_t piece)
{
  int side = CHESS_SIDE(piece);

  pos->board[q] = piece;
  pos->slot[q] = pos->count[side];
  pos->list[side][pos->count[side]++] = q;
  pos->hash ^= PIECE_KEY(piece, q);
}

static void chess_lift(FAR struct chess_pos_s *pos, int q)
{
  uint8_t piece = pos->board[q];
  int side = CHESS_SIDE(piece);
  int last = pos->list[side][--pos->count[side]];

  pos->list[side][pos->slot[q]] = last;
  pos->slot[last] = pos->slot[q];
  pos->slot[q] = 0;
  pos->board[q] = 0;
  pos->hash ^= PIECE_KEY(piece, q);
}

static void chess_shift(FAR struct chess_pos_s *pos, int from, int to)
{
  uint8_t piece = pos->board[from];

  pos->board[to] = piece;
  pos->board[from] = 0;
  pos->slot[to] = pos->slot[from];
  pos->slot[from] = 0;
  pos->list[CHESS_SIDE(piece)][pos->slot[to]] = to;
  pos->hash ^= PIECE_KEY(piece, from) ^ PIECE_KEY(piece, to);
}

/* Whether side (to move) has a legal en passant capture onto ep: a pawn
 * of its beside the pawn that passed, whose capture leaves its king safe.
 * Tried on the board alone and put back.
 */

static bool chess_ep_legal(FAR struct chess_pos_s *pos, int ep, int side)
{
  FAR uint8_t *b = pos->board;
  uint8_t pawn = CHESS_PAWN | (side == CHESS_WHITE ? 0 : CHESS_BLACKS);
  int passed = ep + (side == CHESS_WHITE ? -16 : 16);
  uint8_t gone = b[passed];
  bool legal = false;
  int from;
  int i;

  for (i = -1; i <= 1 && !legal; i += 2)
    {
      from = passed + i;
      if (OFF(from) || b[from] != pawn)
        {
          continue;
        }

      b[from] = 0;
      b[passed] = 0;
      b[ep] = pawn;
      legal = !chess_hit(pos, pos->list[side][0], side ^ 1);
      b[ep] = 0;
      b[passed] = gone;
      b[from] = pawn;
    }

  return legal;
}

/* A move from and to 0x88 squares into out */

static int chess_add(FAR uint16_t *out, int n, int from, int to, int kind)
{
  out[n] = CHESS_MOVE(SQ64(from), SQ64(to), kind);
  return n + 1;
}

/* A pawn's move onto to, as the four promotions on the last rank */

static int chess_add_pawn(FAR uint16_t *out, int n, int from, int to,
                          bool capture)
{
  int k;

  if ((to >> 4) != 0 && (to >> 4) != 7)
    {
      return chess_add(out, n, from, to,
                       capture ? CHESS_CAPTURE : CHESS_PLAIN);
    }

  for (k = 0; k < 4; k++)
    {
      n = chess_add(out, n, from, to,
                    (capture ? CHESS_PROMOTE_X : CHESS_PROMOTE) + k);
    }

  return n;
}

/* The moves of the piece on 0x88 square from that would be legal if a
 * king could be left in check (castling through check excluded), into
 * out (PIECE_MOVES): their number.  noisy: captures and promotions only.
 */

static int chess_gen(FAR const struct chess_pos_s *pos, int from,
                     bool noisy, FAR uint16_t *out)
{
  FAR const uint8_t *b = pos->board;
  uint8_t piece = b[from];
  int us = CHESS_SIDE(piece);
  int fwd = us == CHESS_WHITE ? 16 : -16;
  FAR const int8_t *dir = g_knight;
  int ndir = 0;
  bool slide = false;
  int n = 0;
  int t;
  int i;

  switch (CHESS_TYPE(piece))
    {
      case CHESS_PAWN:
        t = from + fwd;
        if (b[t] == 0 && (!noisy || (t >> 4) == 0 || (t >> 4) == 7))
          {
            n = chess_add_pawn(out, n, from, t, false);
            if (!noisy && (from >> 4) == (us == CHESS_WHITE ? 1 : 6) &&
                b[t + fwd] == 0)
              {
                n = chess_add(out, n, from, t + fwd, CHESS_DOUBLE);
              }
          }

        for (i = -1; i <= 1; i += 2)
          {
            t = from + fwd + i;
            if (OFF(t))
              {
                continue;
              }

            if (b[t] != 0 && CHESS_SIDE(b[t]) != us)
              {
                n = chess_add_pawn(out, n, from, t, true);
              }
            else if (t == pos->ep)
              {
                n = chess_add(out, n, from, t, CHESS_ENPASSANT);
              }
          }

        return n;

      case CHESS_KNIGHT:
        ndir = 8;
        break;

      case CHESS_BISHOP:
        dir = g_diagonal;
        ndir = 4;
        slide = true;
        break;

      case CHESS_ROOK:
        dir = g_straight;
        ndir = 4;
        slide = true;
        break;

      case CHESS_QUEEN:
      case CHESS_KING:
        dir = g_king;
        ndir = 8;
        slide = CHESS_TYPE(piece) == CHESS_QUEEN;
        break;

      default:
        return 0;
    }

  for (i = 0; i < ndir; i++)
    {
      for (t = from + dir[i]; !OFF(t); t += dir[i])
        {
          if (b[t] != 0)
            {
              if (CHESS_SIDE(b[t]) != us)
                {
                  n = chess_add(out, n, from, t, CHESS_CAPTURE);
                }

              break;
            }

          if (!noisy)
            {
              n = chess_add(out, n, from, t, CHESS_PLAIN);
            }

          if (!slide)
            {
              break;
            }
        }
    }

  /* Castling: the king and rook at home (their rights say so), the
   * squares between empty, the king not in check and not passing an
   * attacked square; where it lands is checked as any king's move
   */

  if (!noisy && CHESS_TYPE(piece) == CHESS_KING &&
      from == (us == CHESS_WHITE ? 0x04 : 0x74))
    {
      uint8_t right = us == CHESS_WHITE ? CHESS_WK : CHESS_BK;

      if ((pos->castle & (right | right << 1)) == 0 ||
          chess_hit(pos, from, us ^ 1))
        {
          return n;
        }

      if ((pos->castle & right) != 0 && b[from + 1] == 0 &&
          b[from + 2] == 0 && !chess_hit(pos, from + 1, us ^ 1))
        {
          n = chess_add(out, n, from, from + 2, CHESS_SHORT);
        }

      if ((pos->castle & right << 1) != 0 && b[from - 1] == 0 &&
          b[from - 2] == 0 && b[from - 3] == 0 &&
          !chess_hit(pos, from - 1, us ^ 1))
        {
          n = chess_add(out, n, from, from - 2, CHESS_LONG);
        }
    }

  return n;
}

/* Whether a move of chess_gen()'s leaves its side's king safe */

static bool chess_safe(FAR struct chess_pos_s *pos, uint16_t move)
{
  struct chess_undo_s undo;
  int us = pos->side;
  bool safe;

  chess_make(pos, move, &undo);
  safe = !chess_hit(pos, pos->list[us][0], us ^ 1);
  chess_unmake(pos, &undo);
  return safe;
}

/* The legal moves of the piece on square from (0 to 63) of the side to
 * move, into out (PIECE_MOVES): their number
 */

static int chess_piece_moves(FAR struct chess_pos_s *pos, int from,
                             FAR uint16_t *out)
{
  int q = SQ88(from);
  int n;
  int i;
  int k = 0;

  if (from < 0 || from > 63 || pos->board[q] == 0 ||
      CHESS_SIDE(pos->board[q]) != pos->side)
    {
      return 0;
    }

  n = chess_gen(pos, q, false, out);
  for (i = 0; i < n; i++)
    {
      if (chess_safe(pos, out[i]))
        {
          out[k++] = out[i];
        }
    }

  return k;
}

/* What side has besides its king: the colours of its bishops' squares
 * (bits 0 and 1), its knights, and as the value its pawns, rooks and
 * queens (MATERIAL_ bits; 0 for none)
 */

static int chess_material(FAR const struct chess_pos_s *pos, int side,
                          FAR int *bishops, FAR int *knights)
{
  int heavy = 0;
  int q;
  int i;

  *bishops = 0;
  *knights = 0;
  for (i = 1; i < pos->count[side]; i++)
    {
      q = pos->list[side][i];
      switch (CHESS_TYPE(pos->board[q]))
        {
          case CHESS_BISHOP:
            *bishops |= 1 << (((q >> 4) + (q & 7)) & 1);
            break;

          case CHESS_KNIGHT:
            (*knights)++;
            break;

          case CHESS_PAWN:
            heavy |= MATERIAL_PAWN;
            break;

          case CHESS_ROOK:
            heavy |= MATERIAL_ROOK;
            break;

          default:
            heavy |= MATERIAL_QUEEN;
            break;
        }
    }

  return heavy;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int chess_setup(FAR struct chess_pos_s *pos)
{
  uint8_t board[128];
  int kings[2] =
  {
    -1, -1
  };

  int pieces[2] =
  {
    0, 0
  };

  uint8_t p;
  int side;
  int q;

  /* One king a side, at most 16 pieces, no pawn on the first or last
   * rank, nothing off the board
   */

  for (q = 0; q < 128; q++)
    {
      p = pos->board[q];
      if (p == 0)
        {
          continue;
        }

      if (OFF(q) || CHESS_TYPE(p) < CHESS_PAWN ||
          CHESS_TYPE(p) > CHESS_KING || (p & ~(CHESS_BLACKS | 7)) != 0 ||
          (CHESS_TYPE(p) == CHESS_PAWN && ((q >> 4) == 0 || (q >> 4) == 7)))
        {
          return -EINVAL;
        }

      side = CHESS_SIDE(p);
      if (++pieces[side] > CHESS_PIECES_MAX)
        {
          return -EINVAL;
        }

      if (CHESS_TYPE(p) == CHESS_KING)
        {
          if (kings[side] >= 0)
            {
              return -EINVAL;
            }

          kings[side] = q;
        }
    }

  if (kings[0] < 0 || kings[1] < 0 || pos->side > CHESS_BLACK ||
      pos->castle > 15)
    {
      return -EINVAL;
    }

  /* Castling rights only with their king and rook at home */

  if (((pos->castle & (CHESS_WK | CHESS_WQ)) != 0 &&
       pos->board[0x04] != CHESS_KING) ||
      ((pos->castle & CHESS_WK) != 0 && pos->board[0x07] != CHESS_ROOK) ||
      ((pos->castle & CHESS_WQ) != 0 && pos->board[0x00] != CHESS_ROOK) ||
      ((pos->castle & (CHESS_BK | CHESS_BQ)) != 0 &&
       pos->board[0x74] != (CHESS_KING | CHESS_BLACKS)) ||
      ((pos->castle & CHESS_BK) != 0 &&
       pos->board[0x77] != (CHESS_ROOK | CHESS_BLACKS)) ||
      ((pos->castle & CHESS_BQ) != 0 &&
       pos->board[0x70] != (CHESS_ROOK | CHESS_BLACKS)))
    {
      return -EINVAL;
    }

  /* An en passant square: just passed by a pawn of the side not to move,
   * which now stands beyond it, the square and the one it came from empty
   */

  if (pos->ep != NOSQ)
    {
      int d = pos->side == CHESS_WHITE ? -16 : 16;

      if (OFF(pos->ep) ||
          (pos->ep >> 4) != (pos->side == CHESS_WHITE ? 5 : 2) ||
          pos->board[pos->ep] != 0 || pos->board[pos->ep - d] != 0 ||
          pos->board[pos->ep + d] !=
          (CHESS_PAWN | (pos->side == CHESS_WHITE ? CHESS_BLACKS : 0)))
        {
          return -EINVAL;
        }
    }

  /* The side not to move not in check (on the board alone, so that a
   * position refused is left as it was)
   */

  if (chess_hit(pos, kings[pos->side ^ 1], pos->side))
    {
      return -EINVAL;
    }

  /* The lists, kings first, and the hash, from the board */

  memcpy(board, pos->board, sizeof(board));
  memset(pos->board, 0, sizeof(pos->board));
  memset(pos->slot, 0, sizeof(pos->slot));
  memset(pos->list, 0, sizeof(pos->list));
  pos->count[0] = 0;
  pos->count[1] = 0;
  pos->hash = 0;
  chess_put(pos, kings[0], board[kings[0]]);
  chess_put(pos, kings[1], board[kings[1]]);
  for (q = 0; q < 128; q++)
    {
      if (board[q] != 0 && q != kings[0] && q != kings[1])
        {
          chess_put(pos, q, board[q]);
        }
    }

  pos->epkey = pos->ep != NOSQ && chess_ep_legal(pos, pos->ep, pos->side);
  pos->hash = chess_hash(pos);
  return 0;
}

void chess_start(FAR struct chess_pos_s *pos)
{
  static const uint8_t back[8] =
  {
    CHESS_ROOK, CHESS_KNIGHT, CHESS_BISHOP, CHESS_QUEEN,
    CHESS_KING, CHESS_BISHOP, CHESS_KNIGHT, CHESS_ROOK
  };

  int f;

  memset(pos, 0, sizeof(*pos));
  for (f = 0; f < 8; f++)
    {
      pos->board[0x00 + f] = back[f];
      pos->board[0x10 + f] = CHESS_PAWN;
      pos->board[0x60 + f] = CHESS_PAWN | CHESS_BLACKS;
      pos->board[0x70 + f] = back[f] | CHESS_BLACKS;
    }

  pos->side = CHESS_WHITE;
  pos->castle = CHESS_WK | CHESS_WQ | CHESS_BK | CHESS_BQ;
  pos->ep = NOSQ;
  pos->fullmove = 1;
  chess_setup(pos);
}

uint8_t chess_at(FAR const struct chess_pos_s *pos, int sq)
{
  return sq >= 0 && sq < 64 ? pos->board[SQ88(sq)] : 0;
}

int chess_king(FAR const struct chess_pos_s *pos, int side)
{
  return SQ64(pos->list[side][0]);
}

bool chess_attacked(FAR const struct chess_pos_s *pos, int sq, int side)
{
  return sq >= 0 && sq < 64 && chess_hit(pos, SQ88(sq), side);
}

bool chess_in_check(FAR const struct chess_pos_s *pos)
{
  return chess_hit(pos, pos->list[pos->side][0], pos->side ^ 1);
}

int chess_legal(FAR struct chess_pos_s *pos,
                FAR struct chess_moves_s *moves)
{
  uint16_t one[PIECE_MOVES];
  uint8_t squares[CHESS_PIECES_MAX];
  int count = pos->count[pos->side];
  int n;
  int i;
  int k;

  /* The list's order is the same after each move tried, but a copy
   * leaves nothing to trust
   */

  memcpy(squares, pos->list[pos->side], count);
  moves->n = 0;
  for (i = 0; i < count; i++)
    {
      n = chess_piece_moves(pos, SQ64(squares[i]), one);
      for (k = 0; k < n && moves->n < CHESS_MOVES_MAX; k++)
        {
          moves->move[moves->n++] = one[k];
        }
    }

  return moves->n;
}

int chess_pseudo(FAR const struct chess_pos_s *pos, bool noisy,
                 FAR uint16_t *out)
{
  int n = 0;
  int i;

  for (i = 0; i < pos->count[pos->side]; i++)
    {
      n += chess_gen(pos, pos->list[pos->side][i], noisy, out + n);
    }

  return n;
}

bool chess_exposed(FAR const struct chess_pos_s *pos)
{
  return chess_hit(pos, pos->list[pos->side ^ 1][0], pos->side);
}

bool chess_can_move(FAR struct chess_pos_s *pos)
{
  uint16_t one[PIECE_MOVES];
  int n;
  int i;
  int k;

  for (i = 0; i < pos->count[pos->side]; i++)
    {
      n = chess_gen(pos, pos->list[pos->side][i], false, one);
      for (k = 0; k < n; k++)
        {
          if (chess_safe(pos, one[k]))
            {
              return true;
            }
        }
    }

  return false;
}

bool chess_is_legal(FAR struct chess_pos_s *pos, uint16_t move)
{
  uint16_t one[PIECE_MOVES];
  int n;
  int i;

  n = chess_piece_moves(pos, CHESS_FROM(move), one);
  for (i = 0; i < n; i++)
    {
      if (one[i] == move)
        {
          return true;
        }
    }

  return false;
}

uint16_t chess_find(FAR struct chess_pos_s *pos, int from, int to,
                    int promo)
{
  uint16_t one[PIECE_MOVES];
  int n;
  int i;

  if (promo == 0)
    {
      promo = CHESS_QUEEN;
    }

  n = chess_piece_moves(pos, from, one);
  for (i = 0; i < n; i++)
    {
      if (CHESS_TO(one[i]) == to &&
          (chess_promotion(one[i]) == 0 ||
           chess_promotion(one[i]) == promo))
        {
          return one[i];
        }
    }

  return CHESS_NOMOVE;
}

void chess_targets(FAR struct chess_pos_s *pos, int from,
                   FAR uint64_t *quiet, FAR uint64_t *captures)
{
  uint16_t one[PIECE_MOVES];
  int n;
  int i;

  *quiet = 0;
  *captures = 0;
  n = chess_piece_moves(pos, from, one);
  for (i = 0; i < n; i++)
    {
      if (chess_captures(one[i]))
        {
          *captures |= (uint64_t)1 << CHESS_TO(one[i]);
        }
      else
        {
          *quiet |= (uint64_t)1 << CHESS_TO(one[i]);
        }
    }
}

void chess_make(FAR struct chess_pos_s *pos, uint16_t move,
                FAR struct chess_undo_s *undo)
{
  int from = SQ88(CHESS_FROM(move));
  int to = SQ88(CHESS_TO(move));
  int kind = CHESS_KIND(move);
  int us = pos->side;
  uint8_t piece = pos->board[from];
  uint8_t castle;
  int taken = to;

  undo->hash = pos->hash;
  undo->move = move;
  undo->halfmove = pos->halfmove;
  undo->captured = 0;
  undo->capslot = 0;
  undo->castle = pos->castle;
  undo->ep = pos->ep;
  undo->epkey = pos->epkey;

  if (pos->epkey)
    {
      pos->hash ^= g_keys[KEY_EP + (pos->ep & 7)];
    }

  pos->ep = NOSQ;
  pos->epkey = false;
  pos->halfmove++;

  if (kind == CHESS_ENPASSANT)
    {
      taken = to + (us == CHESS_WHITE ? -16 : 16);
    }

  if (chess_captures(move))
    {
      undo->captured = pos->board[taken];
      undo->capslot = pos->slot[taken];
      chess_lift(pos, taken);
      pos->halfmove = 0;
    }

  chess_shift(pos, from, to);
  if (CHESS_TYPE(piece) == CHESS_PAWN)
    {
      pos->halfmove = 0;
    }

  if (chess_promotion(move) != 0)
    {
      uint8_t now = chess_promotion(move) | (piece & CHESS_BLACKS);

      pos->board[to] = now;
      pos->hash ^= PIECE_KEY(piece, to) ^ PIECE_KEY(now, to);
    }
  else if (kind == CHESS_SHORT)
    {
      chess_shift(pos, from + 3, from + 1);
    }
  else if (kind == CHESS_LONG)
    {
      chess_shift(pos, from - 4, from - 1);
    }

  castle = pos->castle & chess_keeps(from) & chess_keeps(to);
  if (castle != pos->castle)
    {
      pos->hash ^= g_keys[KEY_CASTLE + pos->castle] ^
                   g_keys[KEY_CASTLE + castle];
      pos->castle = castle;
    }

  if (kind == CHESS_DOUBLE)
    {
      pos->ep = (from + to) / 2;
      pos->epkey = chess_ep_legal(pos, pos->ep, us ^ 1);
      if (pos->epkey)
        {
          pos->hash ^= g_keys[KEY_EP + (pos->ep & 7)];
        }
    }

  if (us == CHESS_BLACK)
    {
      pos->fullmove++;
    }

  pos->side = us ^ 1;
  pos->hash ^= g_keys[KEY_SIDE];
}

void chess_unmake(FAR struct chess_pos_s *pos,
                  FAR const struct chess_undo_s *undo)
{
  uint16_t move = undo->move;
  int from = SQ88(CHESS_FROM(move));
  int to = SQ88(CHESS_TO(move));
  int kind = CHESS_KIND(move);
  int us = pos->side ^ 1;
  int taken = to;

  pos->side = us;
  if (us == CHESS_BLACK)
    {
      pos->fullmove--;
    }

  if (kind == CHESS_SHORT)
    {
      chess_shift(pos, from + 1, from + 3);
    }
  else if (kind == CHESS_LONG)
    {
      chess_shift(pos, from - 1, from - 4);
    }
  else if (chess_promotion(move) != 0)
    {
      pos->board[to] = CHESS_PAWN | (pos->board[to] & CHESS_BLACKS);
    }

  chess_shift(pos, to, from);

  /* The piece taken back in its place in its list: the one that took its
   * place goes back to the end
   */

  if (undo->captured != 0)
    {
      int side = CHESS_SIDE(undo->captured);
      int slot = undo->capslot;

      if (kind == CHESS_ENPASSANT)
        {
          taken = to + (us == CHESS_WHITE ? -16 : 16);
        }

      if (slot < pos->count[side])
        {
          int moved = pos->list[side][slot];

          pos->list[side][pos->count[side]] = moved;
          pos->slot[moved] = pos->count[side];
        }

      pos->list[side][slot] = taken;
      pos->slot[taken] = slot;
      pos->count[side]++;
      pos->board[taken] = undo->captured;
    }

  pos->castle = undo->castle;
  pos->ep = undo->ep;
  pos->epkey = undo->epkey;
  pos->halfmove = undo->halfmove;
  pos->hash = undo->hash;
}

int chess_promotion(uint16_t move)
{
  int kind = CHESS_KIND(move);

  return kind >= CHESS_PROMOTE && kind < CHESS_PROMOTE_X + 4 ?
         PROMOTED(kind) : 0;
}

bool chess_captures(uint16_t move)
{
  int kind = CHESS_KIND(move);

  return kind == CHESS_CAPTURE || kind == CHESS_ENPASSANT ||
         (kind >= CHESS_PROMOTE_X && kind < CHESS_PROMOTE_X + 4);
}

enum chess_state_e chess_state(FAR struct chess_pos_s *pos)
{
  if (chess_can_move(pos))
    {
      return CHESS_PLAYING;
    }

  return chess_in_check(pos) ? CHESS_CHECKMATE : CHESS_STALEMATE;
}

bool chess_dead(FAR const struct chess_pos_s *pos)
{
  int bishops[2];
  int knights[2];

  if (chess_material(pos, CHESS_WHITE, &bishops[0], &knights[0]) != 0 ||
      chess_material(pos, CHESS_BLACK, &bishops[1], &knights[1]) != 0)
    {
      return false;
    }

  /* Bishops alone, all on one colour (none at all included); or one
   * knight alone
   */

  if (knights[0] + knights[1] == 0)
    {
      return (bishops[0] | bishops[1]) != 3;
    }

  return knights[0] + knights[1] == 1 && (bishops[0] | bishops[1]) == 0;
}

bool chess_can_mate(FAR const struct chess_pos_s *pos, int side)
{
  int bishops[2];
  int knights[2];
  int heavy[2];

  heavy[0] = chess_material(pos, side, &bishops[0], &knights[0]);
  heavy[1] = chess_material(pos, side ^ 1, &bishops[1], &knights[1]);
  if (heavy[0] != 0 || knights[0] >= 2 || bishops[0] == 3 ||
      (knights[0] == 1 && bishops[0] != 0))
    {
      return true;
    }

  if (knights[0] + bishops[0] == 0)
    {
      return false;
    }

  /* One knight alone, or bishops all on one colour: a mate needs the
   * other side's own pieces to hem its king in, and ones that cannot
   * take the checker or come between.  A queen always can, against a
   * knight; against bishops a rook or a queen always can, and so can a
   * bishop on our bishops' colour.
   */

  if (knights[0] != 0)
    {
      return (heavy[1] & (MATERIAL_PAWN | MATERIAL_ROOK)) != 0 ||
             knights[1] != 0 || bishops[1] != 0;
    }

  return (heavy[1] & MATERIAL_PAWN) != 0 || knights[1] != 0 ||
         (bishops[1] & ~bishops[0]) != 0;
}

uint64_t chess_hash(FAR const struct chess_pos_s *pos)
{
  uint64_t h = 0;
  int q;

  for (q = 0; q < 128; q++)
    {
      if (!OFF(q) && pos->board[q] != 0)
        {
          h ^= PIECE_KEY(pos->board[q], q);
        }
    }

  if (pos->side == CHESS_BLACK)
    {
      h ^= g_keys[KEY_SIDE];
    }

  h ^= g_keys[KEY_CASTLE + (pos->castle & 15)];
  if (pos->epkey)
    {
      h ^= g_keys[KEY_EP + (pos->ep & 7)];
    }

  return h;
}

uint64_t chess_key(int index)
{
  return index >= 0 && index < CHESS_KEYS ? g_keys[index] : 0;
}

uint32_t chess_hash_bits(uint64_t hash, int bits)
{
  if (bits <= 0)
    {
      return 0;
    }

  if (bits > 32)
    {
      bits = 32;
    }

  return (uint32_t)(hash >> (64 - bits));
}

uint8_t chess_check_byte(FAR const struct chess_pos_s *pos)
{
  return (uint8_t)chess_hash_bits(pos->hash, 8);
}

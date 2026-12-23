/****************************************************************************
 * pnut-os/src/apps/chess/chesssan.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Chess's notation (chess.h): SAN and long algebraic written, and moves
 * read back from what the owner types.  Typed text is matched against
 * every way this file knows of writing each legal move (its spellings:
 * Nf3, Ng1f3, g1f3, g1-f3 ...), as a whole or as the start of one, so
 * the line can say at every key which moves are still possible.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <string.h>

#include "chess.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A move's spellings at most (a pawn's capture with promotion: five
 * ways of writing the capture, each with four endings; a piece's
 * capture: 14), a spelling's
 * length with its NUL; typed text's length at most; candidates kept to
 * find the deciding characters
 */

#define SPELLS            24
#define SPELL_LEN         10
#define TYPED_MAX         16
#define KEPT              32

/* The characters tried as the one deciding an ambiguous move */

#define DECIDERS          "abcdefgh12345678QRBN"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A spelling; open when it is a promotion without its piece */

struct spell_s
{
  char text[SPELL_LEN];
  bool open;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The pieces' letters, by type */

static const char g_letter[] = "  NBRQK";

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void chess_square(int sq, FAR char *out)
{
  out[0] = 'a' + (sq & 7);
  out[1] = '1' + (sq >> 3);
  out[2] = '\0';
}

/* A spelling made of up to four parts, added to out */

static int chess_add(FAR struct spell_s *out, int n, bool open,
                     FAR const char *a, FAR const char *b,
                     FAR const char *c, FAR const char *d)
{
  FAR char *t = out[n].text;

  if (n >= SPELLS ||
      strlen(a) + strlen(b) + strlen(c) + strlen(d) >= SPELL_LEN)
    {
      return n;
    }

  strcpy(t, a);
  strcat(t, b);
  strcat(t, c);
  strcat(t, d);
  out[n].open = open;
  return n + 1;
}

/* Whether other pieces like the one moving can go to its square, and
 * whether one of them stands on its file, on its rank; their moves
 * looked up in the legal moves when they are given, else found
 */

static bool chess_rivals(FAR struct chess_pos_s *pos,
                         FAR const struct chess_moves_s *legal,
                         uint16_t move, FAR bool *file, FAR bool *rank)
{
  int from = CHESS_FROM(move);
  int to = CHESS_TO(move);
  int type = CHESS_TYPE(chess_at(pos, from));
  bool other = false;
  int n;
  int sq;
  int i;

  *file = false;
  *rank = false;
  if (type == CHESS_PAWN || type == CHESS_KING)
    {
      return false;
    }

  n = legal != NULL ? legal->n : pos->count[pos->side];
  for (i = 0; i < n; i++)
    {
      if (legal != NULL)
        {
          sq = CHESS_FROM(legal->move[i]);
          if (CHESS_TO(legal->move[i]) != to)
            {
              continue;
            }
        }
      else
        {
          sq = pos->list[pos->side][i];
          sq = (sq + (sq & 7)) >> 1;
        }

      if (sq == from || CHESS_TYPE(chess_at(pos, sq)) != type ||
          (legal == NULL && chess_find(pos, sq, to, 0) == CHESS_NOMOVE))
        {
          continue;
        }

      other = true;
      *file |= (sq & 7) == (from & 7);
      *rank |= (sq >> 3) == (from >> 3);
    }

  return other;
}

/* SAN's disambiguation of a move from square from (chess_disambig()),
 * from what chess_rivals() says
 */

static void chess_dis(int from, bool other, bool file, bool rank,
                      FAR char *buf)
{
  buf[0] = '\0';
  if (!other)
    {
      return;
    }

  if (!file)
    {
      buf[0] = 'a' + (from & 7);
      buf[1] = '\0';
    }
  else if (!rank)
    {
      buf[0] = '1' + (from >> 3);
      buf[1] = '\0';
    }
  else
    {
      chess_square(from, buf);
    }
}

/* Every spelling of a legal move (legal: the position's legal moves):
 * their number
 */

static int chess_spell(FAR struct chess_pos_s *pos,
                       FAR const struct chess_moves_s *legal,
                       uint16_t move, FAR struct spell_s *out)
{
  char from[3];
  char to[3];
  char file[2];
  char piece[2];
  char dis[3];
  bool capture = chess_captures(move);
  bool other;
  bool onfile;
  bool onrank;
  int type = CHESS_TYPE(chess_at(pos, CHESS_FROM(move)));
  int kind = CHESS_KIND(move);
  int n = 0;
  int i;
  int k;

  chess_square(CHESS_FROM(move), from);
  chess_square(CHESS_TO(move), to);

  if (kind == CHESS_SHORT || kind == CHESS_LONG)
    {
      n = chess_add(out, n, false, kind == CHESS_SHORT ? "O-O" : "O-O-O",
                    "", "", "");
      n = chess_add(out, n, false, kind == CHESS_SHORT ? "OO" : "OOO",
                    "", "", "");
      n = chess_add(out, n, false, from, to, "", "");
      return chess_add(out, n, false, from, "-", to, "");
    }

  if (type == CHESS_PAWN)
    {
      /* A capture: exd5, ed5, e4xd5, e4d5, e4-d5; a step: e4, e2e4,
       * e2-e4.  A promotion ends in each of "", "=" (both open: the
       * piece is to ask), "=Q" and "Q".
       */

      static FAR const char * const seps[5] =
      {
        "x", "", "x", "", "-"
      };

      char end[3];
      int promotion = chess_promotion(move);

      file[0] = from[0];
      file[1] = '\0';
      for (i = capture ? 0 : 2; i < 5; i++)
        {
          FAR const char *start = i < 2 ? file :
                                  !capture && i == 2 ? "" : from;
          FAR const char *sep = !capture && i == 2 ? "" : seps[i];

          for (k = 0; k < (promotion != 0 ? 4 : 1); k++)
            {
              char *e = end;

              if (k == 1 || k == 2)
                {
                  *e++ = '=';
                }

              if (k >= 2)
                {
                  *e++ = g_letter[promotion];
                }

              *e = '\0';

              n = chess_add(out, n, promotion != 0 && k < 2, start, sep,
                            to, end);
            }
        }

      return n;
    }

  /* A piece: its letter, then nothing, its file or its rank (each only
   * where it tells the piece from the others like it: SAN's
   * disambiguation is one of them) or its whole square; the deciding
   * file or rank after the square; and its squares alone, as long
   * algebraic
   */

  piece[0] = g_letter[type];
  piece[1] = '\0';
  file[1] = '\0';
  other = chess_rivals(pos, legal, move, &onfile, &onrank);
  chess_dis(CHESS_FROM(move), other, onfile, onrank, dis);
  for (i = 0; i < 4; i++)
    {
      FAR const char *d = i == 0 ? "" : i == 3 ? from : file;

      if ((i == 1 && onfile) || (i == 2 && onrank))
        {
          continue;
        }

      file[0] = from[i == 1 ? 0 : 1];
      n = chess_add(out, n, false, piece, d, "", to);
      if (capture)
        {
          n = chess_add(out, n, false, piece, d, "x", to);
        }
    }

  n = chess_add(out, n, false, piece, from, "-", to);
  if (dis[0] != '\0')
    {
      n = chess_add(out, n, false, piece, to, dis, "");
      if (capture)
        {
          n = chess_add(out, n, false, piece, "x", to, dis);
        }
    }

  n = chess_add(out, n, false, from, to, "", "");
  n = chess_add(out, n, false, from, "-", to, "");
  if (capture)
    {
      n = chess_add(out, n, false, from, "x", to, "");
    }

  return n;
}

/* Whether typed character t may stand for spelling's character at i */

static bool chess_same(char t, FAR const char *spell, int i)
{
  char s = spell[i];

  switch (s)
    {
      case 'K':
      case 'Q':
      case 'R':
      case 'B':
      case 'N':

        /* A promotion's piece, after a rank or '=', in either case; a
         * piece at the start with Shift or, but for b, without
         */

        if (i > 0 && (spell[i - 1] == '=' ||
                      (spell[i - 1] >= '1' && spell[i - 1] <= '8')))
          {
            return t == s || t == s - 'A' + 'a';
          }

        return t == s || (s != 'B' && t == s - 'A' + 'a');

      case 'O':
        return t == 'O' || t == 'o' || t == '0';

      case 'x':
        return t == 'x' || t == 'X';

      default:
        return t == s;
    }
}

/* 2 when typed is spell, 1 when it begins it, 0 otherwise */

static int chess_match(FAR const char *typed, FAR const char *spell)
{
  int i;

  for (i = 0; typed[i] != '\0'; i++)
    {
      if (spell[i] == '\0' || !chess_same(typed[i], spell, i))
        {
          return 0;
        }
    }

  return spell[i] == '\0' ? 2 : 1;
}

/* Typed text cleaned: its check marks dropped; false for text no move
 * is written as
 */

static bool chess_clean(FAR const char *typed, FAR char *out)
{
  size_t n = strlen(typed);

  while (n > 0 && (typed[n - 1] == '+' || typed[n - 1] == '#'))
    {
      n--;
    }

  if (n >= TYPED_MAX)
    {
      return false;
    }

  memcpy(out, typed, n);
  out[n] = '\0';
  return strspn(out, CHESS_INPUT_CHARS) == n &&
         strpbrk(out, "+#") == NULL;
}

/* Adds move to a list of distinct moves; its count */

static int chess_note(FAR uint16_t *list, int n, int max, uint16_t move)
{
  int i;

  for (i = 0; i < n; i++)
    {
      if (list[i] == move)
        {
          return n;
        }
    }

  if (n < max)
    {
      list[n++] = move;
    }

  return n;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void chess_disambig(FAR struct chess_pos_s *pos, uint16_t move,
                    FAR char *buf)
{
  bool other;
  bool file;
  bool rank;

  other = chess_rivals(pos, NULL, move, &file, &rank);
  chess_dis(CHESS_FROM(move), other, file, rank, buf);
}

int chess_san(FAR struct chess_pos_s *pos, uint16_t move, FAR char *buf)
{
  struct chess_undo_s undo;
  int from = CHESS_FROM(move);
  int type = CHESS_TYPE(chess_at(pos, from));
  int kind = CHESS_KIND(move);
  int n = 0;

  if (kind == CHESS_SHORT || kind == CHESS_LONG)
    {
      strcpy(buf, kind == CHESS_SHORT ? "O-O" : "O-O-O");
      n = strlen(buf);
    }
  else
    {
      if (type == CHESS_PAWN)
        {
          if (chess_captures(move))
            {
              buf[n++] = 'a' + (from & 7);
            }
        }
      else
        {
          buf[n++] = g_letter[type];
          chess_disambig(pos, move, buf + n);
          n += strlen(buf + n);
        }

      if (chess_captures(move))
        {
          buf[n++] = 'x';
        }

      chess_square(CHESS_TO(move), buf + n);
      n += 2;
      if (chess_promotion(move) != 0)
        {
          buf[n++] = '=';
          buf[n++] = g_letter[chess_promotion(move)];
        }
    }

  chess_make(pos, move, &undo);
  if (chess_in_check(pos))
    {
      buf[n++] = chess_can_move(pos) ? '+' : '#';
    }

  chess_unmake(pos, &undo);
  buf[n] = '\0';
  return n;
}

int chess_lan(uint16_t move, FAR char *buf)
{
  int n = 4;

  chess_square(CHESS_FROM(move), buf);
  chess_square(CHESS_TO(move), buf + 2);
  if (chess_promotion(move) != 0)
    {
      buf[n++] = g_letter[chess_promotion(move)] - 'A' + 'a';
    }

  buf[n] = '\0';
  return n;
}

uint16_t chess_parse(FAR struct chess_pos_s *pos, FAR const char *text)
{
  struct chess_input_s in;

  chess_input(pos, text, &in);
  return in.state == CHESS_INPUT_MOVE ? in.move : CHESS_NOMOVE;
}

void chess_input(FAR struct chess_pos_s *pos, FAR const char *typed,
                 FAR struct chess_input_s *in)
{
  struct spell_s spells[SPELLS];
  struct chess_moves_s moves;
  char text[TYPED_MAX + 1];
  uint16_t open[CHESS_AMBIG_MAX];
  uint16_t kept[KEPT];
  uint8_t decides[sizeof(DECIDERS)];
  int nopen = 0;
  int nkept = 0;
  bool exact;
  bool begun;
  int n;
  int i;
  int k;
  int m;

  memset(in, 0, sizeof(*in));
  if (!chess_clean(typed, text))
    {
      in->state = CHESS_INPUT_NONE;
      return;
    }

  if (text[0] == '\0')
    {
      in->state = CHESS_INPUT_EMPTY;
      return;
    }

  /* Each legal move: the text is one of its spellings, or begins one */

  chess_legal(pos, &moves);
  for (i = 0; i < moves.n; i++)
    {
      exact = false;
      begun = false;
      n = chess_spell(pos, &moves, moves.move[i], spells);
      for (k = 0; k < n; k++)
        {
          m = chess_match(text, spells[k].text);
          if (m == 2 && spells[k].open)
            {
              nopen = chess_note(open, nopen, CHESS_AMBIG_MAX,
                                 CHESS_MOVE(CHESS_FROM(moves.move[i]),
                                            CHESS_TO(moves.move[i]), 0));
            }
          else if (m == 2)
            {
              exact = true;
            }

          begun |= m != 0;
        }

      if (exact)
        {
          in->nambig = chess_note(in->ambig, in->nambig, CHESS_AMBIG_MAX,
                                  moves.move[i]);
        }

      if (begun)
        {
          in->ncand++;
          in->from |= (uint64_t)1 << CHESS_FROM(moves.move[i]);
          in->to |= (uint64_t)1 << CHESS_TO(moves.move[i]);
          nkept = chess_note(kept, nkept, KEPT, moves.move[i]);
        }
    }

  if (in->ncand == 0)
    {
      in->state = CHESS_INPUT_NONE;
      return;
    }

  if (in->nambig == 1)
    {
      in->state = CHESS_INPUT_MOVE;
      in->move = in->ambig[0];
      in->nambig = 0;
      return;
    }

  if (in->nambig == 0 && nopen == 0)
    {
      in->state = CHESS_INPUT_PARTIAL;
      return;
    }

  /* Several moves written so, or promotions without their piece: the
   * queen's of each, which the owner is asked about
   */

  if (in->nambig == 0)
    {
      for (i = 0; i < nopen; i++)
        {
          in->ambig[i] = chess_find(pos, CHESS_FROM(open[i]),
                                    CHESS_TO(open[i]), CHESS_QUEEN);
        }

      in->nambig = nopen;
      if (nopen == 1)
        {
          in->state = CHESS_INPUT_PROMOTE;
          in->move = in->ambig[0];
          in->nambig = 0;
        }
      else
        {
          in->state = CHESS_INPUT_AMBIGUOUS;
        }
    }
  else
    {
      in->state = CHESS_INPUT_AMBIGUOUS;
    }

  /* The characters that, typed next, leave one move: tried on the
   * candidates kept (all of them, unless there are very many), each as
   * the spelling writes it (a promotion's B, not the b that also works)
   */

  /* None after a check mark: one goes before it, and the text with the
   * mark is no move's start
   */

  n = strlen(text);
  if (nkept >= KEPT || n + 1 >= TYPED_MAX || typed[n] != '\0')
    {
      return;
    }

  memset(decides, 0, sizeof(decides));
  text[n + 1] = '\0';
  for (i = 0; i < nkept; i++)
    {
      m = chess_spell(pos, &moves, kept[i], spells);
      for (k = 0; DECIDERS[k] != '\0'; k++)
        {
          int s;

          text[n] = DECIDERS[k];
          for (s = 0; s < m; s++)
            {
              if (!spells[s].open && spells[s].text[n] == DECIDERS[k] &&
                  chess_match(text, spells[s].text) == 2)
                {
                  decides[k]++;
                  break;
                }
            }
        }
    }

  for (i = 0, k = 0; DECIDERS[k] != '\0'; k++)
    {
      if (decides[k] == 1 && i < CHESS_DECIDE_MAX - 1)
        {
          in->decide[i++] = DECIDERS[k];
        }
    }

  in->decide[i] = '\0';
}

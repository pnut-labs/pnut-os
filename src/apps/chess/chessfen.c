/****************************************************************************
 * pnut-os/src/apps/chess/chessfen.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Chess's positions as FEN (chess.h), read and written: a game's start
 * when it is not the usual one, and the tests' positions.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "chess.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The move counters' highest values read */

#define FEN_COUNT_MAX     9999

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The pieces' letters, by type, White's; Black's are small */

static const char g_letters[] = " PNBRQK";

/* The castling rights' letters, by their bits */

static const char g_castles[] = "KQkq";

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A move counter at *s: its value, s moved past it; -1 for none */

static int fen_count(FAR const char **s)
{
  FAR const char *p = *s;
  int v = 0;

  if (*p < '0' || *p > '9')
    {
      return -1;
    }

  while (*p >= '0' && *p <= '9')
    {
      v = v * 10 + (*p++ - '0');
      if (v > FEN_COUNT_MAX)
        {
          return -1;
        }
    }

  *s = p;
  return v;
}

/* The field separator: one or more spaces, or the end; whether one was
 * there (at the end, *more is false)
 */

static bool fen_gap(FAR const char **s, FAR bool *more)
{
  FAR const char *p = *s;

  if (*p != ' ' && *p != '\0')
    {
      return false;
    }

  while (*p == ' ')
    {
      p++;
    }

  *more = *p != '\0';
  *s = p;
  return true;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int chess_fen_read(FAR struct chess_pos_s *pos, FAR const char *fen)
{
  struct chess_pos_s p;
  FAR const char *s = fen;
  FAR const char *at;
  bool more;
  int rank = 7;
  int file = 0;
  int v;

  memset(&p, 0, sizeof(p));
  p.ep = 0xff;
  p.fullmove = 1;

  /* The pieces, the eighth rank first, each rank's squares exactly */

  for (; *s != ' ' && *s != '\0'; s++)
    {
      if (*s == '/')
        {
          if (file != 8 || rank == 0)
            {
              return -EINVAL;
            }

          rank--;
          file = 0;
        }
      else if (*s >= '1' && *s <= '8')
        {
          file += *s - '0';
          if (file > 8)
            {
              return -EINVAL;
            }
        }
      else
        {
          at = strchr(g_letters + 1, *s >= 'a' ? *s - 'a' + 'A' : *s);
          if (*s == ' ' || at == NULL || file > 7)
            {
              return -EINVAL;
            }

          p.board[rank * 16 + file++] = (at - g_letters) |
                                        (*s >= 'a' ? CHESS_BLACKS : 0);
        }
    }

  if (rank != 0 || file != 8 || !fen_gap(&s, &more) || !more)
    {
      return -EINVAL;
    }

  /* The side to move */

  if (*s != 'w' && *s != 'b')
    {
      return -EINVAL;
    }

  p.side = *s++ == 'w' ? CHESS_WHITE : CHESS_BLACK;
  if (!fen_gap(&s, &more) || !more)
    {
      return -EINVAL;
    }

  /* Castling: '-', or K, Q, k, q, each once */

  if (*s == '-')
    {
      s++;
    }
  else
    {
      for (; *s != ' ' && *s != '\0'; s++)
        {
          at = strchr(g_castles, *s);
          if (at == NULL || (p.castle & (1 << (at - g_castles))) != 0)
            {
              return -EINVAL;
            }

          p.castle |= 1 << (at - g_castles);
        }
    }

  if (!fen_gap(&s, &more) || !more)
    {
      return -EINVAL;
    }

  /* En passant: '-' or a square of the third or sixth rank */

  if (*s == '-')
    {
      s++;
    }
  else
    {
      if (s[0] < 'a' || s[0] > 'h' || (s[1] != '3' && s[1] != '6'))
        {
          return -EINVAL;
        }

      p.ep = (s[1] - '1') * 16 + (s[0] - 'a');
      s += 2;
    }

  /* The counters, both or neither */

  if (!fen_gap(&s, &more))
    {
      return -EINVAL;
    }

  if (more)
    {
      v = fen_count(&s);
      if (v < 0 || !fen_gap(&s, &more) || !more)
        {
          return -EINVAL;
        }

      p.halfmove = v;
      v = fen_count(&s);
      if (v < 0 || !fen_gap(&s, &more) || more)
        {
          return -EINVAL;
        }

      p.fullmove = v > 0 ? v : 1;
    }

  if (chess_setup(&p) < 0)
    {
      return -EINVAL;
    }

  *pos = p;
  return 0;
}

int chess_fen_write(FAR const struct chess_pos_s *pos, FAR char *buf,
                    size_t size)
{
  char text[CHESS_FEN_MAX];
  int n = 0;
  int empty;
  int rank;
  int file;
  uint8_t p;

  for (rank = 7; rank >= 0; rank--)
    {
      empty = 0;
      for (file = 0; file < 8; file++)
        {
          p = pos->board[rank * 16 + file];
          if (p == 0)
            {
              empty++;
              continue;
            }

          if (empty > 0)
            {
              text[n++] = '0' + empty;
              empty = 0;
            }

          text[n++] = g_letters[CHESS_TYPE(p)] +
                      (CHESS_SIDE(p) == CHESS_BLACK ? 'a' - 'A' : 0);
        }

      if (empty > 0)
        {
          text[n++] = '0' + empty;
        }

      if (rank > 0)
        {
          text[n++] = '/';
        }
    }

  text[n++] = ' ';
  text[n++] = pos->side == CHESS_WHITE ? 'w' : 'b';
  text[n++] = ' ';
  if (pos->castle == 0)
    {
      text[n++] = '-';
    }

  for (file = 0; file < 4; file++)
    {
      if ((pos->castle & (1 << file)) != 0)
        {
          text[n++] = g_castles[file];
        }
    }

  text[n++] = ' ';
  if (pos->ep == 0xff)
    {
      text[n++] = '-';
    }
  else
    {
      text[n++] = 'a' + (pos->ep & 7);
      text[n++] = '1' + (pos->ep >> 4);
    }

  n += snprintf(text + n, sizeof(text) - n, " %u %u",
                (unsigned)pos->halfmove, (unsigned)pos->fullmove);
  if ((size_t)n >= size)
    {
      return -ENOSPC;
    }

  memcpy(buf, text, n + 1);
  return n;
}

/****************************************************************************
 * pnut-os/src/apps/chess/chessgame.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A game of Chess (chessgame.h): its moves, repetitions, claims and
 * ends, and the game saved.  No input or output of its own: the app
 * writes the bytes to its file, at each move.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "chessgame.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A game saved, version 1, every number little-endian:
 *
 *   0  "pchs", the version (1)
 *   5  opponent, level, flags (bit 0 the owner plays Black, 1 the board
 *      flipped, 2 a start of its own), result, end, days, offer
 *  12  id (2), started (4), last (4)
 *  22  the peer's bytes, the start's FEN's bytes (0: the usual start),
 *      plies (2)
 *  26  the peer, the start's FEN (no NUL), the moves: 2 bytes each,
 *      from (bits 0-5), to (6-11), promotion (12-14: 0 none, 1 knight,
 *      2 bishop, 3 rook, 4 queen), bit 15 0
 *      then a CRC-32 (IEEE 802.3) of all before it
 */

#define SAVED_MAGIC       "pchs"
#define SAVED_VERSION     1
#define SAVED_BLACK       1
#define SAVED_FLIPPED     2
#define SAVED_CUSTOM      4
#define SAVED_PEER        26    /* Where the peer starts */

/* The draws by rule: claimed, and automatic */

#define CLAIM_REPEATS     3
#define CLAIM_HALFMOVES   100
#define AUTO_REPEATS      5
#define AUTO_HALFMOVES    150

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void game_put16(FAR uint8_t *p, uint16_t v)
{
  p[0] = v & 0xff;
  p[1] = v >> 8;
}

static void game_put32(FAR uint8_t *p, uint32_t v)
{
  game_put16(p, v & 0xffff);
  game_put16(p + 2, v >> 16);
}

static uint16_t game_get16(FAR const uint8_t *p)
{
  return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t game_get32(FAR const uint8_t *p)
{
  return game_get16(p) | (uint32_t)game_get16(p + 2) << 16;
}

static uint32_t game_crc(FAR const uint8_t *p, size_t n)
{
  uint32_t crc = 0xffffffff;
  int k;

  while (n-- > 0)
    {
      crc ^= *p++;
      for (k = 0; k < 8; k++)
        {
          crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
        }
    }

  return ~crc;
}

/* A side's win */

static uint8_t game_win(int side)
{
  return side == CHESS_WHITE ? CHESS_WHITE_WINS : CHESS_BLACK_WINS;
}

static void game_over(FAR struct chess_game_s *g, uint8_t result,
                      uint8_t end)
{
  g->result = result;
  g->end = end;
  g->meta.offer = 0;
}

/* The ends that come by themselves, after a move or at the start */

static void game_judge(FAR struct chess_game_s *g)
{
  switch (chess_state(&g->pos))
    {
      case CHESS_CHECKMATE:
        game_over(g, game_win(g->pos.side ^ 1), CHESS_END_MATE);
        return;

      case CHESS_STALEMATE:
        game_over(g, CHESS_DRAWN, CHESS_END_STALEMATE);
        return;

      default:
        break;
    }

  if (chess_game_repetitions(g) >= AUTO_REPEATS)
    {
      game_over(g, CHESS_DRAWN, CHESS_END_FIVEFOLD);
    }
  else if (g->pos.halfmove >= AUTO_HALFMOVES)
    {
      game_over(g, CHESS_DRAWN, CHESS_END_SEVENTYFIVE);
    }
  else if (chess_dead(&g->pos))
    {
      game_over(g, CHESS_DRAWN, CHESS_END_DEAD);
    }
  else if (g->plies >= CHESS_PLIES_MAX)
    {
      game_over(g, CHESS_DRAWN, CHESS_END_LENGTH);
    }
}

/* A legal move added to the game, no more */

static void game_step(FAR struct chess_game_s *g, uint16_t move)
{
  struct chess_undo_s undo;

  g->hashes[g->plies] = g->pos.hash;
  g->moves[g->plies] = move;
  chess_make(&g->pos, move, &undo);
  g->plies++;
}

/* The game's position after its first n moves */

static void game_replay(FAR struct chess_game_s *g, int n)
{
  struct chess_undo_s undo;
  int i;

  g->pos = g->start;
  for (i = 0; i < n; i++)
    {
      chess_make(&g->pos, g->moves[i], &undo);
    }

  g->plies = n;
}

/* A claim the position now allows */

static enum chess_claim_e game_claim(FAR const struct chess_game_s *g)
{
  if (chess_game_repetitions(g) >= CLAIM_REPEATS)
    {
      return CHESS_CLAIM_REPETITION;
    }

  return g->pos.halfmove >= CLAIM_HALFMOVES ? CHESS_CLAIM_FIFTY :
                                              CHESS_CLAIM_NONE;
}

/* Whether a game's meta and result are ones a saved game may hold:
 * saving and loading ask the same, so that what is saved loads
 */

static bool game_meta_ok(FAR const struct chess_meta_s *meta,
                         uint8_t result, uint8_t end)
{
  if (meta->opponent == CHESS_VS_PHONE)
    {
      if (meta->level < 1 || meta->level > 8 || meta->days != 0 ||
          meta->id != 0 || meta->npeer != 0)
        {
          return false;
        }
    }
  else if (meta->opponent != CHESS_VS_LORA || meta->level != 0)
    {
      return false;
    }

  return meta->colour <= CHESS_BLACK && meta->npeer <= CHESS_PEER_MAX &&
         meta->offer <= 2 && result <= CHESS_DRAWN &&
         end < CHESS_END_COUNT &&
         (result == CHESS_ONGOING) == (end == CHESS_END_NONE) &&
         (meta->offer == 0 || result == CHESS_ONGOING);
}

/* Whether an end saved by word fits the game the moves made */

static bool game_fits(FAR struct chess_game_s *g, uint8_t result,
                      uint8_t end)
{
  switch (end)
    {
      case CHESS_END_NONE:
        return true;

      case CHESS_END_RESIGNED:
        return result != CHESS_DRAWN;

      case CHESS_END_AGREED:
        return result == CHESS_DRAWN;

      case CHESS_END_REPETITION:
        return result == CHESS_DRAWN &&
               chess_game_repetitions(g) >= CLAIM_REPEATS;

      case CHESS_END_FIFTY:
        return result == CHESS_DRAWN &&
               g->pos.halfmove >= CLAIM_HALFMOVES;

      case CHESS_END_TIME:
        return result != CHESS_DRAWN &&
               chess_can_mate(&g->pos, result == CHESS_WHITE_WINS ?
                              CHESS_WHITE : CHESS_BLACK);

      case CHESS_END_TIME_DRAWN:
        return result == CHESS_DRAWN &&
               (!chess_can_mate(&g->pos, CHESS_WHITE) ||
                !chess_can_mate(&g->pos, CHESS_BLACK));

      default:
        return false;
    }
}

/* A saved game's header: its sizes, values in range, the CRC; the bytes of
 * its start's FEN, after its peer's (0: the usual start).  -ENOTSUP for a
 * later version's, whose layout, its CRC's place too, is not known.
 */

static int game_head(FAR struct chess_saved_s *s, FAR const uint8_t *buf,
                     size_t len, FAR size_t *nfen)
{
  FAR struct chess_meta_s *meta = &s->meta;
  uint8_t flags;

  if (len > 4 && memcmp(buf, SAVED_MAGIC, 4) == 0 &&
      buf[4] > SAVED_VERSION)
    {
      return -ENOTSUP;
    }

  if (len < CHESS_SAVED_FIXED || memcmp(buf, SAVED_MAGIC, 4) != 0 ||
      buf[4] != SAVED_VERSION)
    {
      return -EINVAL;
    }

  memset(s, 0, sizeof(*s));
  meta->opponent = buf[5];
  meta->level = buf[6];
  flags = buf[7];
  s->result = buf[8];
  s->end = buf[9];
  meta->days = buf[10];
  meta->offer = buf[11];
  meta->id = game_get16(buf + 12);
  meta->started = game_get32(buf + 14);
  meta->last = game_get32(buf + 18);
  meta->npeer = buf[22];
  *nfen = buf[23];
  s->plies = game_get16(buf + 24);
  meta->colour = (flags & SAVED_BLACK) != 0 ? CHESS_BLACK : CHESS_WHITE;
  meta->flipped = (flags & SAVED_FLIPPED) != 0;

  if (!game_meta_ok(meta, s->result, s->end) ||
      (flags & ~(SAVED_BLACK | SAVED_FLIPPED | SAVED_CUSTOM)) != 0 ||
      *nfen >= CHESS_FEN_MAX ||
      ((flags & SAVED_CUSTOM) != 0) != (*nfen > 0) ||
      s->plies > CHESS_PLIES_MAX ||
      len != CHESS_SAVED_FIXED + meta->npeer + *nfen + 2 * s->plies ||
      game_get32(buf + len - 4) != game_crc(buf, len - 4))
    {
      return -EINVAL;
    }

  memcpy(meta->peer, buf + SAVED_PEER, meta->npeer);
  return 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void chess_game_new(FAR struct chess_game_s *g)
{
  memset(&g->meta, 0, sizeof(g->meta));
  chess_start(&g->start);
  g->pos = g->start;
  g->custom = false;
  g->result = CHESS_ONGOING;
  g->end = CHESS_END_NONE;
  g->plies = 0;
}

int chess_game_new_fen(FAR struct chess_game_s *g, FAR const char *fen)
{
  struct chess_pos_s pos;

  if (chess_fen_read(&pos, fen) < 0)
    {
      return -EINVAL;
    }

  chess_game_new(g);
  g->start = pos;
  g->pos = pos;
  g->custom = true;
  game_judge(g);
  return 0;
}

int chess_game_play(FAR struct chess_game_s *g, uint16_t move)
{
  if (g->result != CHESS_ONGOING)
    {
      return -EPERM;
    }

  if (g->plies >= CHESS_PLIES_MAX || !chess_is_legal(&g->pos, move))
    {
      return -EINVAL;
    }

  /* A move declines the other side's offer */

  if (g->meta.offer != 0 && g->meta.offer != g->pos.side + 1)
    {
      g->meta.offer = 0;
    }

  game_step(g, move);
  game_judge(g);
  return 0;
}

int chess_game_undo(FAR struct chess_game_s *g)
{
  if (g->plies == 0)
    {
      return -ENOENT;
    }

  if (g->end >= CHESS_END_RESIGNED)
    {
      return -EPERM;
    }

  game_replay(g, g->plies - 1);
  g->result = CHESS_ONGOING;
  g->end = CHESS_END_NONE;
  g->meta.offer = 0;
  return 0;
}

int chess_game_repetitions(FAR const struct chess_game_s *g)
{
  int first = g->plies - g->pos.halfmove;
  int count = 1;
  int i;

  for (i = g->plies - 2; i >= 0 && i >= first; i -= 2)
    {
      count += g->hashes[i] == g->pos.hash;
    }

  return count;
}

enum chess_claim_e chess_game_claim_allowed(FAR struct chess_game_s *g)
{
  return g->result == CHESS_ONGOING ? game_claim(g) : CHESS_CLAIM_NONE;
}

enum chess_claim_e chess_game_claim_with(FAR struct chess_game_s *g,
                                         uint16_t move)
{
  struct chess_undo_s undo;
  enum chess_claim_e claim = CHESS_CLAIM_NONE;

  if (g->result != CHESS_ONGOING || g->plies >= CHESS_PLIES_MAX ||
      !chess_is_legal(&g->pos, move))
    {
      return CHESS_CLAIM_NONE;
    }

  /* The move tried: one that mates or stalemates ends the game itself */

  g->hashes[g->plies] = g->pos.hash;
  chess_make(&g->pos, move, &undo);
  g->plies++;
  if (chess_state(&g->pos) == CHESS_PLAYING)
    {
      claim = game_claim(g);
    }

  g->plies--;
  chess_unmake(&g->pos, &undo);
  return claim;
}

int chess_game_claim(FAR struct chess_game_s *g, uint16_t move)
{
  enum chess_claim_e claim;

  claim = move == CHESS_NOMOVE ? chess_game_claim_allowed(g) :
                                 chess_game_claim_with(g, move);
  if (claim == CHESS_CLAIM_NONE)
    {
      return -EPERM;
    }

  /* The move (legal: the claim says so) played first; an end it makes
   * by itself stands
   */

  if (move != CHESS_NOMOVE)
    {
      chess_game_play(g, move);
      if (g->result != CHESS_ONGOING)
        {
          return 0;
        }
    }

  game_over(g, CHESS_DRAWN, claim == CHESS_CLAIM_REPETITION ?
            CHESS_END_REPETITION : CHESS_END_FIFTY);
  return 0;
}

int chess_game_resign(FAR struct chess_game_s *g, int side)
{
  if (g->result != CHESS_ONGOING)
    {
      return -EPERM;
    }

  game_over(g, game_win(side ^ 1), CHESS_END_RESIGNED);
  return 0;
}

int chess_game_agree(FAR struct chess_game_s *g)
{
  if (g->result != CHESS_ONGOING)
    {
      return -EPERM;
    }

  game_over(g, CHESS_DRAWN, CHESS_END_AGREED);
  return 0;
}

int chess_game_time_out(FAR struct chess_game_s *g, int side)
{
  if (g->result != CHESS_ONGOING)
    {
      return -EPERM;
    }

  if (chess_can_mate(&g->pos, side ^ 1))
    {
      game_over(g, game_win(side ^ 1), CHESS_END_TIME);
    }
  else
    {
      game_over(g, CHESS_DRAWN, CHESS_END_TIME_DRAWN);
    }

  return 0;
}

int chess_game_offer(FAR struct chess_game_s *g, int side)
{
  if (g->result != CHESS_ONGOING)
    {
      return -EPERM;
    }

  g->meta.offer = (side & 1) + 1;
  return 0;
}

size_t chess_game_saved_size(FAR const struct chess_game_s *g)
{
  char fen[CHESS_FEN_MAX];
  size_t nfen = 0;

  if (!game_meta_ok(&g->meta, g->result, g->end))
    {
      return 0;
    }

  if (g->custom)
    {
      nfen = chess_fen_write(&g->start, fen, sizeof(fen));
    }

  return CHESS_SAVED_FIXED + g->meta.npeer + nfen + 2 * g->plies;
}

int chess_game_save(FAR const struct chess_game_s *g, FAR uint8_t *buf,
                    size_t size)
{
  char fen[CHESS_FEN_MAX];
  uint8_t npeer = g->meta.npeer;
  size_t nfen = 0;
  size_t need;
  FAR uint8_t *p;
  int i;

  if (!game_meta_ok(&g->meta, g->result, g->end))
    {
      return -EINVAL;
    }

  if (g->custom)
    {
      nfen = chess_fen_write(&g->start, fen, sizeof(fen));
    }

  need = CHESS_SAVED_FIXED + npeer + nfen + 2 * g->plies;
  if (size < need)
    {
      return -ENOSPC;
    }

  memcpy(buf, SAVED_MAGIC, 4);
  buf[4] = SAVED_VERSION;
  buf[5] = g->meta.opponent;
  buf[6] = g->meta.level;
  buf[7] = (g->meta.colour == CHESS_BLACK ? SAVED_BLACK : 0) |
           (g->meta.flipped ? SAVED_FLIPPED : 0) |
           (g->custom ? SAVED_CUSTOM : 0);
  buf[8] = g->result;
  buf[9] = g->end;
  buf[10] = g->meta.days;
  buf[11] = g->meta.offer;
  game_put16(buf + 12, g->meta.id);
  game_put32(buf + 14, g->meta.started);
  game_put32(buf + 18, g->meta.last);
  buf[22] = npeer;
  buf[23] = nfen;
  game_put16(buf + 24, g->plies);
  p = buf + SAVED_PEER;
  memcpy(p, g->meta.peer, npeer);
  p += npeer;
  memcpy(p, fen, nfen);
  p += nfen;
  for (i = 0; i < g->plies; i++)
    {
      uint16_t m = g->moves[i];
      int promo = chess_promotion(m);

      game_put16(p, CHESS_FROM(m) | CHESS_TO(m) << 6 |
                 (promo != 0 ? promo - CHESS_KNIGHT + 1 : 0) << 12);
      p += 2;
    }

  game_put32(p, game_crc(buf, p - buf));
  return need;
}

int chess_game_peek(FAR struct chess_saved_s *s, FAR const uint8_t *buf,
                    size_t len)
{
  char fen[CHESS_FEN_MAX];
  struct chess_pos_s start;
  FAR const uint8_t *p;
  size_t nfen;
  int ret;

  ret = game_head(s, buf, len, &nfen);
  if (ret < 0)
    {
      return ret;
    }

  s->side = CHESS_WHITE;
  s->move = 1;
  if (nfen > 0)
    {
      p = buf + SAVED_PEER + s->meta.npeer;
      memcpy(fen, p, nfen);
      fen[nfen] = '\0';
      if (chess_fen_read(&start, fen) < 0)
        {
          return -EINVAL;
        }

      s->side = start.side;
      s->move = start.fullmove;
    }

  /* A move is counted once Black has made his */

  s->move += (s->plies + (s->side == CHESS_BLACK)) / 2;
  s->side ^= s->plies & 1;
  return 0;
}

int chess_game_load(FAR struct chess_game_s *g, FAR const uint8_t *buf,
                    size_t len)
{
  struct chess_saved_s s;
  char fen[CHESS_FEN_MAX];
  char again[CHESS_FEN_MAX];
  FAR const uint8_t *p;
  size_t nfen;
  int ret;
  int i;

  ret = game_head(&s, buf, len, &nfen);
  if (ret < 0)
    {
      goto bad;
    }

  ret = -EINVAL;

  p = buf + SAVED_PEER + s.meta.npeer;

  /* The start (its FEN as Chess writes it, so that the bytes saved
   * again are these), then every move played again as it was
   */

  if (nfen > 0)
    {
      memcpy(fen, p, nfen);
      fen[nfen] = '\0';
      p += nfen;
      if (chess_game_new_fen(g, fen) < 0 ||
          chess_fen_write(&g->start, again, sizeof(again)) != (int)nfen ||
          memcmp(again, fen, nfen) != 0)
        {
          goto bad;
        }
    }
  else
    {
      chess_game_new(g);
    }

  for (i = 0; i < s.plies; i++, p += 2)
    {
      uint16_t v = game_get16(p);
      int promo = (v >> 12) & 7;
      uint16_t m;

      if ((v & 0x8000) != 0 || promo > 4)
        {
          goto bad;
        }

      promo = promo != 0 ? CHESS_KNIGHT + promo - 1 : 0;
      m = chess_find(&g->pos, v & 63, (v >> 6) & 63, promo);
      if (m == CHESS_NOMOVE || chess_promotion(m) != promo ||
          chess_game_play(g, m) < 0)
        {
          goto bad;
        }
    }

  /* The end as the moves make it; an end by word only on a game they
   * leave going, and only one that fits it
   */

  if (s.end != CHESS_END_NONE && s.end < CHESS_END_RESIGNED)
    {
      if (g->end != s.end || g->result != s.result)
        {
          goto bad;
        }
    }
  else if (g->result != CHESS_ONGOING || !game_fits(g, s.result, s.end))
    {
      goto bad;
    }

  g->result = s.result;
  g->end = s.end;
  g->meta = s.meta;
  return 0;

bad:
  chess_game_new(g);
  return ret;
}

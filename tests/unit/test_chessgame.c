/****************************************************************************
 * pnut-os/tests/unit/test_chessgame.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A game of Chess (chessgame.c): moves played and taken back; the ends
 * that come by themselves (mate, stalemate, fivefold, 75 moves, a dead
 * position, the length) and those by word (resigned, agreed, claimed,
 * out of time); repetitions as the rules count them; a draw offered and
 * lapsing; and the game saved and loaded: every kind of game the same
 * after, every byte corrupted, every length cut, and bytes changed with
 * their CRC made right again, none taken for a game unless it is one.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <cmocka.h>

#include "chessgame.h"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct chess_game_s g_game;
static struct chess_game_s g_back;
static uint8_t g_buf[CHESS_SAVED_MAX];
static uint8_t g_bad[CHESS_SAVED_MAX];
static uint8_t g_again[CHESS_SAVED_MAX];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Moves played, as typed, each legal */

static void play(FAR struct chess_game_s *g, FAR const char *moves)
{
  char one[16];
  FAR const char *s = moves;
  size_t n;

  while (*s != '\0')
    {
      n = strcspn(s, " ");
      memcpy(one, s, n);
      one[n] = '\0';
      if (chess_game_play(g, chess_parse(&g->pos, one)) != 0)
        {
          fail_msg("%s", one);
        }

      s += n;
      s += *s == ' ';
    }
}

static void game_fen(FAR struct chess_game_s *g, FAR const char *fen)
{
  assert_int_equal(chess_game_new_fen(g, fen), 0);
  g->meta.level = 3;
}

static void game_start(FAR struct chess_game_s *g)
{
  chess_game_new(g);
  g->meta.level = 3;
}

static uint32_t crc(FAR const uint8_t *p, size_t n)
{
  uint32_t c = 0xffffffff;
  int k;

  while (n-- > 0)
    {
      c ^= *p++;
      for (k = 0; k < 8; k++)
        {
          c = c & 1 ? (c >> 1) ^ 0xedb88320u : c >> 1;
        }
    }

  return ~c;
}

static void crc_fix(FAR uint8_t *p, size_t n)
{
  uint32_t c = crc(p, n - 4);

  p[n - 4] = c;
  p[n - 3] = c >> 8;
  p[n - 2] = c >> 16;
  p[n - 1] = c >> 24;
}

/* A game saved and loaded: the same game, the same bytes again; and
 * every corruption of its bytes refused or loaded as a game that saves
 * the same again; a later version told apart, whatever else it holds.  Its
 * size.
 */

static int round_trip(FAR const struct chess_game_s *g)
{
  int saved = chess_game_save(g, g_buf, sizeof(g_buf));
  struct chess_saved_s peek;
  size_t n;
  size_t i;
  size_t k;
  int want;

  assert_true(saved > 0);
  n = saved;
  assert_int_equal(n, chess_game_saved_size(g));
  assert_int_equal(chess_game_save(g, g_buf, n - 1), -ENOSPC);
  assert_int_equal(chess_game_load(&g_back, g_buf, n), 0);
  assert_memory_equal(&g_back.pos, &g->pos, sizeof(g->pos));
  assert_memory_equal(&g_back.start, &g->start, sizeof(g->start));
  assert_memory_equal(&g_back.meta, &g->meta, sizeof(g->meta));
  assert_memory_equal(g_back.moves, g->moves, 2 * g->plies);
  assert_memory_equal(g_back.hashes, g->hashes, 8 * g->plies);
  assert_int_equal(g_back.plies, g->plies);
  assert_int_equal(g_back.result, g->result);
  assert_int_equal(g_back.end, g->end);
  assert_int_equal(g_back.custom, g->custom);
  assert_int_equal(chess_game_save(&g_back, g_again, sizeof(g_again)), n);
  assert_memory_equal(g_again, g_buf, n);

  /* The header alone says the same */

  assert_int_equal(chess_game_peek(&peek, g_buf, n), 0);
  assert_memory_equal(&peek.meta, &g->meta, sizeof(g->meta));
  assert_int_equal(peek.result, g->result);
  assert_int_equal(peek.end, g->end);
  assert_int_equal(peek.plies, g->plies);
  assert_int_equal(peek.side, g->pos.side);
  assert_int_equal(peek.move, g->pos.fullmove);

  /* Each byte changed, each length cut or grown: refused, the game a new
   * one
   */

  for (i = 0; i < n; i++)
    {
      static const uint8_t flips[] =
      {
        0x01, 0x10, 0x80, 0xff
      };

      for (k = 0; k < sizeof(flips); k++)
        {
          memcpy(g_bad, g_buf, n);
          g_bad[i] ^= flips[k];
          want = i == 4 && g_bad[i] > 1 ? -ENOTSUP : -EINVAL;
          assert_int_equal(chess_game_load(&g_back, g_bad, n), want);
          assert_int_equal(chess_game_peek(&peek, g_bad, n), want);
          assert_int_equal(g_back.plies, 0);
          assert_int_equal(g_back.result, CHESS_ONGOING);
        }
    }

  for (i = 0; i < n; i++)
    {
      assert_int_equal(chess_game_load(&g_back, g_buf, i), -EINVAL);
      assert_int_equal(chess_game_peek(&peek, g_buf, i), -EINVAL);
      memcpy(g_bad, g_buf, n);
      g_bad[4] = 2;
      assert_int_equal(chess_game_peek(&peek, g_bad, i),
                       i > 4 ? -ENOTSUP : -EINVAL);
    }

  memcpy(g_bad, g_buf, n);
  g_bad[n] = 0;
  assert_int_equal(chess_game_load(&g_back, g_bad, n + 1), -EINVAL);

  /* Each byte any value, the CRC made right: what loads is a game, and
   * saves as these bytes
   */

  for (i = 0; i < n - 4; i++)
    {
      for (k = 0; k < 256; k += 7)
        {
          memcpy(g_bad, g_buf, n);
          g_bad[i] = k;
          crc_fix(g_bad, n);
          if (chess_game_load(&g_back, g_bad, n) == 0)
            {
              assert_int_equal(chess_game_peek(&peek, g_bad, n), 0);
              assert_int_equal(chess_game_save(&g_back, g_again,
                                               sizeof(g_again)), n);
              assert_memory_equal(g_again, g_bad, n);
            }
          else
            {
              assert_int_equal(g_back.plies, 0);
            }
        }
    }

  return n;
}

/****************************************************************************
 * Tests
 ****************************************************************************/

static void test_chessgame_play(FAR void **state)
{
  struct chess_pos_s pos;
  uint16_t e4;

  game_start(&g_game);
  e4 = chess_parse(&g_game.pos, "e4");
  assert_int_equal(chess_game_play(&g_game, CHESS_MOVE(12, 36, 0)),
                   -EINVAL);
  assert_int_equal(chess_game_play(&g_game, CHESS_NOMOVE), -EINVAL);
  assert_int_equal(chess_game_play(&g_game, e4), 0);
  assert_int_equal(g_game.plies, 1);
  assert_int_equal(g_game.moves[0], e4);
  chess_start(&pos);
  assert_true(g_game.hashes[0] == pos.hash);
  assert_int_equal(chess_game_play(&g_game, e4), -EINVAL);

  /* Taken back: the start again, bit for bit */

  assert_int_equal(chess_game_undo(&g_game), 0);
  assert_memory_equal(&g_game.pos, &pos, sizeof(pos));
  assert_int_equal(chess_game_undo(&g_game), -ENOENT);
}

static void test_chessgame_mate(FAR void **state)
{
  game_start(&g_game);
  play(&g_game, "f3 e5 g4 Qh4#");
  assert_int_equal(g_game.result, CHESS_BLACK_WINS);
  assert_int_equal(g_game.end, CHESS_END_MATE);
  assert_int_equal(chess_game_play(&g_game, chess_parse(&g_game.pos,
                                                        "Kf2")), -EPERM);
  assert_int_equal(chess_game_claim_allowed(&g_game), CHESS_CLAIM_NONE);
  assert_int_equal(chess_game_resign(&g_game, CHESS_WHITE), -EPERM);
  round_trip(&g_game);

  /* Undone with the move that made it */

  assert_int_equal(chess_game_undo(&g_game), 0);
  assert_int_equal(g_game.result, CHESS_ONGOING);
  assert_int_equal(g_game.end, CHESS_END_NONE);
  assert_int_equal(g_game.plies, 3);

  /* Stalemate */

  game_fen(&g_game, "7k/5Q2/5K2/8/8/8/8/8 w - - 0 1");
  play(&g_game, "Kg6");
  assert_int_equal(g_game.result, CHESS_DRAWN);
  assert_int_equal(g_game.end, CHESS_END_STALEMATE);
  round_trip(&g_game);
}

/* Repetition: the start a third time after eight plies, claimed with
 * the move or after it; a fifth time, drawn by itself.  Castling rights
 * lost make a position another.
 */

static void test_chessgame_repetition(FAR void **state)
{
  uint16_t ng8;

  game_start(&g_game);
  play(&g_game, "Nf3 Nf6 Ng1 Ng8 Nf3 Nf6 Ng1");
  assert_int_equal(chess_game_repetitions(&g_game), 2);
  assert_int_equal(chess_game_claim_allowed(&g_game), CHESS_CLAIM_NONE);
  assert_int_equal(chess_game_claim(&g_game, CHESS_NOMOVE), -EPERM);
  ng8 = chess_parse(&g_game.pos, "Ng8");
  assert_int_equal(chess_game_claim_with(&g_game, ng8),
                   CHESS_CLAIM_REPETITION);
  assert_int_equal(chess_game_claim_with(&g_game,
                                         chess_parse(&g_game.pos, "Nh6")),
                   CHESS_CLAIM_NONE);
  assert_int_equal(g_game.plies, 7);

  /* Claimed with the move: played, then drawn */

  g_back = g_game;
  assert_int_equal(chess_game_claim(&g_back, ng8), 0);
  assert_int_equal(g_back.plies, 8);
  assert_int_equal(g_back.result, CHESS_DRAWN);
  assert_int_equal(g_back.end, CHESS_END_REPETITION);
  assert_int_equal(chess_game_undo(&g_back), -EPERM);

  /* Or not claimed: the game goes on to the fifth time */

  play(&g_game, "Ng8");
  assert_int_equal(chess_game_repetitions(&g_game), 3);
  assert_int_equal(chess_game_claim_allowed(&g_game),
                   CHESS_CLAIM_REPETITION);
  play(&g_game, "Nf3 Nf6 Ng1 Ng8");
  assert_int_equal(chess_game_repetitions(&g_game), 4);
  assert_int_equal(g_game.result, CHESS_ONGOING);
  round_trip(&g_game);
  play(&g_game, "Nf3 Nf6 Ng1 Ng8");
  assert_int_equal(g_game.result, CHESS_DRAWN);
  assert_int_equal(g_game.end, CHESS_END_FIVEFOLD);
  round_trip(&g_game);
  assert_int_equal(chess_game_undo(&g_game), 0);
  assert_int_equal(g_game.result, CHESS_ONGOING);

  /* Claimed now, saved, loaded */

  assert_int_equal(chess_game_claim(&g_game, CHESS_NOMOVE), 0);
  assert_int_equal(g_game.end, CHESS_END_REPETITION);
  round_trip(&g_game);

  /* The kings out and back: the rights are gone, another position */

  game_fen(&g_game, "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1");
  play(&g_game, "Ke2 Ke7 Ke1 Ke8");
  assert_int_equal(chess_game_repetitions(&g_game), 1);
  play(&g_game, "Ke2 Ke7 Ke1 Ke8");
  assert_int_equal(chess_game_repetitions(&g_game), 2);

  /* A pawn passed that could be taken en passant: not the position the
   * kings come back to
   */

  game_fen(&g_game, "4k3/3p4/8/4P3/8/8/8/4K3 b - - 0 1");
  play(&g_game, "d5 Ke2 Ke7 Ke1 Ke8");
  assert_int_equal(chess_game_repetitions(&g_game), 1);
  play(&g_game, "Ke2 Ke7 Ke1 Ke8");
  assert_int_equal(chess_game_repetitions(&g_game), 2);
}

static void test_chessgame_fifty(FAR void **state)
{
  uint16_t ra2;

  /* 50 moves: claimed with the move that completes them, or after */

  game_fen(&g_game, "4k3/8/8/8/8/8/8/R3K3 w - - 99 80");
  assert_int_equal(chess_game_claim_allowed(&g_game), CHESS_CLAIM_NONE);
  ra2 = chess_parse(&g_game.pos, "Ra2");
  assert_int_equal(chess_game_claim_with(&g_game, ra2), CHESS_CLAIM_FIFTY);
  play(&g_game, "Ra2");
  assert_int_equal(chess_game_claim_allowed(&g_game), CHESS_CLAIM_FIFTY);
  assert_int_equal(chess_game_claim(&g_game, CHESS_NOMOVE), 0);
  assert_int_equal(g_game.result, CHESS_DRAWN);
  assert_int_equal(g_game.end, CHESS_END_FIFTY);
  round_trip(&g_game);

  /* 75 by itself, unless the move mates */

  game_fen(&g_game, "k7/8/1K6/8/8/8/8/7R w - - 149 100");
  play(&g_game, "Rh2");
  assert_int_equal(g_game.result, CHESS_DRAWN);
  assert_int_equal(g_game.end, CHESS_END_SEVENTYFIVE);
  round_trip(&g_game);

  /* No claim with a move that mates: the mate stands */

  game_fen(&g_game, "7k/8/5KQ1/8/8/8/8/8 w - - 99 80");
  ra2 = chess_parse(&g_game.pos, "Qg7");
  assert_int_equal(chess_game_claim_with(&g_game, ra2), CHESS_CLAIM_NONE);
  assert_int_equal(chess_game_claim(&g_game, ra2), -EPERM);
  assert_int_equal(g_game.plies, 0);
  game_fen(&g_game, "k7/8/1K6/8/8/8/8/7R w - - 149 100");
  play(&g_game, "Rh8#");
  assert_int_equal(g_game.result, CHESS_WHITE_WINS);
  assert_int_equal(g_game.end, CHESS_END_MATE);
  round_trip(&g_game);
}

static void test_chessgame_dead(FAR void **state)
{
  game_fen(&g_game, "4k3/8/8/8/8/8/3q4/4K3 w - - 0 1");
  play(&g_game, "Kxd2");
  assert_int_equal(g_game.result, CHESS_DRAWN);
  assert_int_equal(g_game.end, CHESS_END_DEAD);
  round_trip(&g_game);

  /* A dead start ends before a move */

  assert_int_equal(chess_game_new_fen(&g_game,
                                      "4k3/8/8/8/8/8/8/4K1N1 w - - 0 1"), 0);
  assert_int_equal(g_game.end, CHESS_END_DEAD);
  assert_int_equal(chess_game_new_fen(&g_game, "4k3/8/8/8/8/8/8/4K3 w"),
                   -EINVAL);
  assert_int_equal(g_game.end, CHESS_END_DEAD);

  /* The length: CHESS_PLIES_MAX plies, the last of them played */

  game_start(&g_game);
  g_game.plies = CHESS_PLIES_MAX - 1;
  play(&g_game, "e4");
  assert_int_equal(g_game.result, CHESS_DRAWN);
  assert_int_equal(g_game.end, CHESS_END_LENGTH);
}

static void test_chessgame_word(FAR void **state)
{
  /* Resigned; agreed; out of time, won or drawn by what is left */

  game_start(&g_game);
  play(&g_game, "e4");
  assert_int_equal(chess_game_resign(&g_game, CHESS_BLACK), 0);
  assert_int_equal(g_game.result, CHESS_WHITE_WINS);
  assert_int_equal(g_game.end, CHESS_END_RESIGNED);
  assert_int_equal(chess_game_agree(&g_game), -EPERM);
  round_trip(&g_game);

  game_start(&g_game);
  assert_int_equal(chess_game_agree(&g_game), 0);
  assert_int_equal(g_game.result, CHESS_DRAWN);
  assert_int_equal(g_game.end, CHESS_END_AGREED);
  round_trip(&g_game);

  game_fen(&g_game, "4k3/8/8/8/8/8/8/R3K3 b - - 0 1");
  assert_int_equal(chess_game_time_out(&g_game, CHESS_BLACK), 0);
  assert_int_equal(g_game.result, CHESS_WHITE_WINS);
  assert_int_equal(g_game.end, CHESS_END_TIME);
  round_trip(&g_game);
  game_fen(&g_game, "4k3/8/8/8/8/8/8/R3K3 b - - 0 1");
  assert_int_equal(chess_game_time_out(&g_game, CHESS_WHITE), 0);
  assert_int_equal(g_game.result, CHESS_DRAWN);
  assert_int_equal(g_game.end, CHESS_END_TIME_DRAWN);
  round_trip(&g_game);
  assert_int_equal(chess_game_time_out(&g_game, CHESS_WHITE), -EPERM);

  /* A knight cannot mate against a queen alone, but can against a rook */

  game_fen(&g_game, "3qk3/8/8/8/8/8/8/4KN2 w - - 0 1");
  assert_int_equal(chess_game_time_out(&g_game, CHESS_BLACK), 0);
  assert_int_equal(g_game.result, CHESS_DRAWN);
  assert_int_equal(g_game.end, CHESS_END_TIME_DRAWN);
  round_trip(&g_game);
  game_fen(&g_game, "3rk3/8/8/8/8/8/8/4KN2 w - - 0 1");
  assert_int_equal(chess_game_time_out(&g_game, CHESS_BLACK), 0);
  assert_int_equal(g_game.result, CHESS_WHITE_WINS);
  assert_int_equal(g_game.end, CHESS_END_TIME);

  /* A draw offered: kept through the offerer's move, lapsing with the
   * other side's
   */

  game_start(&g_game);
  assert_int_equal(chess_game_offer(&g_game, CHESS_WHITE), 0);
  play(&g_game, "e4");
  assert_int_equal(g_game.meta.offer, 1);
  round_trip(&g_game);
  play(&g_game, "e5");
  assert_int_equal(g_game.meta.offer, 0);
  assert_int_equal(chess_game_offer(&g_game, CHESS_WHITE), 0);
  assert_int_equal(chess_game_agree(&g_game), 0);
  assert_int_equal(g_game.meta.offer, 0);
  assert_int_equal(chess_game_offer(&g_game, CHESS_WHITE), -EPERM);
}

/* Games of every kind saved and loaded */

static void test_chessgame_saved(FAR void **state)
{
  static const uint8_t made_up[] =
  {
    0x4b, 0x51, 0x41, 0x9a, 0x01, 0xfe
  };

  int n;

  /* A new game: the fixed bytes alone */

  game_start(&g_game);
  n = round_trip(&g_game);
  assert_int_equal(n, CHESS_SAVED_FIXED);
  assert_memory_equal(g_buf, "pchs\x01", 5);

  /* Over LoRa, as Black, the board turned, a start of its own, with
   * promotions and castling
   */

  game_fen(&g_game, "r3k3/1P6/8/8/8/8/1p6/4K2R w Kq - 0 30");
  g_game.meta.opponent = CHESS_VS_LORA;
  g_game.meta.level = 0;
  g_game.meta.colour = CHESS_BLACK;
  g_game.meta.flipped = true;
  g_game.meta.days = 3;
  g_game.meta.id = 0xbeef;
  g_game.meta.started = 1797000000;
  g_game.meta.last = 1797003600;
  g_game.meta.npeer = sizeof(made_up);
  memcpy(g_game.meta.peer, made_up, sizeof(made_up));
  play(&g_game, "O-O b1=N bxa8=R+ Kd7 Rf7+");
  assert_int_equal(round_trip(&g_game),
                   CHESS_SAVED_FIXED + sizeof(made_up) +
                   strlen("r3k3/1P6/8/8/8/8/1p6/4K2R w Kq - 0 30") + 10);

  /* Black to move first: the number goes up after his move */

  game_fen(&g_game, "4k3/3p4/8/4P3/8/8/8/4K3 b - - 0 7");
  round_trip(&g_game);
  play(&g_game, "d5");
  round_trip(&g_game);
  play(&g_game, "exd6 Kd7");
  round_trip(&g_game);

  /* Random moves, 40 plies of them, corrupted as the rest */

  game_start(&g_game);
  srand(2212);
  while (g_game.result == CHESS_ONGOING && g_game.plies < 40)
    {
      struct chess_moves_s moves;

      chess_legal(&g_game.pos, &moves);
      assert_int_equal(chess_game_play(&g_game,
                                       moves.move[rand() % moves.n]), 0);
    }

  round_trip(&g_game);

  /* A long game: random moves to its end, or 300 plies */

  game_start(&g_game);
  srand(1222);
  while (g_game.result == CHESS_ONGOING && g_game.plies < 300)
    {
      struct chess_moves_s moves;

      chess_legal(&g_game.pos, &moves);
      assert_int_equal(chess_game_play(&g_game,
                                       moves.move[rand() % moves.n]), 0);
    }

  n = chess_game_save(&g_game, g_buf, sizeof(g_buf));
  assert_int_equal(n, CHESS_SAVED_FIXED + 2 * g_game.plies);
  assert_int_equal(chess_game_load(&g_back, g_buf, n), 0);
  assert_memory_equal(&g_back.pos, &g_game.pos, sizeof(g_game.pos));
}

/* What saving refuses is what loading would: a phone game without its
 * level or with LoRa's fields, a LoRa game with a level, too long a
 * peer, an offer after the end
 */

static void test_chessgame_unsaved(FAR void **state)
{
  game_start(&g_game);
  g_game.meta.level = 0;
  assert_int_equal(chess_game_save(&g_game, g_buf, sizeof(g_buf)),
                   -EINVAL);
  assert_int_equal(chess_game_saved_size(&g_game), 0);
  g_game.meta.level = 9;
  assert_int_equal(chess_game_save(&g_game, g_buf, sizeof(g_buf)),
                   -EINVAL);
  g_game.meta.level = 8;
  g_game.meta.days = 1;
  assert_int_equal(chess_game_save(&g_game, g_buf, sizeof(g_buf)),
                   -EINVAL);
  g_game.meta.days = 0;
  g_game.meta.colour = 2;
  assert_int_equal(chess_game_save(&g_game, g_buf, sizeof(g_buf)),
                   -EINVAL);
  g_game.meta.colour = CHESS_BLACK;
  round_trip(&g_game);

  g_game.meta.opponent = CHESS_VS_LORA;
  assert_int_equal(chess_game_save(&g_game, g_buf, sizeof(g_buf)),
                   -EINVAL);
  g_game.meta.level = 0;
  g_game.meta.npeer = CHESS_PEER_MAX + 1;
  assert_int_equal(chess_game_save(&g_game, g_buf, sizeof(g_buf)),
                   -EINVAL);
  g_game.meta.npeer = CHESS_PEER_MAX;
  memset(g_game.meta.peer, 0x5a, CHESS_PEER_MAX);
  round_trip(&g_game);
  g_game.meta.opponent = 2;
  assert_int_equal(chess_game_save(&g_game, g_buf, sizeof(g_buf)),
                   -EINVAL);

  game_start(&g_game);
  chess_game_agree(&g_game);
  g_game.meta.offer = 1;
  assert_int_equal(chess_game_save(&g_game, g_buf, sizeof(g_buf)),
                   -EINVAL);
}

/* Bytes that pass the CRC but are no game */

static void test_chessgame_refused(FAR void **state)
{
  int n;

  game_start(&g_game);
  play(&g_game, "e4 e5");
  n = chess_game_save(&g_game, g_buf, sizeof(g_buf));

  /* A move that is not legal: e4 again */

  memcpy(g_bad, g_buf, n);
  g_bad[CHESS_SAVED_FIXED - 4 + 2] = g_bad[CHESS_SAVED_FIXED - 4];
  g_bad[CHESS_SAVED_FIXED - 4 + 3] = g_bad[CHESS_SAVED_FIXED - 4 + 1];
  crc_fix(g_bad, n);
  assert_int_equal(chess_game_load(&g_back, g_bad, n), -EINVAL);

  /* Mate or stalemate claimed where there is none; a claim the game does
   * not allow; resigned as a draw
   */

  memcpy(g_bad, g_buf, n);
  g_bad[8] = CHESS_WHITE_WINS;
  g_bad[9] = CHESS_END_MATE;
  crc_fix(g_bad, n);
  assert_int_equal(chess_game_load(&g_back, g_bad, n), -EINVAL);
  g_bad[8] = CHESS_DRAWN;
  g_bad[9] = CHESS_END_STALEMATE;
  crc_fix(g_bad, n);
  assert_int_equal(chess_game_load(&g_back, g_bad, n), -EINVAL);
  g_bad[9] = CHESS_END_REPETITION;
  crc_fix(g_bad, n);
  assert_int_equal(chess_game_load(&g_back, g_bad, n), -EINVAL);
  g_bad[9] = CHESS_END_RESIGNED;
  crc_fix(g_bad, n);
  assert_int_equal(chess_game_load(&g_back, g_bad, n), -EINVAL);
  g_bad[9] = CHESS_END_AGREED;
  crc_fix(g_bad, n);
  assert_int_equal(chess_game_load(&g_back, g_bad, n), 0);

  /* A game that went on after its mate */

  game_start(&g_game);
  play(&g_game, "f3 e5 g4 Qh4#");
  g_game.result = CHESS_ONGOING;
  g_game.end = CHESS_END_NONE;
  n = chess_game_save(&g_game, g_buf, sizeof(g_buf));
  assert_int_equal(chess_game_load(&g_back, g_buf, n), -EINVAL);

  /* The mate won by the other side */

  game_start(&g_game);
  play(&g_game, "f3 e5 g4 Qh4#");
  n = chess_game_save(&g_game, g_buf, sizeof(g_buf));
  assert_int_equal(chess_game_load(&g_back, g_buf, n), 0);
  memcpy(g_bad, g_buf, n);
  g_bad[8] = CHESS_WHITE_WINS;
  crc_fix(g_bad, n);
  assert_int_equal(chess_game_load(&g_back, g_bad, n), -EINVAL);

  /* Won on time by a side that could never mate: a bare king, a knight
   * against a queen
   */

  game_fen(&g_game, "4k3/8/8/8/8/8/8/R3K3 b - - 0 1");
  chess_game_time_out(&g_game, CHESS_WHITE);
  n = chess_game_save(&g_game, g_buf, sizeof(g_buf));
  memcpy(g_bad, g_buf, n);
  g_bad[8] = CHESS_BLACK_WINS;
  g_bad[9] = CHESS_END_TIME;
  crc_fix(g_bad, n);
  assert_int_equal(chess_game_load(&g_back, g_bad, n), -EINVAL);
  game_fen(&g_game, "3qk3/8/8/8/8/8/8/4KN2 w - - 0 1");
  chess_game_time_out(&g_game, CHESS_BLACK);
  n = chess_game_save(&g_game, g_buf, sizeof(g_buf));
  memcpy(g_bad, g_buf, n);
  g_bad[8] = CHESS_WHITE_WINS;
  g_bad[9] = CHESS_END_TIME;
  crc_fix(g_bad, n);
  assert_int_equal(chess_game_load(&g_back, g_bad, n), -EINVAL);
  g_bad[8] = CHESS_BLACK_WINS;
  crc_fix(g_bad, n);
  assert_int_equal(chess_game_load(&g_back, g_bad, n), 0);

  /* Nonsense */

  memset(g_bad, 0xa5, sizeof(g_bad));
  assert_int_equal(chess_game_load(&g_back, g_bad, sizeof(g_bad)),
                   -EINVAL);
  assert_int_equal(chess_game_load(&g_back, g_bad, 0), -EINVAL);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_chessgame_play),
    cmocka_unit_test(test_chessgame_mate),
    cmocka_unit_test(test_chessgame_repetition),
    cmocka_unit_test(test_chessgame_fifty),
    cmocka_unit_test(test_chessgame_dead),
    cmocka_unit_test(test_chessgame_word),
    cmocka_unit_test(test_chessgame_saved),
    cmocka_unit_test(test_chessgame_unsaved),
    cmocka_unit_test(test_chessgame_refused),
  };

  return cmocka_run_group_tests_name("chessgame", tests, NULL, NULL);
}

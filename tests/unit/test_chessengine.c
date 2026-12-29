/****************************************************************************
 * pnut-os/tests/unit/test_chessengine.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Chess's engine (chessengine.c, chesseval.c): mates in one and two
 * found (the positions checked first by a brute force of the tests'
 * own), a free piece taken at every level, no illegal move in games of
 * the engine against itself (also with a table of one bucket and one
 * full of noise), cancellation and time returning a legal move, the
 * levels' mistakes within their margins on true scores, the opening
 * varied by a little and never past a mate, the draws and the phone's
 * claims of them, the evaluation the same for a position and its mirror.
 * The scores with the table are held against those without it, and the
 * table's entries against searches of their own.  The limits that no
 * think here meets are in test_chesslimits.c.  With PNUT_CHESS_BENCH=1
 * in the environment it prints chessbench's positions' nodes and speed
 * on this computer.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <cmocka.h>

#include "chess.h"
#include "chessengine.h"
#include "chessgame.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SQ88(s)  ((s) + ((s) & ~7))  /* A square, 0 to 63, on the board */

#define TABLE    (256 * 1024)    /* As PNUT_APP_CHESS_TABLE_KB's 256 */

#define KIWIPETE "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/" \
                 "R3K2R w KQkq - 0 1"
#define MIDDLE   "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/" \
                 "1PP1QPPP/R4RK1 w - - 0 10"
#define ENDING   "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A clock of the tests': step ms a look, and jump more at the look
 * numbered jump_at (0 never); cancel set at the look numbered cancel_at
 * (0 never)
 */

struct fake_clock_s
{
  uint32_t ms;
  uint32_t step;
  uint32_t jump;
  int jump_at;
  int looks;
  int cancel_at;
  atomic_bool cancel;
};

/* A position and the depth it is searched to */

struct scored_s
{
  FAR const char *fen;
  int depth;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct chess_think_s g_think;

/* Mates in one: each checked by mates_in() */

static const char *const g_mate1[] =
{
  "6k1/5ppp/8/8/8/8/8/R5K1 w - - 0 1",
  "r5k1/8/8/8/8/8/5PPP/6K1 b - - 0 1",
  "k7/8/2K5/8/8/8/8/1Q6 w - - 0 1",
  "7k/4P1pp/8/8/8/8/8/K7 w - - 0 1",
  "r1bqkbnr/pppp1ppp/2n5/4p3/2B1P3/5Q2/PPPP1PPP/RNB1K1NR w KQkq - 2 3"
};

/* Mates in two, none in one */

static const char *const g_mate2[] =
{
  "7k/8/5K2/8/8/8/8/6R1 w - - 0 1",
  "6k1/8/8/8/8/8/R7/1R4K1 w - - 0 1",
  "6r1/8/8/8/8/5k2/8/7K b - - 0 1"
};

/* Positions for games, the mirror and the margins */

static const char *const g_positions[] =
{
  CHESS_FEN_START, KIWIPETE, MIDDLE, ENDING,
  "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8",
  "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1",
  "8/8/4k3/8/2p5/8/B2K4/8 w - - 0 1",
  "6k1/5ppp/8/8/8/8/5PPP/3R2K1 w - - 0 1"
};

/* Positions whose score comes out wrong if the table's bounds are mixed
 * up, or a mate in it is not counted from its own position
 */

static const struct scored_s g_scored[] =
{
  {
    "2R5/8/8/8/5k2/8/8/3Q1K2 w - - 0 5", 5
  },
  {
    "8/8/1Q4R1/8/2k5/8/8/3K4 b - - 0 3", 5
  },
  {
    "8/5k2/8/8/8/8/8/3QK1R1 w - - 0 3", 5
  },
  {
    "6k1/8/R7/8/8/8/4R3/5K2 w - - 0 6", 5
  },
  {
    "8/3k4/8/8/7R/8/8/2Q1K3 w - - 0 4", 5
  },
  {
    "rnbqkb1r/pppp1ppp/4pn2/3P4/8/7P/PPP1PPP1/RNBQKBNR b KQkq - 0 3",
    4
  },
  {
    "rnbqkb1r/pp1ppppp/2p4n/8/5P2/6P1/PPPPPK1P/RNBQ1BNR b kq - 0 5",
    4
  }
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool bench(void)
{
  FAR const char *v = getenv("PNUT_CHESS_BENCH");

  return v != NULL && strcmp(v, "1") == 0;
}

static uint32_t fake_now(FAR void *arg)
{
  FAR struct fake_clock_s *c = arg;

  c->looks++;
  if (c->cancel_at != 0 && c->looks >= c->cancel_at)
    {
      c->cancel = true;
    }

  c->ms += c->step;
  if (c->jump_at != 0 && c->looks == c->jump_at)
    {
      c->ms += c->jump;
    }

  return c->ms;
}

static uint32_t real_now(FAR void *arg)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static void fen(FAR struct chess_pos_s *pos, FAR const char *text)
{
  assert_int_equal(chess_fen_read(pos, text), 0);
}

/* A think on text at level and depth (0: the level's), nodes at most (0:
 * no limit), no clock: asked, and run
 */

static void ask(FAR const char *text, int level, int depth, uint32_t seed,
                uint32_t nodes)
{
  memset(&g_think, 0, sizeof(g_think));
  fen(&g_think.pos, text);
  g_think.level = level;
  g_think.depth = depth;
  g_think.seed = seed;
  g_think.nodes = nodes;
  g_think.only = CHESS_NOMOVE;
}

static void think(FAR struct chess_engine_s *e, FAR const char *text,
                  int level, int depth, uint32_t seed, uint32_t nodes,
                  FAR struct chess_result_s *r)
{
  ask(text, level, depth, seed, nodes);
  chess_think(e, &g_think, r);
}

/* The score of move m on pos, searched alone and to depth, by an engine
 * with no table
 */

static int alone(FAR struct chess_engine_s *none,
                 FAR const struct chess_pos_s *pos, uint16_t m, int depth)
{
  static struct chess_think_s t;
  struct chess_result_s r;

  memset(&t, 0, sizeof(t));
  t.pos = *pos;
  t.level = 8;
  t.depth = depth;
  t.only = m;
  chess_think(none, &t, &r);
  if (m != CHESS_NOMOVE)
    {
      assert_int_equal(r.move, m);
    }

  return r.score;
}

/* The table's entries for pos and the positions up to plies half-moves
 * on, each held against a search of the position itself to the entry's
 * depth: exact the same, a bound on its side.  Their number.
 */

static int entries(FAR struct chess_engine_s *e,
                   FAR struct chess_engine_s *none,
                   FAR struct chess_pos_s *pos, int plies)
{
  FAR struct chess_entry_s *b;
  struct chess_moves_s moves;
  struct chess_undo_s undo;
  FAR void *table;
  size_t buckets = chess_engine_table(e, &table) / sizeof(*b) / 4;
  int score;
  int bound;
  int n = 0;
  int i;

  b = (FAR struct chess_entry_s *)table +
      ((uint32_t)pos->hash & (buckets - 1)) * 4;
  for (i = 0; i < 4; i++)
    {
      if (b[i].flags != 0 && b[i].check == (uint16_t)(pos->hash >> 48))
        {
          score = alone(none, pos, CHESS_NOMOVE, b[i].depth);
          bound = b[i].flags & 3;
          assert_int_not_equal(bound, 0);
          if (bound == 3)
            {
              assert_int_equal(b[i].score, score);
            }
          else if (bound == 2)
            {
              assert_true(b[i].score <= score);
            }
          else
            {
              assert_true(b[i].score >= score);
            }

          n++;
        }
    }

  if (plies > 0)
    {
      chess_legal(pos, &moves);
      for (i = 0; i < moves.n; i++)
        {
          chess_make(pos, moves.move[i], &undo);
          n += entries(e, none, pos, plies - 1);
          chess_unmake(pos, &undo);
        }
    }

  return n;
}

/* The moves of text (long algebraic, 5 characters each with the space)
 * played on g
 */

static void play(FAR struct chess_game_s *g, FAR const char *text)
{
  char lan[CHESS_LAN_MAX];
  size_t i;

  for (i = 0; i + 4 <= strlen(text); i += 5)
    {
      memcpy(lan, &text[i], 4);
      lan[4] = '\0';
      assert_int_equal(chess_game_play(g, chess_parse(&g->pos, lan)), 0);
    }
}

/* The tests' own brute force: whether the side to move mates within n of
 * its moves
 */

static bool mates_in(FAR struct chess_pos_s *pos, int n)
{
  struct chess_moves_s moves;
  struct chess_moves_s replies;
  struct chess_undo_s undo;
  struct chess_undo_s back;
  bool all;
  int i;
  int k;

  chess_legal(pos, &moves);
  for (i = 0; i < moves.n; i++)
    {
      chess_make(pos, moves.move[i], &undo);
      all = chess_state(pos) == CHESS_CHECKMATE;
      if (!all && n > 1 && chess_state(pos) == CHESS_PLAYING)
        {
          all = true;
          chess_legal(pos, &replies);
          for (k = 0; k < replies.n && all; k++)
            {
              chess_make(pos, replies.move[k], &back);
              all = mates_in(pos, n - 1);
              chess_unmake(pos, &back);
            }
        }

      chess_unmake(pos, &undo);
      if (all)
        {
          return true;
        }
    }

  return false;
}

/* The position turned: ranks reversed, colours swapped */

static void mirror(FAR const struct chess_pos_s *pos,
                   FAR struct chess_pos_s *out)
{
  int q;

  memset(out, 0, sizeof(*out));
  for (q = 0; q < 128; q++)
    {
      if ((q & 0x88) == 0 && pos->board[q] != 0)
        {
          out->board[q ^ 0x70] = pos->board[q] ^ CHESS_BLACKS;
        }
    }

  out->side = pos->side ^ 1;
  out->castle = (pos->castle & 3) << 2 | (pos->castle & 12) >> 2;
  out->ep = pos->ep == 0xff ? 0xff : pos->ep ^ 0x70;
  out->halfmove = pos->halfmove;
  out->fullmove = pos->fullmove;
  assert_int_equal(chess_setup(out), 0);
}

static uint16_t turned(uint16_t m)
{
  return CHESS_MOVE(CHESS_FROM(m) ^ 56, CHESS_TO(m) ^ 56, CHESS_KIND(m));
}

static uint32_t lcg(FAR uint32_t *state)
{
  *state = *state * 1103515245u + 12345u;
  return *state >> 8;
}

/* Every entry of the bucket of pos's key and of each of its children's
 * made to match them, with moves of another position (well formed, not
 * legal here), any score, depth and bound: the worst collisions
 */

static void poison(FAR struct chess_engine_s *e,
                   FAR struct chess_pos_s *pos, FAR uint32_t *seed)
{
  FAR struct chess_entry_s *table;
  FAR struct chess_entry_s *b;
  struct chess_moves_s moves;
  struct chess_moves_s other;
  struct chess_undo_s undo;
  struct chess_pos_s far;
  FAR void *t;
  uint64_t key;
  size_t buckets = chess_engine_table(e, &t) / sizeof(*b) / 4;
  int i;
  int k;

  table = t;
  fen(&far, KIWIPETE);
  chess_legal(&far, &other);
  chess_legal(pos, &moves);
  for (i = -1; i < moves.n; i++)
    {
      if (i >= 0)
        {
          chess_make(pos, moves.move[i], &undo);
        }

      key = pos->hash;
      b = &table[((uint32_t)key & (buckets - 1)) * 4];
      for (k = 0; k < 4; k++)
        {
          b[k].check = (uint16_t)(key >> 48);
          b[k].move = other.move[lcg(seed) % other.n];
          b[k].score = (int16_t)(lcg(seed) % 2001) - 1000;
          b[k].depth = (uint8_t)(lcg(seed) % 8);
          b[k].flags = (uint8_t)(1 + lcg(seed) % 255);
        }

      if (i >= 0)
        {
          chess_unmake(pos, &undo);
        }
    }
}

/* Games of the engine against itself from each position, levels by
 * turns, nodes at most a move: every move legal, played through the
 * rules' game (its ends and draws).  A side losing with a draw to claim
 * claims it, one not losing never does.
 */

static void games(FAR struct chess_engine_s *e, int count, int plies,
                  uint32_t nodes)
{
  static struct chess_game_s g;
  struct chess_result_s r;
  struct fake_clock_s c;
  uint32_t seed = 7;
  bool allowed;
  bool claimed;
  int game;
  int ply;

  for (game = 0; game < count; game++)
    {
      assert_int_equal(chess_game_new_fen(&g,
        g_positions[game % (sizeof(g_positions) / sizeof(g_positions[0]))]),
        0);
      for (ply = 0; ply < plies && g.result == CHESS_ONGOING; ply++)
        {
          memset(&c, 0, sizeof(c));
          c.step = 1;
          chess_think_game(&g_think, &g);
          g_think.level = 1 + (game + ply) % CHESS_LEVEL_MAX;
          g_think.seed = lcg(&seed);
          g_think.nodes = nodes;
          g_think.clock = fake_now;
          g_think.clock_arg = &c;
          chess_think(e, &g_think, &r);
          assert_true(chess_is_legal(&g.pos, r.move));
          assert_true(chess_is_legal(&g.pos, r.best));
          allowed = chess_game_claim_allowed(&g) != CHESS_CLAIM_NONE;
          assert_int_equal(chess_think_play(&g, &r), 0);
          claimed = g.end == CHESS_END_REPETITION ||
                    g.end == CHESS_END_FIFTY;
          assert_true(claimed || !allowed || r.depth == 0 ||
                      !chess_accepts_draw(r.best_score));
          assert_true(!claimed || chess_accepts_draw(r.best_score) ||
                      r.best_score == 0);
        }
    }
}

/****************************************************************************
 * Tests
 ****************************************************************************/

static void test_engine_levels(FAR void **state)
{
  static const uint8_t depth[8] =
    {
      1, 1, 2, 3, 4, 0, 0, 0
    };

  static const uint16_t margin[8] =
    {
      300, 150, 80, 40, 15, 0, 0, 0
    };

  static const uint32_t ms[8] =
    {
      2000, 2000, 5000, 5000, 5000, 5000, 10000, 20000
    };

  FAR const struct chess_level_s *l;
  int i;

  for (i = 0; i < 8; i++)
    {
      l = chess_level(i + 1);
      assert_int_equal(l->depth, depth[i]);
      assert_int_equal(l->margin, margin[i]);
      assert_int_equal(l->ms, ms[i]);
    }

  assert_ptr_equal(chess_level(0), chess_level(1));
  assert_ptr_equal(chess_level(9), chess_level(8));

  /* Clearly worse at a pawn and a half down: the phone takes a draw */

  assert_true(chess_accepts_draw(CHESS_DRAW_ACCEPT));
  assert_true(chess_accepts_draw(-900));
  assert_false(chess_accepts_draw(CHESS_DRAW_ACCEPT + 1));
  assert_false(chess_accepts_draw(0));
  assert_false(chess_accepts_draw(300));
}

static void test_engine_evaluate(FAR void **state)
{
  static struct chess_game_s g;
  struct chess_moves_s moves;
  struct chess_pos_s pos;
  struct chess_pos_s turn;
  uint32_t seed = 11;
  size_t i;
  int drive;
  int ply;

  /* The start: level but for the move */

  fen(&pos, CHESS_FEN_START);
  assert_in_range(chess_evaluate(&pos), 1, 30);

  /* A queen up, and the same for the other side */

  fen(&pos, "rnb1kbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1");
  assert_true(chess_evaluate(&pos) > 700);
  fen(&pos, "rnb1kbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR b KQkq - 0 1");
  assert_true(chess_evaluate(&pos) < -700);

  /* A bare king: further from the centre is worse for it */

  fen(&pos, "8/8/8/3k4/8/8/8/1R2K3 w - - 0 1");
  fen(&turn, "k7/8/8/8/8/8/8/1R2K3 w - - 0 1");
  assert_true(chess_evaluate(&turn) > chess_evaluate(&pos));

  /* Two knights alone cannot force mate: far from a rook's worth */

  fen(&pos, "8/8/3k4/8/8/8/8/1N2K1N1 w - - 0 1");
  assert_in_range(chess_evaluate(&pos), 1, 250);
  fen(&pos, "8/8/3k4/8/8/8/8/1B2K1N1 w - - 0 1");
  assert_true(chess_evaluate(&pos) > 500);

  /* With a pawn they win: a bare king is driven to the edge as by a
   * bishop and a knight
   */

  fen(&pos, "8/8/8/3k4/8/8/P7/1N2K1N1 w - - 0 1");
  fen(&turn, "k7/8/8/8/8/8/P7/1N2K1N1 w - - 0 1");
  drive = chess_evaluate(&turn) - chess_evaluate(&pos);
  fen(&pos, "8/8/8/3k4/8/8/P7/1B2K1N1 w - - 0 1");
  fen(&turn, "k7/8/8/8/8/8/P7/1B2K1N1 w - - 0 1");
  assert_int_equal(drive, chess_evaluate(&turn) - chess_evaluate(&pos));

  /* A knight in the corner shut in by its own pawns on b6 and c7 is
   * worth less than one that can leave by them
   */

  fen(&pos, "N5k1/2P5/1P6/8/8/8/8/6K1 w - - 0 1");
  fen(&turn, "N5k1/1P6/2P5/8/8/8/8/6K1 w - - 0 1");
  assert_true(chess_evaluate(&turn) > chess_evaluate(&pos));

  /* A position and its mirror score the same, along random games */

  for (i = 0; i < sizeof(g_positions) / sizeof(g_positions[0]); i++)
    {
      assert_int_equal(chess_game_new_fen(&g, g_positions[i]), 0);
      for (ply = 0; ply < 80 && g.result == CHESS_ONGOING; ply++)
        {
          mirror(&g.pos, &turn);
          assert_int_equal(chess_evaluate(&g.pos), chess_evaluate(&turn));
          chess_legal(&g.pos, &moves);
          assert_int_equal(chess_game_play(&g,
                           moves.move[lcg(&seed) % moves.n]), 0);
        }
    }
}

static void test_engine_mate_in_one(FAR void **state)
{
  FAR struct chess_engine_s *e = chess_engine_new(TABLE);
  struct chess_result_s r;
  struct chess_undo_s undo;
  struct chess_pos_s pos;
  size_t i;
  int level;

  assert_non_null(e);
  for (i = 0; i < sizeof(g_mate1) / sizeof(g_mate1[0]); i++)
    {
      fen(&pos, g_mate1[i]);
      assert_true(mates_in(&pos, 1));

      /* From level 3, two half-moves, every level sees it */

      for (level = 3; level <= CHESS_LEVEL_MAX; level++)
        {
          think(e, g_mate1[i], level, level >= 6 ? 3 : 0, 5, 0, &r);
          assert_int_equal(r.score, CHESS_MATE - 1);
          chess_make(&pos, r.move, &undo);
          assert_int_equal(chess_state(&pos), CHESS_CHECKMATE);
          chess_unmake(&pos, &undo);
        }

      /* Level 1, one half-move and captures, sees it too */

      think(e, g_mate1[i], 1, 0, 5, 0, &r);
      assert_int_equal(r.best_score, CHESS_MATE - 1);
    }

  chess_engine_free(e);
}

static void test_engine_mate_in_two(FAR void **state)
{
  FAR struct chess_engine_s *e = chess_engine_new(TABLE);
  FAR struct chess_engine_s *none = chess_engine_new(0);
  struct chess_moves_s replies;
  struct chess_result_s r;
  struct chess_undo_s undo;
  struct chess_undo_s back;
  struct chess_pos_s pos;
  size_t i;
  int k;

  assert_non_null(e);
  assert_non_null(none);
  for (i = 0; i < sizeof(g_mate2) / sizeof(g_mate2[0]); i++)
    {
      fen(&pos, g_mate2[i]);
      assert_false(mates_in(&pos, 1));
      assert_true(mates_in(&pos, 2));

      /* Found by level 5's four half-moves (which may choose a mate
       * as good within its margin), without a table, and by time
       */

      think(e, g_mate2[i], 5, 0, 3, 0, &r);
      assert_int_equal(r.best_score, CHESS_MATE - 3);
      assert_true(r.score >= CHESS_MATE_MIN);
      think(none, g_mate2[i], 8, 4, 3, 0, &r);
      assert_int_equal(r.score, CHESS_MATE - 3);
      think(e, g_mate2[i], 8, 0, 3, 0, &r);
      assert_int_equal(r.score, CHESS_MATE - 3);
      assert_int_equal(r.depth, 3);

      /* Its move mates in two indeed: every reply mated next */

      chess_make(&pos, r.move, &undo);
      chess_legal(&pos, &replies);
      assert_true(replies.n > 0);
      for (k = 0; k < replies.n; k++)
        {
          chess_make(&pos, replies.move[k], &back);
          assert_true(mates_in(&pos, 1));
          chess_unmake(&pos, &back);
        }

      chess_unmake(&pos, &undo);
    }

  /* A check goes a half-move further: Ra7+ and Rb8# within two, where
   * quiescence alone would not look at a quiet mate
   */

  fen(&pos, "8/6k1/1R6/8/8/8/R7/6K1 w - - 0 1");
  assert_true(mates_in(&pos, 2));
  think(none, "8/6k1/1R6/8/8/8/R7/6K1 w - - 0 1", 8, 2, 1, 0, &r);
  assert_int_equal(r.score, CHESS_MATE - 3);
  assert_int_equal(r.move, CHESS_MOVE(8, 48, CHESS_PLAIN));

  chess_engine_free(none);
  chess_engine_free(e);
}

static void test_engine_free_piece(FAR void **state)
{
  FAR struct chess_engine_s *e = chess_engine_new(TABLE);
  struct chess_result_s r;
  struct chess_pos_s pos;
  struct chess_pos_s turn;
  char text[CHESS_FEN_MAX];
  uint32_t seed;
  int level;
  int take = CHESS_MOVE(11, 35, CHESS_CAPTURE);

  assert_non_null(e);
  fen(&pos, "4k3/8/8/3q4/8/8/3R4/4K3 w - - 0 1");
  mirror(&pos, &turn);
  assert_true(chess_fen_write(&turn, text, sizeof(text)) > 0);
  for (level = 1; level <= CHESS_LEVEL_MAX; level++)
    {
      for (seed = 1; seed <= 4; seed++)
        {
          think(e, "4k3/8/8/3q4/8/8/3R4/4K3 w - - 0 1", level, 0, seed,
                20000, &r);
          assert_int_equal(r.move, take);
          think(e, text, level, 0, seed, 20000, &r);
          assert_int_equal(r.move, turned(take));
        }
    }

  chess_engine_free(e);
}

/* Quiescence in check looks at every move: after b4, Rxa1+ takes with
 * check and only the king's quiet steps answer it; no mate
 */

static void test_engine_quiescence(FAR void **state)
{
  FAR struct chess_engine_s *e = chess_engine_new(CHESS_TABLE_MIN);
  struct chess_result_s r;
  struct chess_undo_s undo;
  struct chess_undo_s back;
  struct chess_pos_s pos;
  uint16_t b4 = CHESS_MOVE(17, 25, CHESS_PLAIN);
  uint16_t take = CHESS_MOVE(56, 0, CHESS_CAPTURE);

  assert_non_null(e);
  fen(&pos, "r6k/8/8/8/8/1P6/8/N6K w - - 0 1");
  chess_make(&pos, b4, &undo);
  assert_false(mates_in(&pos, 1));
  assert_true(chess_is_legal(&pos, take));
  chess_make(&pos, take, &back);
  assert_true(chess_in_check(&pos));
  assert_int_equal(chess_state(&pos), CHESS_PLAYING);
  chess_unmake(&pos, &back);
  chess_unmake(&pos, &undo);

  memset(&g_think, 0, sizeof(g_think));
  g_think.pos = pos;
  g_think.level = 8;
  g_think.depth = 1;
  g_think.only = b4;
  chess_think(e, &g_think, &r);
  assert_int_equal(r.move, b4);
  assert_true(r.score > -CHESS_MATE_MIN);
  assert_true(r.score < -100);
  chess_engine_free(e);
}

static void test_engine_no_move(FAR void **state)
{
  FAR struct chess_engine_s *e = chess_engine_new(CHESS_TABLE_MIN);
  struct chess_result_s r;

  assert_non_null(e);

  /* Mated, stalemated: no move */

  think(e, "R5k1/5ppp/8/8/8/8/8/6K1 b - - 0 1", 8, 0, 1, 0, &r);
  assert_int_equal(r.move, CHESS_NOMOVE);
  assert_int_equal(r.score, -CHESS_MATE);
  think(e, "k7/8/1Q6/8/8/8/8/7K b - - 0 1", 3, 0, 1, 0, &r);
  assert_int_equal(r.move, CHESS_NOMOVE);
  assert_int_equal(r.score, 0);

  /* One legal move (Ka7): played at once, after one half-move */

  think(e, "k7/8/8/8/8/8/1R6/1R5K b - - 0 1", 8, 0, 1, 0, &r);
  assert_int_equal(r.move, CHESS_MOVE(56, 48, CHESS_PLAIN));
  assert_int_equal(r.depth, 1);
  chess_engine_free(e);
}

static void test_engine_draws(FAR void **state)
{
  static struct chess_game_s g;
  static const char *const moves[] =
    {
      "Nf3", "Nf6", "Ng1"
    };

  FAR struct chess_engine_s *e = chess_engine_new(TABLE);
  struct chess_result_s r;
  size_t i;

  assert_non_null(e);

  /* Ng8 would stand the start a second time: the search takes it as a
   * draw, 0
   */

  chess_game_new(&g);
  for (i = 0; i < sizeof(moves) / sizeof(moves[0]); i++)
    {
      assert_int_equal(chess_game_play(&g, chess_parse(&g.pos, moves[i])),
                       0);
    }

  chess_think_game(&g_think, &g);
  assert_int_equal(g_think.nhistory, 3);
  g_think.level = 8;
  g_think.depth = 3;
  g_think.only = chess_parse(&g.pos, "Ng8");
  chess_think(e, &g_think, &r);
  assert_int_equal(r.move, g_think.only);
  assert_int_equal(r.score, 0);

  /* The same without the history: not a draw */

  g_think.nhistory = 0;
  chess_think(e, &g_think, &r);
  assert_int_not_equal(r.score, 0);

  /* So does a position made a second time from one that stands the second
   * time itself, a rook behind: there is no claim in hand yet
   */

  assert_int_equal(chess_game_new_fen(&g,
                   "4k3/8/8/8/8/8/8/R3K3 b - - 0 1"), 0);
  play(&g, "e8e7 e1e2 e7e8 e2e1");
  assert_int_equal(chess_game_repetitions(&g), 2);
  chess_think_game(&g_think, &g);
  g_think.level = 8;
  g_think.depth = 3;
  g_think.only = CHESS_MOVE(60, 52, CHESS_PLAIN);
  chess_think(e, &g_think, &r);
  assert_int_equal(r.move, g_think.only);
  assert_int_equal(r.score, 0);

  /* A history longer than a think keeps is cut to it */

  g_think.nhistory = UINT16_MAX;
  chess_think(e, &g_think, &r);
  assert_int_equal(r.move, g_think.only);

  /* After a pawn's move the count, and so the history, starts later
   * than the game: the same dance after e4 e5
   */

  chess_game_new(&g);
  assert_int_equal(chess_game_play(&g, chess_parse(&g.pos, "e4")), 0);
  assert_int_equal(chess_game_play(&g, chess_parse(&g.pos, "e5")), 0);
  for (i = 0; i < sizeof(moves) / sizeof(moves[0]); i++)
    {
      assert_int_equal(chess_game_play(&g, chess_parse(&g.pos, moves[i])),
                       0);
    }

  chess_think_game(&g_think, &g);
  assert_int_equal(g_think.nhistory, 3);
  assert_true(g_think.history[0] == g.hashes[2]);
  assert_true(g_think.history[2] == g.hashes[4]);
  g_think.level = 8;
  g_think.depth = 3;
  g_think.only = chess_parse(&g.pos, "Ng8");
  chess_think(e, &g_think, &r);
  assert_int_equal(r.move, g_think.only);
  assert_int_equal(r.score, 0);

  /* A rook up, but the other side may claim after any move */

  think(e, "8/8/4k3/8/8/8/8/R3K3 w - - 0 1", 8, 3, 1, 0, &r);
  assert_true(r.score > 300);
  think(e, "8/8/4k3/8/8/8/8/R3K3 w - - 99 80", 8, 3, 1, 0, &r);
  assert_int_equal(r.score, 0);

  /* A mate on the move that makes the 50 still mates */

  think(e, "6k1/5ppp/8/8/8/8/8/R5K1 w - - 99 80", 8, 3, 1, 0, &r);
  assert_int_equal(r.score, CHESS_MATE - 1);
  assert_int_equal(r.move, CHESS_MOVE(0, 56, CHESS_PLAIN));

  /* A bishop alone against a king: dead */

  think(e, "8/8/4k3/8/8/8/8/1B2K3 w - - 0 1", 8, 3, 1, 0, &r);
  assert_int_equal(r.score, 0);

  /* Stalemate is a draw too: Qb6 scores 0, and is not played */

  fen(&g_think.pos, "k7/8/8/1Q6/8/8/8/7K w - - 0 1");
  g_think.nhistory = 0;
  g_think.depth = 2;
  g_think.only = CHESS_MOVE(33, 41, CHESS_PLAIN);
  chess_think(e, &g_think, &r);
  assert_int_equal(r.move, g_think.only);
  assert_int_equal(r.score, 0);
  g_think.only = CHESS_NOMOVE;
  chess_think(e, &g_think, &r);
  assert_int_not_equal(r.move, CHESS_MOVE(33, 41, CHESS_PLAIN));
  assert_true(r.score > 500);

  /* A draw offered to the phone a rook down is taken; a rook up, not */

  think(e, "4k3/8/8/8/8/8/8/R3K3 b - - 0 1", 8, 3, 1, 0, &r);
  assert_true(chess_accepts_draw(r.best_score));
  think(e, "4k3/8/8/8/8/8/8/R3K3 w - - 0 1", 8, 3, 1, 0, &r);
  assert_false(chess_accepts_draw(r.best_score));
  chess_engine_free(e);
}

/* 50 moves without a claim: the game goes on, and so does the phone's
 * play.  At 98 to 120 half-moves, a move that loses the queen is not
 * played, one that keeps a rook ahead is, the way out of a lost game is
 * a claim and a capture is worth what it takes.
 */

static void test_engine_fifty(FAR void **state)
{
  static const int counts[] =
    {
      98, 99, 100, 101, 120
    };

  static const char *const table[] =
    {
      "8/6k1/8/8/5K2/8/4P3/6r1 b - - 0 80",
      "6k1/8/8/8/8/8/8/R6K w - - 0 80"
    };

  static struct chess_game_s g;
  FAR struct chess_engine_s *e = chess_engine_new(TABLE);
  FAR struct chess_engine_s *none = chess_engine_new(0);
  struct chess_result_s near;
  struct chess_result_s r;
  struct chess_pos_s pos;
  char text[CHESS_FEN_MAX];
  uint32_t seed;
  size_t i;
  int level;
  int k;

  assert_non_null(e);
  assert_non_null(none);
  for (i = 0; i < sizeof(counts) / sizeof(counts[0]); i++)
    {
      /* Queens on both sides: most of White's moves lose, few hold */

      snprintf(text, sizeof(text),
               "6N1/2kb4/2q5/8/1KQ5/8/8/8 w - - %d 80", counts[i]);
      fen(&pos, text);
      assert_int_equal(chess_game_new_fen(&g, text), 0);
      for (level = 1; level <= CHESS_LEVEL_MAX; level++)
        {
          for (seed = 1; seed <= 3; seed++)
            {
              chess_engine_clear(e);
              chess_think_game(&g_think, &g);
              g_think.level = level;
              g_think.depth = level >= 6 ? 4 : 0;
              g_think.seed = seed;
              g_think.claims = (seed & 1) != 0;
              chess_think(e, &g_think, &r);
              pos.halfmove = 0;
              assert_true(alone(none, &pos, r.move, level < 3 ? 1 : 4) >
                          -400);
            }
        }

      /* A rook ahead: it is not left to the king, though every quiet
       * move is a draw if the other side claims
       */

      snprintf(text, sizeof(text), "7R/6k1/8/8/8/8/8/7K w - - %d 80",
               counts[i]);
      fen(&pos, text);
      chess_engine_clear(e);
      think(e, text, 8, 4, 1, 0, &r);
      pos.halfmove = 0;
      assert_true(alone(none, &pos, r.move, 3) > 300);

      /* Till the count is reached the other side is taken to claim; past
       * it, it did not
       */

      if (counts[i] < 100)
        {
          assert_int_equal(r.score, 0);
        }
      else
        {
          assert_true(r.score > 300);
        }

      /* A pawn's move starts the count again: played while it counts */

      if (counts[i] < 100)
        {
          snprintf(text, sizeof(text),
                   "8/5k2/8/8/8/8/P7/K6R w - - %d 80", counts[i]);
          chess_engine_clear(e);
          think(e, text, 8, 4, 1, 0, &r);
          assert_true(r.score > 300);
          if (counts[i] == 99)
            {
              assert_int_equal(CHESS_FROM(r.move), 8);
            }
        }
    }

  /* The levels with margins never reckon with the claims: nearly every
   * move would be a draw to them, and they choose among those at random
   */

  for (level = 3; level <= 5; level++)
    {
      think(e, "7R/6k1/8/8/8/8/8/7K w - - 0 80", level, 0, 1, 0, &r);
      assert_true(r.best_score > 300);
      for (i = 96; i <= 99; i++)
        {
          snprintf(text, sizeof(text), "7R/6k1/8/8/8/8/8/7K w - - %zu 80",
                   i);
          chess_engine_clear(e);
          think(e, text, level, 0, 1, 0, &near);
          assert_int_equal(near.best_score, r.best_score);
          g_think.claims = true;
          chess_engine_clear(e);
          chess_think(e, &g_think, &near);
          assert_int_equal(near.best_score, r.best_score);
        }
    }

  /* The side a rook behind has a claim in hand on its next move, 98
   * played and 99 answered, and counts on it only if it makes claims
   */

  think(e, "8/8/8/8/3k4/1R6/8/K7 b - - 98 80", 8, 4, 1, 0, &r);
  assert_true(r.score < -300);
  g_think.claims = true;
  chess_think(e, &g_think, &r);
  assert_int_equal(r.score, 0);

  /* Behind at the count, the score says so: the app may claim on it */

  think(e, "8/8/8/8/3k4/1R6/8/K7 b - - 100 80", 8, 4, 1, 0, &r);
  assert_true(r.best_score < -300);

  /* A mate on the move that makes the 50 leaves nothing to claim */

  think(e, "6k1/8/8/8/8/8/R7/1R4K1 w - - 97 80", 8, 4, 1, 0, &r);
  assert_int_equal(r.score, CHESS_MATE - 3);

  /* A table filled when the count was low says nothing of the claim, nor
   * one filled near the count of the position without it: the score is
   * the one found with no table
   */

  for (i = 0; i < sizeof(table) / sizeof(table[0]); i++)
    {
      for (k = 0; k < 2; k++)
        {
          chess_engine_clear(e);
          fen(&pos, table[i]);
          pos.halfmove = k == 0 ? 0 : 97;
          assert_true(chess_fen_write(&pos, text, sizeof(text)) > 0);
          think(e, text, 8, 4, 1, 0, &r);
          pos.halfmove = k == 0 ? 98 : 0;
          assert_true(chess_fen_write(&pos, text, sizeof(text)) > 0);
          think(e, text, 8, 4, 1, 0, &r);
          assert_int_equal(r.score, alone(none, &pos, CHESS_NOMOVE, 4));
        }
    }

  /* 75 moves end the game: a rook ahead is worth nothing at 149 */

  think(e, "8/8/4k3/8/8/8/8/R3K3 w - - 149 90", 8, 3, 1, 0, &r);
  assert_int_equal(r.score, 0);
  think(e, "6k1/5ppp/8/8/8/8/8/R5K1 w - - 149 90", 8, 3, 1, 0, &r);
  assert_int_equal(r.score, CHESS_MATE - 1);
  chess_engine_free(none);
  chess_engine_free(e);
}

/* The phone's turn on g as the app has it: a think of level (to depth, 0
 * the level's own), then its answer played
 */

static void turn(FAR struct chess_engine_s *e, FAR struct chess_game_s *g,
                 int level, int depth, FAR struct chess_result_s *r)
{
  chess_think_game(&g_think, g);
  assert_true(g_think.claims);
  g_think.level = level;
  g_think.depth = depth;
  g_think.seed = level;
  chess_engine_clear(e);
  chess_think(e, &g_think, r);
  assert_int_equal(chess_think_play(g, r), 0);
}

/* Whether the phone, to move on pos at 100 half-moves, claims the draw
 * when its think scored the position so
 */

static bool claims(FAR struct chess_pos_s *pos, int score)
{
  static struct chess_game_s g;
  struct chess_moves_s moves;
  struct chess_result_s r;

  assert_true(chess_legal(pos, &moves) > 0);
  chess_game_new(&g);
  g.pos = *pos;
  memset(&r, 0, sizeof(r));
  r.move = moves.move[0];
  r.best_score = score;
  r.depth = 1;
  assert_int_equal(chess_think_play(&g, &r), 0);
  return g.end == CHESS_END_FIFTY;
}

/* The draws the phone claims: a position's third time and 50 moves, now
 * or with its move, when it is losing and only then
 */

static void test_engine_claims(FAR void **state)
{
  /* White's bishop and pawns count for more, but Black's a-pawn queens:
   * the board says better, the search worse.  White to move; the same
   * after Kd5, Black to move.
   */

  static const char *const lost = "5k2/8/7p/7P/p1K3P1/p1P2B2/8/8 w - - ";
  static const char *const then = "5k2/8/7p/3K3P/p5P1/p1P2B2/8/8 b - - ";

  /* White, a rook behind and about to be mated, has a check for ever */

  static const char *const checks =
    "6k1/6p1/8/7Q/8/r7/1q3PPP/6K1 w - - 0 1";

  static struct chess_game_s g;
  FAR struct chess_engine_s *e = chess_engine_new(TABLE);
  struct chess_result_s r;
  struct chess_entry_s *b;
  struct chess_pos_s base;
  struct chess_pos_s pos;
  FAR void *table;
  char text[CHESS_FEN_MAX];
  size_t buckets;
  int exact = 0;
  int above = 0;
  int level;
  int count;
  int below;
  int i;

  assert_non_null(e);

  /* The third time with the phone to move: claimed as it stands, though
   * each king's move it could make has stood once
   */

  snprintf(text, sizeof(text), "%s0 1", lost);
  assert_int_equal(chess_game_new_fen(&g, text), 0);
  assert_true(chess_evaluate(&g.pos) > 100);
  play(&g, "c4d5 f8g8 d5c4 g8f8 c4b4 f8g8 b4c4 g8f8");
  assert_int_equal(chess_game_claim_allowed(&g), CHESS_CLAIM_REPETITION);
  turn(e, &g, 8, 4, &r);
  assert_true(r.best_score < -100);
  assert_int_equal(g.end, CHESS_END_REPETITION);
  assert_int_equal(g.plies, 8);

  /* The second time, with the 100th half-move made: claimed as well */

  snprintf(text, sizeof(text), "%s96 80", lost);
  assert_int_equal(chess_game_new_fen(&g, text), 0);
  play(&g, "c4d5 f8g8 d5c4 g8f8");
  assert_int_equal(chess_game_claim_allowed(&g), CHESS_CLAIM_FIFTY);
  turn(e, &g, 8, 4, &r);
  assert_true(r.best_score < -100);
  assert_int_equal(g.end, CHESS_END_FIFTY);
  assert_int_equal(g.plies, 4);

  /* The phone's Kd5 makes the third time: claimed with it, whatever move
   * it found best
   */

  snprintf(text, sizeof(text), "%s0 1", then);
  assert_int_equal(chess_game_new_fen(&g, text), 0);
  play(&g, "f8g8 d5c4 g8f8 c4d5 f8g8 d5c4 g8f8");
  assert_int_equal(chess_game_claim_allowed(&g), CHESS_CLAIM_NONE);
  turn(e, &g, 8, 4, &r);
  assert_true(r.best_score < -100);
  assert_int_equal(g.end, CHESS_END_REPETITION);
  assert_int_equal(g.plies, 8);
  assert_int_equal(g.moves[7], CHESS_MOVE(26, 35, CHESS_PLAIN));

  /* Every level claims a rook behind: now, and with a move */

  for (level = 1; level <= CHESS_LEVEL_MAX; level++)
    {
      assert_int_equal(chess_game_new_fen(&g,
                       "4k3/8/8/8/8/8/8/R3K3 b - - 0 1"), 0);
      play(&g, "e8e7 e1e2 e7e8 e2e1 e8e7 e1e2 e7e8 e2e1");
      turn(e, &g, level, level >= 6 ? 3 : 0, &r);
      assert_int_equal(g.end, CHESS_END_REPETITION);
      assert_int_equal(g.plies, 8);

      assert_int_equal(chess_game_new_fen(&g,
                       "4k3/8/8/8/8/8/8/R3K3 w - - 0 1"), 0);
      play(&g, "e1e2 e8e7 e2e1 e7e8 e1e2 e8e7 e2e1");
      turn(e, &g, level, level >= 6 ? 3 : 0, &r);
      assert_int_equal(g.end, CHESS_END_REPETITION);
      assert_int_equal(g.plies, 8);

      for (count = 98; count <= 101; count++)
        {
          snprintf(text, sizeof(text),
                   "8/8/8/8/3k4/1R5p/8/K7 b - - %d 80", count);
          assert_int_equal(chess_game_new_fen(&g, text), 0);
          turn(e, &g, level, level >= 6 ? 3 : 0, &r);
          assert_int_equal(g.end, count == 98 ? CHESS_END_NONE :
                                  CHESS_END_FIFTY);
          assert_int_equal(g.plies, count < 100);
        }

      /* A rook ahead it never does, nor leaves the other side a claim
       * by a third time
       */

      assert_int_equal(chess_game_new_fen(&g,
                       "4k3/8/8/8/8/8/8/R3K3 w - - 0 1"), 0);
      play(&g, "e1e2 e8e7 e2e1 e7e8 e1e2 e8e7 e2e1 e7e8");
      turn(e, &g, level, level >= 6 ? 3 : 0, &r);
      assert_int_equal(g.end, CHESS_END_NONE);
      assert_int_equal(g.plies, 9);
      assert_true(r.best_score > 300);
      assert_int_equal(chess_game_claim_allowed(&g), CHESS_CLAIM_NONE);

      for (count = 98; count <= 101; count++)
        {
          snprintf(text, sizeof(text),
                   "7R/6k1/8/8/8/8/8/7K w - - %d 80", count);
          assert_int_equal(chess_game_new_fen(&g, text), 0);
          turn(e, &g, level, level >= 6 ? 3 : 0, &r);
          assert_int_equal(g.end, CHESS_END_NONE);
          assert_int_equal(g.plies, 1);
        }
    }

  /* Not worse, though the mistake on purpose may be: not claimed */

  below = 0;
  for (i = 1; i <= 8; i++)
    {
      assert_int_equal(chess_game_new_fen(&g,
                       "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/"
                       "1PP1QPPP/R4RK1 w - - 100 80"), 0);
      chess_think_game(&g_think, &g);
      g_think.seed = i;
      chess_engine_clear(e);
      chess_think(e, &g_think, &r);
      assert_true(r.best_score > 0);
      below += r.score < 0;
      assert_int_equal(chess_think_play(&g, &r), 0);
      assert_int_equal(g.end, CHESS_END_NONE);
    }

  assert_true(below > 0);

  /* A little worse is not losing: knights out and back, and the start
   * with White's knight out stands the third time
   */

  for (i = 1; i <= 5; i++)
    {
      chess_game_new(&g);
      play(&g, "g1f3 g8f6 f3g1 f6g8 g1f3 g8f6 f3g1 f6g8 g1f3");
      assert_int_equal(chess_game_claim_allowed(&g), CHESS_CLAIM_REPETITION);
      turn(e, &g, 8, i, &r);
      assert_true(r.best_score < 0);
      assert_int_equal(g.end, CHESS_END_NONE);
      assert_int_equal(g.plies, 10);
    }

  /* The number itself: the search's, a rook ahead or not; and, the
   * search at 0, the board's, two pawns against three with the kings on
   * every square
   */

  fen(&pos, "4k3/8/8/8/8/8/8/R3K3 w - - 100 80");
  assert_true(claims(&pos, CHESS_DRAW_ACCEPT));
  assert_false(claims(&pos, CHESS_DRAW_ACCEPT + 1));
  assert_false(claims(&pos, -1));
  assert_false(claims(&pos, 0));

  fen(&base, "k7/p2p4/8/8/8/8/P2PP3/K7 b - - 100 80");
  for (i = 0; i < 64 * 64; i++)
    {
      pos = base;
      pos.board[0x00] = 0;
      pos.board[0x70] = 0;
      if (pos.board[SQ88(i & 63)] != 0 || pos.board[SQ88(i >> 6)] != 0)
        {
          continue;
        }

      pos.board[SQ88(i & 63)] = base.board[0x00];
      pos.board[SQ88(i >> 6)] = base.board[0x70];
      if (chess_setup(&pos) == 0)
        {
          count = chess_evaluate(&pos);
          exact += count == CHESS_DRAW_ACCEPT;
          above += count > CHESS_DRAW_ACCEPT;
          assert_int_equal(claims(&pos, 0), count <= CHESS_DRAW_ACCEPT);
          assert_false(claims(&pos, -1));
        }
    }

  assert_true(exact > 0);
  assert_true(above > 0);

  /* A think stopped before its first half-move ended has no score to
   * claim on, though the moves it looked at all lose
   */

  below = 0;
  for (i = 1; i <= 60; i++)
    {
      assert_int_equal(chess_game_new_fen(&g,
                       "8/8/8/8/3k4/1R5p/8/K7 b - - 100 80"), 0);
      chess_think_game(&g_think, &g);
      g_think.nodes = i;
      chess_engine_clear(e);
      chess_think(e, &g_think, &r);
      below += r.depth == 0 && chess_accepts_draw(r.best_score);
      assert_int_equal(chess_think_play(&g, &r), 0);
      assert_int_equal(g.end, r.depth == 0 ? CHESS_END_NONE :
                              CHESS_END_FIFTY);
    }

  assert_true(below > 0);
  assert_true(r.depth > 0);

  /* The claim comes with the move to play where that makes it */

  for (level = 1; level <= 5; level++)
    {
      assert_int_equal(chess_game_new_fen(&g,
                       "8/8/4k3/8/8/8/8/R3K3 b - - 99 80"), 0);
      turn(e, &g, level, 0, &r);
      assert_int_equal(g.end, CHESS_END_FIFTY);
      assert_int_equal(g.moves[0], r.move);
    }

  /* The best move found is the pawn's, which starts the count again: the
   * claim comes with another
   */

  assert_int_equal(chess_game_new_fen(&g,
                   "8/8/8/8/3k4/1R5p/8/K7 b - - 99 80"), 0);
  turn(e, &g, 8, 4, &r);
  assert_int_equal(CHESS_FROM(r.move), 23);
  assert_int_equal(g.end, CHESS_END_FIFTY);
  assert_int_not_equal(g.moves[0], r.move);

  /* A rook ahead, Ke2 the third time: the other side claims, 0 at most
   * for the phone; and that score is not the position's own, so the
   * table does not have it
   */

  assert_int_equal(chess_game_new_fen(&g,
                   "4k3/8/8/8/8/8/8/R3K3 w - - 0 1"), 0);
  play(&g, "e1e2 e8e7 e2e1 e7e8 e1e2 e8e7 e2e1 e7e8");
  chess_think_game(&g_think, &g);
  g_think.level = 8;
  g_think.only = CHESS_MOVE(4, 12, CHESS_PLAIN);
  for (i = 1; i <= 4; i++)
    {
      g_think.depth = i;
      chess_engine_clear(e);
      chess_think(e, &g_think, &r);
      assert_int_equal(r.move, g_think.only);
      assert_true(r.score <= 0);
    }

  assert_int_equal(chess_game_play(&g, r.move), 0);
  buckets = chess_engine_table(e, &table) / sizeof(*b) / 4;
  b = (FAR struct chess_entry_s *)table +
      ((uint32_t)g.pos.hash & (buckets - 1)) * 4;
  for (i = 0; i < 4; i++)
    {
      assert_true(b[i].flags == 0 ||
                  b[i].check != (uint16_t)(g.pos.hash >> 48));
    }

  /* The fifth time is a draw nobody claims */

  assert_int_equal(chess_game_new_fen(&g,
                   "4k3/8/8/8/8/8/8/R3K3 w - - 0 1"), 0);
  for (i = 0; i < 3; i++)
    {
      play(&g, "e1e2 e8e7 e2e1 e7e8");
    }

  play(&g, "e1e2 e8e7 e2e1");
  chess_think_game(&g_think, &g);
  g_think.level = 8;
  g_think.depth = 4;
  g_think.only = CHESS_MOVE(52, 60, CHESS_PLAIN);
  chess_think(e, &g_think, &r);
  assert_int_equal(r.move, g_think.only);
  assert_int_equal(r.score, 0);

  /* A check for ever: 0 is all there is.  The side a rook behind claims
   * the third time; the side ahead plays on, for the other to claim.
   */

  assert_int_equal(chess_game_new_fen(&g, checks), 0);
  assert_true(chess_evaluate(&g.pos) < -100);
  play(&g, "h5e8 g8h7 e8h5 h7g8 h5e8 g8h7 e8h5 h7g8");
  turn(e, &g, 8, 5, &r);
  assert_int_equal(r.best_score, 0);
  assert_int_equal(g.end, CHESS_END_REPETITION);
  assert_int_equal(g.plies, 8);

  assert_int_equal(chess_game_new_fen(&g, checks), 0);
  play(&g, "h5e8 g8h7 e8h5 h7g8 h5e8 g8h7 e8h5 h7g8 h5e8");
  assert_int_equal(chess_game_claim_allowed(&g), CHESS_CLAIM_REPETITION);
  turn(e, &g, 8, 5, &r);
  assert_int_equal(r.best_score, 0);
  assert_int_equal(g.end, CHESS_END_NONE);
  assert_int_equal(g.plies, 10);

  /* A move not legal, as of a think on another position: no claim made
   * on its score; a game over
   */

  assert_int_equal(chess_game_new_fen(&g,
                   "4k3/8/8/8/8/8/8/R3K3 b - - 100 80"), 0);
  r.best_score = -500;
  r.move = CHESS_MOVE(12, 36, CHESS_PLAIN);
  assert_int_equal(chess_think_play(&g, &r), -EINVAL);
  assert_int_equal(g.end, CHESS_END_NONE);
  assert_int_equal(g.plies, 0);
  assert_int_equal(chess_game_resign(&g, CHESS_WHITE), 0);
  r.move = CHESS_MOVE(60, 52, CHESS_PLAIN);
  assert_int_equal(chess_think_play(&g, &r), -EPERM);
  chess_engine_free(e);
}

static void test_engine_margins(FAR void **state)
{
  static const char *const where[] =
    {
      CHESS_FEN_START, MIDDLE, ENDING
    };

  FAR struct chess_engine_s *none = chess_engine_new(0);
  FAR struct chess_engine_s *e = chess_engine_new(TABLE);
  FAR const struct chess_level_s *l;
  struct chess_result_s best;
  struct chess_result_s r;
  struct chess_result_s one;
  uint16_t first;
  bool differ;
  uint32_t seed;
  size_t i;
  int level;

  assert_non_null(none);
  assert_non_null(e);
  for (i = 0; i < sizeof(where) / sizeof(where[0]); i++)
    {
      for (level = 1; level <= 5; level++)
        {
          l = chess_level(level);

          /* The best at the level's depth, with no margin, and no table */

          think(none, where[i], 8, l->depth, 0, 0, &best);
          differ = false;
          first = CHESS_NOMOVE;
          for (seed = 1; seed <= 4; seed++)
            {
              chess_engine_clear(e);
              think(e, where[i], level, 0, seed, 0, &r);
              assert_int_equal(r.depth, l->depth);
              assert_int_equal(r.best_score, best.best_score);
              assert_true(r.choices >= 1);

              /* The move's own score, searched alone */

              memset(&g_think, 0, sizeof(g_think));
              fen(&g_think.pos, where[i]);
              g_think.level = 8;
              g_think.depth = l->depth;
              g_think.only = r.move;
              chess_think(none, &g_think, &one);
              assert_int_equal(one.move, r.move);
              assert_int_equal(one.score, r.score);
              assert_true(one.score >= best.best_score - l->margin);

              /* The same seed, the same move */

              chess_engine_clear(e);
              think(e, where[i], level, 0, seed, 0, &one);
              assert_int_equal(one.move, r.move);
              if (first == CHESS_NOMOVE)
                {
                  first = r.move;
                }
              else if (r.move != first)
                {
                  differ = true;
                }
            }

          /* From the start, the seeds choose among several */

          if (i == 0 && level <= 3)
            {
              assert_true(differ);
            }
        }
    }

  /* Levels by time make no mistakes, nor vary where not asked to */

  for (level = 6; level <= 8; level++)
    {
      think(e, MIDDLE, level, 3, 9, 0, &r);
      assert_int_equal(r.move, r.best);
      assert_int_equal(r.choices, 0);
    }

  chess_engine_free(none);
  chess_engine_free(e);
}

/* A game's first moves as the phone plays them at a level by time, for
 * seed, against the engine without variation: the key of the position
 * they reach
 */

static uint64_t opening(FAR struct chess_engine_s *e, int colour,
                        uint32_t seed)
{
  static struct chess_game_s g;
  struct chess_result_s r;
  int ply;

  chess_game_new(&g);
  chess_engine_clear(e);
  for (ply = 0; ply < 2 * CHESS_VARY_MOVES; ply++)
    {
      chess_think_game(&g_think, &g);
      assert_int_equal(g_think.vary, CHESS_VARY);
      if (g.pos.side != colour)
        {
          g_think.vary = 0;
        }

      g_think.level = 8;
      g_think.seed = lcg(&seed);
      g_think.nodes = 1500;
      chess_think(e, &g_think, &r);
      assert_int_equal(chess_think_play(&g, &r), 0);
      assert_int_equal(g.result, CHESS_ONGOING);
    }

  /* The phone's next move does not vary */

  chess_think_game(&g_think, &g);
  assert_int_equal(g_think.vary, 0);
  return g.pos.hash;
}

/* Levels 6 to 8 vary the opening: at random a move a little below the
 * best, never by more than asked, for hardly a search more; never where
 * a mate or a piece is at stake
 */

static void test_engine_vary(FAR void **state)
{
  static const char *const opened =
    "rnbqkb1r/pp1ppppp/2p4n/8/5P2/6P1/PPPPPK1P/RNBQ1BNR b kq - 0 5";

  /* Mates of several lengths seen at once: the first two give one in
   * two moves, the others take one in three
   */

  static const char *const mates[] =
    {
      "8/8/8/7Q/2R1K3/8/k7/8 w - - 0 1",
      "8/5k2/8/5K2/Q3R3/8/8/8 w - - 0 1",
      "2k5/8/4K3/7Q/8/8/7R/8 b - - 0 1",
      "8/5K2/8/8/8/2R5/8/2k4Q b - - 0 1"
    };

  static struct chess_game_s g;
  FAR struct chess_engine_s *e = chess_engine_new(TABLE);
  FAR struct chess_engine_s *none = chess_engine_new(0);
  struct chess_moves_s seen;
  struct chess_result_s best;
  struct chess_result_s r;
  struct chess_result_s again;
  struct chess_pos_s pos;
  uint64_t keys[8];
  uint64_t nodes = 0;
  uint32_t seed;
  int furthest = 0;
  int vary;
  int count = 0;
  int part = 0;
  int level;
  int side;
  int i;
  int k;

  assert_non_null(e);
  assert_non_null(none);

  /* The start: the score is the move's own, within CHESS_VARY of the
   * best, and one seed gives one move
   */

  fen(&pos, CHESS_FEN_START);
  think(none, CHESS_FEN_START, 8, 3, 0, 0, &best);
  seen.n = 0;
  for (seed = 1; seed <= 40; seed++)
    {
      ask(CHESS_FEN_START, 8, 3, seed, 0);
      g_think.vary = CHESS_VARY;
      chess_engine_clear(none);
      chess_think(none, &g_think, &r);
      nodes += r.nodes;
      assert_int_equal(r.depth, 3);
      assert_int_equal(r.move, r.best);
      assert_int_equal(r.score, r.best_score);
      assert_int_equal(alone(none, &pos, r.move, 3), r.score);
      assert_true(r.score >= best.score - CHESS_VARY);
      if (best.score - r.score > furthest)
        {
          furthest = best.score - r.score;
        }

      for (i = 0; i < seen.n && seen.move[i] != r.move; i++)
        {
        }

      if (i == seen.n)
        {
          seen.move[seen.n++] = r.move;
        }

      chess_engine_clear(none);
      chess_think(none, &g_think, &again);
      assert_int_equal(again.move, r.move);
      assert_int_equal(again.nodes, r.nodes);
    }

  assert_true(seen.n >= 4);
  assert_true(furthest > 0);

  /* No exact scores but the one played: a tenth more to search at most */

  assert_true(nodes < (uint64_t)best.nodes * 44);

  /* By as much as asked, whatever that is, and never more */

  count = 0;
  for (vary = 1; vary <= 40; vary++)
    {
      for (seed = 1; seed <= 20; seed++)
        {
          ask(CHESS_FEN_START, 8, 2, seed, 0);
          g_think.vary = vary;
          chess_think(e, &g_think, &r);
          i = alone(none, &pos, CHESS_NOMOVE, 2) - r.score;
          assert_in_range(i, 0, vary);
          count += i == vary;
        }
    }

  assert_true(count > 0);

  /* Stopped in the middle of a half-move, with a move just found better:
   * its score is still its own, at the depth it was found
   */

  fen(&pos, opened);
  for (count = 200; count <= 4000; count += 100)
    {
      ask(opened, 8, 0, count, count);
      g_think.vary = 50;
      chess_engine_clear(none);
      chess_think(none, &g_think, &r);
      assert_true(r.stopped);
      if (alone(none, &pos, r.move, r.depth) != r.score)
        {
          assert_int_equal(alone(none, &pos, r.move, r.depth + 1), r.score);
          part++;
        }
    }

  assert_true(part > 0);

  /* The nearest mate, and the longest way to one's own, whatever the
   * seed and by however much; a queen left to take is taken
   */

  for (seed = 1; seed <= 20; seed++)
    {
      for (i = 0; i < 4; i++)
        {
          ask(mates[i], 8, 4, seed, 0);
          g_think.vary = 255;
          chess_think(none, &g_think, &r);
          assert_int_equal(r.score, i < 2 ? CHESS_MATE - 3 :
                                            6 - CHESS_MATE);
        }

      ask("4k3/8/8/3q4/8/8/3R4/4K3 w - - 0 1", 8, 3, seed, 0);
      g_think.vary = CHESS_VARY;
      chess_think(e, &g_think, &r);
      assert_int_equal(r.move, CHESS_MOVE(11, 35, CHESS_CAPTURE));
    }

  /* A level with mistakes, or one move asked for: no more than it had */

  for (level = 1; level <= 5; level++)
    {
      ask(MIDDLE, level, 0, level, 0);
      chess_engine_clear(e);
      chess_think(e, &g_think, &r);
      g_think.vary = CHESS_VARY;
      chess_engine_clear(e);
      chess_think(e, &g_think, &again);
      assert_memory_equal(&again, &r, sizeof(r));
    }

  for (seed = 1; seed <= 10; seed++)
    {
      ask(CHESS_FEN_START, 8, 3, seed, 0);
      g_think.vary = 255;
      g_think.only = CHESS_MOVE(12, 28, CHESS_DOUBLE);
      chess_think(none, &g_think, &r);
      g_think.vary = 0;
      chess_think(none, &g_think, &again);
      assert_int_equal(again.score, r.score);

      /* One not legal: every move searched, the best played */

      g_think.vary = 255;
      g_think.only = CHESS_MOVE(12, 36, CHESS_PLAIN);
      chess_think(none, &g_think, &r);
      assert_int_equal(r.score, best.score);
    }

  /* A game from the start position is asked to vary for its first moves,
   * either side; one from a position set up is not
   */

  chess_game_new(&g);
  for (i = 0; i < 2 * CHESS_VARY_MOVES + 2; i++)
    {
      chess_think_game(&g_think, &g);
      assert_int_equal(g_think.vary,
                       i < 2 * CHESS_VARY_MOVES ? CHESS_VARY : 0);
      chess_legal(&g.pos, &seen);
      assert_int_equal(chess_game_play(&g, seen.move[0]), 0);
    }

  assert_int_equal(chess_game_new_fen(&g, CHESS_FEN_START), 0);
  chess_think_game(&g_think, &g);
  assert_int_equal(g_think.vary, 0);

  /* So two games do not open alike, against one who always answers the
   * same; with the same seeds they do
   */

  for (side = CHESS_WHITE; side <= CHESS_BLACK; side++)
    {
      count = 0;
      for (i = 0; i < 8; i++)
        {
          keys[i] = opening(e, side, i + 1);
          for (k = 0; k < i && keys[k] != keys[i]; k++)
            {
            }

          count += k == i;
        }

      assert_true(count >= 7);
      assert_true(opening(e, side, 1) == keys[0]);
    }

  chess_engine_free(none);
  chess_engine_free(e);
}

/* A think stopped before its first half-move ends plays the best of the
 * moves it looked at, at every level: here the first in order is a
 * capture that loses the queen
 */

static void test_engine_first_half_move(FAR void **state)
{
  static const char *const text =
    "r1bq1kn1/4bp1Q/2pp2n1/ppP3p1/1P1P4/2N1PN2/P4PPP/R1B1KB1R w KQ a6 "
    "0 13";

  FAR struct chess_engine_s *e = chess_engine_new(TABLE);
  FAR struct chess_engine_s *none = chess_engine_new(0);
  struct chess_result_s r;
  struct chess_result_s whole;
  struct chess_pos_s pos;
  struct chess_pos_s start;
  struct fake_clock_s c;
  uint32_t nodes;
  int same = 0;
  int better = 0;
  int best;
  int first;
  int level;
  int last;

  assert_non_null(e);
  assert_non_null(none);
  fen(&pos, text);
  best = alone(none, &pos, CHESS_NOMOVE, 1);
  for (level = 1; level <= CHESS_LEVEL_MAX; level += 7)
    {
      /* Stopped before any move was searched, the first in order: it
       * loses
       */

      chess_engine_clear(e);
      think(e, text, level, 0, 1, 1, &r);
      assert_int_equal(r.depth, 0);
      first = alone(none, &pos, r.move, 1);
      assert_true(first < best - 500);

      /* Stopped later, never a worse one, and its score its own */

      last = first;
      for (nodes = 500; nodes <= 4000; nodes += 500)
        {
          chess_engine_clear(e);
          think(e, text, level, 0, 1, nodes, &r);
          assert_int_equal(r.depth, 0);
          assert_true(r.stopped);
          assert_int_equal(alone(none, &pos, r.move, 1), r.score);
          assert_true(r.score >= last);
          last = r.score;
        }

      assert_true(last > first + 300);
    }

  /* Stopped in a later one, a level with a margin keeps to the last
   * that ended: its scores alone are all known
   */

  for (nodes = 200; nodes <= 2200; nodes += 100)
    {
      think(none, CHESS_FEN_START, 4, 0, 1, nodes, &r);
      assert_true(r.stopped);
      assert_true(r.depth >= 1);
      start = g_think.pos;
      assert_int_equal(alone(none, &start, r.best, r.depth), r.best_score);
      assert_int_equal(alone(none, &start, r.move, r.depth), r.score);
    }

  /* The same where the half-move it is in has already found a better move,
   * which a level with no margin takes: here the second half-move, after
   * 3,400 positions at level 5, 5,100 at level 4, 5,500 at level 3
   */

  fen(&start, MIDDLE);
  for (level = 3; level <= 5; level++)
    {
      for (nodes = 4000; nodes <= 7000; nodes += 500)
        {
          think(none, MIDDLE, level, 0, 1, nodes, &r);
          assert_true(r.stopped);
          assert_true(r.depth >= 1);
          assert_int_equal(alone(none, &start, r.best, r.depth),
                           r.best_score);
          assert_int_equal(alone(none, &start, r.move, r.depth), r.score);
        }
    }

  /* A level with no margin takes that move, its score from the half-move
   * it is in; the same move as before keeps the score of the last that
   * ended, as a better one may be left to find
   */

  for (nodes = 500; nodes <= 7000; nodes += 250)
    {
      chess_engine_clear(none);
      think(none, MIDDLE, 8, 0, 1, nodes, &r);
      assert_true(r.stopped);
      if (r.depth > 0)
        {
          chess_engine_clear(none);
          think(none, MIDDLE, 8, r.depth, 1, 0, &whole);
          if (r.best == whole.best)
            {
              assert_int_equal(r.best_score, whole.best_score);
              same++;
            }
          else
            {
              assert_int_equal(alone(none, &start, r.best, r.depth + 1),
                               r.best_score);
              better++;
            }
        }
    }

  assert_true(same > 0);
  assert_true(better > 0);

  /* The same by level 1's longest think */

  memset(&c, 0, sizeof(c));
  c.jump = chess_level(1)->ms;
  c.jump_at = 13;
  memset(&g_think, 0, sizeof(g_think));
  g_think.pos = pos;
  g_think.level = 1;
  g_think.clock = fake_now;
  g_think.clock_arg = &c;
  chess_engine_clear(e);
  chess_think(e, &g_think, &r);
  assert_int_equal(r.depth, 0);
  assert_true(r.stopped);
  assert_true(r.nodes <= 13 * 256);
  assert_true(r.score > first + 300);
  chess_engine_free(none);
  chess_engine_free(e);
}

static void test_engine_cancel(FAR void **state)
{
  FAR struct chess_engine_s *e = chess_engine_new(TABLE);
  struct chess_result_s r;
  struct fake_clock_s c;
  struct chess_pos_s pos;
  int level;
  int i;

  assert_non_null(e);
  fen(&pos, KIWIPETE);

  /* Cancelled before it starts: a legal move, at once */

  memset(&c, 0, sizeof(c));
  c.cancel = true;
  memset(&g_think, 0, sizeof(g_think));
  g_think.pos = pos;
  g_think.level = 8;
  g_think.cancel = &c.cancel;
  g_think.nodes = 100000;
  chess_think(e, &g_think, &r);
  assert_true(chess_is_legal(&pos, r.move));
  assert_int_equal(r.depth, 0);
  assert_true(r.stopped);
  assert_true(r.nodes <= 2);

  /* Cancelled in the middle (the clock's 40th look sets the flag): the
   * last complete iteration's move
   */

  memset(&c, 0, sizeof(c));
  c.cancel_at = 40;
  g_think.nodes = 0;
  g_think.clock = fake_now;
  g_think.clock_arg = &c;
  chess_think(e, &g_think, &r);
  assert_true(chess_is_legal(&pos, r.move));
  assert_true(r.stopped);
  assert_true(r.depth >= 1);
  assert_true(r.nodes <= 41 * 256 + 2);

  /* Out of time: level 6's 5 s, a second a look */

  memset(&c, 0, sizeof(c));
  c.step = 1000;
  g_think.cancel = NULL;
  g_think.level = 6;
  chess_think(e, &g_think, &r);
  assert_true(chess_is_legal(&pos, r.move));
  assert_true(r.ms <= 5000 + 1000);
  assert_true(c.looks <= 8);

  /* Out of time in the middle of an iteration, a level's own cap: the
   * clock stands still, then jumps to it; the search ends at that look,
   * in an opening varied too
   */

  g_think.vary = CHESS_VARY;
  for (level = 3; level <= CHESS_LEVEL_MAX; level++)
    {
      memset(&c, 0, sizeof(c));
      c.jump = chess_level(level)->ms;
      c.jump_at = 8;
      g_think.level = level;
      chess_engine_clear(e);
      chess_think(e, &g_think, &r);
      assert_true(chess_is_legal(&pos, r.move));
      assert_true(r.stopped);
      assert_in_range(r.nodes, 256, 8 * 256);
      assert_int_equal(r.ms, c.jump);
    }

  /* A millisecond short of the cap: not stopped there */

  memset(&c, 0, sizeof(c));
  c.jump = chess_level(3)->ms - 1;
  c.jump_at = 8;
  g_think.level = 3;
  chess_engine_clear(e);
  chess_think(e, &g_think, &r);
  assert_false(r.stopped);
  assert_true(r.nodes > 9 * 256);

  /* Out of nodes */

  g_think.level = 6;
  g_think.clock = NULL;
  g_think.nodes = 3000;
  chess_think(e, &g_think, &r);
  assert_true(chess_is_legal(&pos, r.move));
  assert_true(r.nodes <= 3001);
  assert_true(r.stopped);

  /* No clock and no limit: a level by time stops by itself; with nodes to
   * end it, it goes as far as they last
   */

  think(e, ENDING, 8, 0, 1, 0, &r);
  assert_int_equal(r.depth, 5);
  assert_false(r.stopped);
  think(e, ENDING, 8, 0, 1, 60000, &r);
  assert_true(r.depth > 5);
  assert_true(r.stopped);

  /* No half-move starts after 40 % of the time, the level's or a shorter
   * one asked: the clock's second look is before the second half-move
   */

  for (i = 0; i < 4; i++)
    {
      ask(ENDING, 6, 0, 1, 2000);
      memset(&c, 0, sizeof(c));
      g_think.ms = i < 2 ? 9000 : 1000;
      c.jump = (i < 2 ? 5000 : 1000) * 40 / 100 - (i & 1);
      c.jump_at = 2;
      g_think.clock = fake_now;
      g_think.clock_arg = &c;
      chess_engine_clear(e);
      chess_think(e, &g_think, &r);
      assert_int_equal(r.stopped, i & 1);
      if ((i & 1) == 0)
        {
          assert_int_equal(r.depth, 1);
        }
      else
        {
          assert_true(r.depth > 1);
        }
    }

  /* A depth asked for is searched whatever the level's time, but not
   * past a time asked for too
   */

  for (i = 0; i < 2; i++)
    {
      ask(ENDING, 1, 4, 1, 0);
      memset(&c, 0, sizeof(c));
      c.step = 1000;
      g_think.ms = i * 1000;
      g_think.clock = fake_now;
      g_think.clock_arg = &c;
      chess_engine_clear(e);
      chess_think(e, &g_think, &r);
      assert_int_equal(r.stopped, i);
      assert_int_equal(r.depth == 4, i == 0);
    }

  chess_engine_free(e);
}

/* What a think counts, and the one move it is asked for */

static void test_engine_only(FAR void **state)
{
  FAR struct chess_engine_s *e = chess_engine_new(TABLE);
  struct chess_result_s r;
  struct chess_result_s all;

  assert_non_null(e);

  /* e4, one half-move, nothing to take: one position */

  memset(&g_think, 0, sizeof(g_think));
  fen(&g_think.pos, CHESS_FEN_START);
  g_think.level = 1;
  g_think.depth = 1;
  g_think.only = CHESS_MOVE(12, 28, CHESS_DOUBLE);
  chess_think(e, &g_think, &r);
  assert_int_equal(r.move, g_think.only);
  assert_int_equal(r.nodes, 1);

  /* At a level's own depth, not a half-move alone */

  g_think.level = 4;
  g_think.depth = 0;
  chess_think(e, &g_think, &r);
  assert_int_equal(r.move, g_think.only);
  assert_int_equal(r.depth, 3);

  /* One not legal: every move searched, no mistakes */

  g_think.only = CHESS_MOVE(12, 36, CHESS_PLAIN);
  chess_engine_clear(e);
  chess_think(e, &g_think, &r);
  think(e, CHESS_FEN_START, 8, 3, 0, 0, &all);
  assert_int_equal(r.depth, 3);
  assert_int_equal(r.move, r.best);
  assert_int_equal(r.score, all.score);
  chess_engine_free(e);
}

/* The most legal moves found for a position the rules take: 241 */

static void test_engine_many_moves(FAR void **state)
{
  static const char *const text =
    "kbQ1QQ1K/nbQ4Q/Q4Q2/3Q4/1Q4Q1/4Q3/2Q4Q/Q4Q2 w - - 0 1";

  FAR struct chess_engine_s *e = chess_engine_new(CHESS_TABLE_MIN);
  struct chess_moves_s moves;
  struct chess_result_s r;
  struct chess_pos_s pos;
  int level;

  assert_non_null(e);
  fen(&pos, text);
  assert_int_equal(chess_legal(&pos, &moves), 241);
  for (level = 1; level <= CHESS_LEVEL_MAX; level++)
    {
      think(e, text, level, 0, level, 3000, &r);
      assert_true(chess_is_legal(&pos, r.move));
    }

  chess_engine_free(e);
}

/* The real thing: another thread sets the flag 50 ms into level 8's 20 s
 * and the think returns soon after
 */

static FAR void *canceller(FAR void *arg)
{
  usleep(50000);
  atomic_store((FAR atomic_bool *)arg, true);
  return NULL;
}

static void test_engine_cancel_thread(FAR void **state)
{
  FAR struct chess_engine_s *e = chess_engine_new(TABLE);
  atomic_bool cancel = false;
  struct chess_result_s r;
  struct chess_pos_s pos;
  pthread_t thread;
  uint32_t start;

  assert_non_null(e);
  fen(&pos, KIWIPETE);
  memset(&g_think, 0, sizeof(g_think));
  g_think.pos = pos;
  g_think.level = 8;
  g_think.clock = real_now;
  g_think.cancel = &cancel;
  start = real_now(NULL);
  assert_int_equal(pthread_create(&thread, NULL, canceller, &cancel), 0);
  chess_think(e, &g_think, &r);
  assert_int_equal(pthread_join(thread, NULL), 0);
  assert_true(real_now(NULL) - start < 2000);
  assert_true(chess_is_legal(&pos, r.move));
  assert_true(r.stopped);
  chess_engine_free(e);
}

static void test_engine_games(FAR void **state)
{
  FAR struct chess_engine_s *e = chess_engine_new(TABLE);

  assert_non_null(e);
  games(e, 8, 120, 1500);
  chess_engine_free(e);
}

/* The table: one bucket, every position on it; then full of noise; then
 * entries that match the positions searched, with moves not legal
 * there.  None ever gives an illegal move, and mates are still found.
 */

static void test_engine_table(FAR void **state)
{
  FAR struct chess_engine_s *tiny = chess_engine_new(32);
  FAR struct chess_engine_s *e = chess_engine_new(CHESS_TABLE_MIN);
  struct chess_result_s r;
  FAR uint8_t *bytes;
  FAR void *table;
  uint32_t seed = 3;
  size_t size;
  size_t k;
  size_t i;
  int round;

  assert_non_null(tiny);
  assert_non_null(e);
  assert_int_equal(chess_engine_table(tiny, &table), 32);
  for (i = 0; i < sizeof(g_mate2) / sizeof(g_mate2[0]); i++)
    {
      think(tiny, g_mate2[i], 8, 4, 1, 0, &r);
      assert_int_equal(r.score, CHESS_MATE - 3);
    }

  games(tiny, 4, 80, 1500);

  size = chess_engine_table(e, &table);
  assert_int_equal(size, CHESS_TABLE_MIN);
  bytes = table;
  for (round = 0; round < 3; round++)
    {
      for (k = 0; k < size; k++)
        {
          bytes[k] = (uint8_t)lcg(&seed);
        }

      for (i = 0; i < sizeof(g_positions) / sizeof(g_positions[0]); i++)
        {
          struct chess_pos_s pos;

          fen(&pos, g_positions[i]);
          think(e, g_positions[i], 8, 4, 1, 0, &r);
          assert_true(chess_is_legal(&pos, r.move));
        }
    }

  /* Collisions: entries that match, with moves not legal here */

  for (round = 0; round < 4; round++)
    {
      for (i = 0; i < sizeof(g_positions) / sizeof(g_positions[0]); i++)
        {
          struct chess_pos_s pos;

          fen(&pos, g_positions[i]);
          poison(e, &pos, &seed);
          think(e, g_positions[i], 1 + (round + i) % 8, 3, 1, 0, &r);
          assert_true(chess_is_legal(&pos, r.move));
          assert_true(chess_is_legal(&pos, r.best));
        }
    }

  games(e, 2, 60, 1500);

  /* Cleared, the noise is gone before the next think */

  for (k = 0; k < size; k++)
    {
      bytes[k] = (uint8_t)lcg(&seed);
    }

  chess_engine_clear(e);
  for (i = 0; i < sizeof(g_mate2) / sizeof(g_mate2[0]); i++)
    {
      think(e, g_mate2[i], 8, 4, 1, 0, &r);
      assert_int_equal(r.score, CHESS_MATE - 3);
    }

  chess_engine_free(tiny);
  chess_engine_free(e);
}

/* The table changes how fast a score is found, not the score: the same
 * with and without it, cold and warm, mates by their distance too; and
 * its entries are true, also those a stopped think left
 */

static void test_engine_table_scores(FAR void **state)
{
  FAR struct chess_engine_s *e = chess_engine_new(TABLE);
  FAR struct chess_engine_s *none = chess_engine_new(0);
  struct chess_result_s r;
  struct chess_result_s fresh;
  struct chess_pos_s pos;
  FAR uint8_t *bytes;
  FAR void *table;
  uint32_t nodes;
  size_t size;
  size_t i;

  assert_non_null(e);
  assert_non_null(none);
  for (i = 0; i < sizeof(g_scored) / sizeof(g_scored[0]); i++)
    {
      fen(&pos, g_scored[i].fen);
      chess_engine_clear(e);
      think(e, g_scored[i].fen, 8, g_scored[i].depth, 0, 0, &r);
      assert_int_equal(r.score,
                       alone(none, &pos, CHESS_NOMOVE, g_scored[i].depth));
      think(e, g_scored[i].fen, 8, g_scored[i].depth, 0, 0, &r);
      assert_int_equal(r.score,
                       alone(none, &pos, CHESS_NOMOVE, g_scored[i].depth));
    }

  /* The entries of the positions one and two half-moves on */

  for (i = 0; i < sizeof(g_mate2) / sizeof(g_mate2[0]); i++)
    {
      fen(&pos, g_mate2[i]);
      chess_engine_clear(e);
      think(e, g_mate2[i], 8, 3, 0, 0, &r);
      assert_true(entries(e, none, &pos, 2) > 20);
    }

  fen(&pos, ENDING);
  chess_engine_clear(e);
  think(e, ENDING, 8, 3, 0, 0, &r);
  assert_true(entries(e, none, &pos, 2) > 20);

  for (nodes = 200; nodes <= 1000; nodes += 100)
    {
      chess_engine_clear(e);
      think(e, ENDING, 8, 4, 0, nodes, &r);
      assert_true(r.stopped);
      assert_true(entries(e, none, &pos, 2) > 20);
    }

  /* Cleared, the engine thinks as a new one: the table full of entries,
   * the moves' order learnt from another game
   */

  think(e, CHESS_FEN_START, 8, 5, 0, 0, &r);
  size = chess_engine_table(e, &table);
  bytes = table;
  memset(bytes, 0xff, size);
  chess_engine_clear(e);
  think(e, CHESS_FEN_START, 8, 5, 0, 0, &r);
  chess_engine_free(e);
  e = chess_engine_new(TABLE);
  assert_non_null(e);
  think(e, CHESS_FEN_START, 8, 5, 0, 0, &fresh);
  assert_int_equal(r.nodes, fresh.nodes);
  assert_int_equal(r.move, fresh.move);
  assert_int_equal(r.score, fresh.score);
  chess_engine_free(none);
  chess_engine_free(e);
}

/* chessbench's positions on this computer, with PNUT_CHESS_BENCH=1 */

static void test_engine_bench(FAR void **state)
{
  FAR struct chess_engine_s *e;
  struct chess_result_s r;
  char lan[CHESS_LAN_MAX];
  uint64_t nodes = 0;
  uint64_t ms = 0;
  int depth;
  int i;

  if (!bench())
    {
      skip();
    }

  e = chess_engine_new(TABLE);
  assert_non_null(e);
  for (i = 0; i < CHESS_BENCH_COUNT; i++)
    {
      memset(&g_think, 0, sizeof(g_think));
      fen(&g_think.pos, chess_bench(i, &depth));
      g_think.level = 8;
      g_think.depth = depth;
      g_think.clock = real_now;
      chess_engine_clear(e);
      chess_think(e, &g_think, &r);
      chess_lan(r.move, lan);
      printf("%d depth %d: %u nodes, %u ms, %s\n", i + 1, r.depth,
             (unsigned)r.nodes, (unsigned)r.ms, lan);
      nodes += r.nodes;
      ms += r.ms;
    }

  printf("all: %llu nodes, %llu ms, %llu nodes/s\n",
         (unsigned long long)nodes, (unsigned long long)ms,
         (unsigned long long)(ms != 0 ? nodes * 1000 / ms : 0));
  chess_engine_free(e);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_engine_levels),
    cmocka_unit_test(test_engine_evaluate),
    cmocka_unit_test(test_engine_mate_in_one),
    cmocka_unit_test(test_engine_mate_in_two),
    cmocka_unit_test(test_engine_free_piece),
    cmocka_unit_test(test_engine_quiescence),
    cmocka_unit_test(test_engine_no_move),
    cmocka_unit_test(test_engine_draws),
    cmocka_unit_test(test_engine_fifty),
    cmocka_unit_test(test_engine_claims),
    cmocka_unit_test(test_engine_margins),
    cmocka_unit_test(test_engine_vary),
    cmocka_unit_test(test_engine_first_half_move),
    cmocka_unit_test(test_engine_cancel),
    cmocka_unit_test(test_engine_only),
    cmocka_unit_test(test_engine_many_moves),
    cmocka_unit_test(test_engine_cancel_thread),
    cmocka_unit_test(test_engine_games),
    cmocka_unit_test(test_engine_table),
    cmocka_unit_test(test_engine_table_scores),
    cmocka_unit_test(test_engine_bench),
  };

  return cmocka_run_group_tests_name("chessengine", tests, NULL, NULL);
}

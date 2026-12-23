/****************************************************************************
 * pnut-os/tests/unit/test_chess.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Chess's rules (chess.c, chessfen.c): moves counted from the start and
 * from well-known positions (perft) against their published counts, and
 * move by move against the tests' own second generator (chess_ref.c),
 * a move made and unmade leaving the position bit for bit, the hash kept
 * as moves are made, castling, en passant, check, mate, stalemate, the
 * dead positions, FEN read and written, the engine's faster moves
 * (chess_pseudo()) the same as the legal ones.  Deeper counts run with
 * PNUT_CHESS_DEEP=1 in the environment (minutes, not seconds).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <cmocka.h>

#include "chess.h"
#include "chess_ref.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define POS2 "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/" \
                 "R3K2R w KQkq - 0 1"
#define POS3     "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1"
#define POS4     "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/" \
                 "R2Q1RK1 w kq - 0 1"
#define POS4M    "r2q1rk1/pP1p2pp/Q4n2/bbp1p3/Np6/1B3NBn/pPPP1PPP/" \
                 "R3K2R b KQ - 0 1"
#define POS5     "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8"
#define POS6     "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/" \
                 "1PP1QPPP/R4RK1 w - - 0 10"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A position and its published counts, depth 1 on */

struct known_s
{
  FAR const char *fen;
  int fast;                     /* Depth counted in the default run */
  int deep;                     /* Depth counted with PNUT_CHESS_DEEP */
  uint64_t count[7];
};

/* A position and its count at one depth */

struct corner_s
{
  FAR const char *fen;
  int depth;
  uint64_t count;
};

/* A position, whether it is dead, whether each side can mate */

struct dead_s
{
  FAR const char *fen;
  bool dead;
  bool white;
  bool black;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The positions of the Chess Programming Wiki's "Perft Results" page,
 * with their counts
 */

static const struct known_s g_known[] =
{
  {
    CHESS_FEN_START, 4, 6,
    {
      20, 400, 8902, 197281, 4865609, 119060324
    }
  },
  {
    POS2, 3, 5,
    {
      48, 2039, 97862, 4085603, 193690690
    }
  },
  {
    POS3, 5, 6,
    {
      14, 191, 2812, 43238, 674624, 11030083
    }
  },
  {
    POS4, 4, 5,
    {
      6, 264, 9467, 422333, 15833292
    }
  },
  {
    POS4M, 3, 5,
    {
      6, 264, 9467, 422333, 15833292
    }
  },
  {
    POS5, 3, 5,
    {
      44, 1486, 62379, 2103487, 89941194
    }
  },
  {
    POS6, 3, 5,
    {
      46, 2079, 89890, 3894594, 164075551
    }
  },
};

/* Positions made to catch the rules' corners (a published perft suite):
 * an en passant capture that would leave the king in check, one that
 * gives check, castling that gives check, castling through check,
 * promotions out of check and with check; their counts at one depth
 */

static const struct corner_s g_corners[] =
{
  {
    "3k4/3p4/8/K1P4r/8/8/8/8 b - - 0 1", 6, 1134888
  },
  {
    "8/8/4k3/8/2p5/8/B2P2K1/8 w - - 0 1", 6, 1015133
  },
  {
    "8/8/1k6/2b5/2pP4/8/5K2/8 b - d3 0 1", 6, 1440467
  },
  {
    "5k2/8/8/8/8/8/8/4K2R w K - 0 1", 6, 661072
  },
  {
    "3k4/8/8/8/8/8/8/R3K3 w Q - 0 1", 6, 803711
  },
  {
    "r3k2r/1b4bq/8/8/8/8/7B/R3K2R w KQkq - 0 1", 4, 1274206
  },
  {
    "r3k2r/8/3Q4/8/8/5q2/8/R3K2R b KQkq - 0 1", 4, 1720476
  },
  {
    "2K2r2/4P3/8/8/8/8/8/3k4 w - - 0 1", 6, 3821001
  },
  {
    "8/8/1P2K3/8/2n5/1q6/8/5k2 b - - 0 1", 5, 1004658
  },
  {
    "4k3/1P6/8/8/8/8/K7/8 w - - 0 1", 6, 217342
  },
  {
    "8/P1k5/K7/8/8/8/8/8 w - - 0 1", 6, 92683
  },
  {
    "K1k5/8/P7/8/8/8/8/8 w - - 0 1", 6, 2217
  },
  {
    "8/k1P5/8/1K6/8/8/8/8 w - - 0 1", 7, 567584
  },
  {
    "8/8/2k5/5q2/5n2/8/5K2/8 b - - 0 1", 4, 23527
  },
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool deep(void)
{
  FAR const char *v = getenv("PNUT_CHESS_DEEP");

  return v != NULL && strcmp(v, "1") == 0;
}

static double now(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void fen(FAR struct chess_pos_s *pos, FAR const char *text)
{
  assert_int_equal(chess_fen_read(pos, text), 0);
}

/* The leaves of the tree depth plies deep; the nodes visited added to
 * *nodes
 */

static uint64_t perft(FAR struct chess_pos_s *pos, int depth,
                      FAR uint64_t *nodes)
{
  struct chess_moves_s moves;
  struct chess_undo_s undo;
  uint64_t total = 0;
  int i;

  chess_legal(pos, &moves);
  *nodes += 1;
  if (depth <= 1)
    {
      return depth == 1 ? moves.n : 1;
    }

  for (i = 0; i < moves.n; i++)
    {
      chess_make(pos, moves.move[i], &undo);
      total += perft(pos, depth - 1, nodes);
      chess_unmake(pos, &undo);
    }

  return total;
}

/* perft, checking at every node that the hash kept is the hash worked
 * out afresh, and that a move unmade leaves the position bit for bit
 */

static uint64_t perft_checked(FAR struct chess_pos_s *pos, int depth)
{
  struct chess_moves_s moves;
  struct chess_undo_s undo;
  struct chess_pos_s was;
  uint64_t total = 0;
  int i;

  assert_true(pos->hash == chess_hash(pos));
  chess_legal(pos, &moves);
  if (depth == 0)
    {
      return 1;
    }

  for (i = 0; i < moves.n; i++)
    {
      was = *pos;
      chess_make(pos, moves.move[i], &undo);
      total += perft_checked(pos, depth - 1);
      chess_unmake(pos, &undo);
      assert_memory_equal(pos, &was, sizeof(was));
    }

  return total;
}

/* A move of chess.c's as the reference generator writes it */

static void as_ref(uint16_t m, FAR struct ref_move_s *r)
{
  r->from = CHESS_FROM(m);
  r->to = CHESS_TO(m);
  r->promo = chess_promotion(m);
}

static int ref_cmp(FAR const void *a, FAR const void *b)
{
  FAR const struct ref_move_s *x = a;
  FAR const struct ref_move_s *y = b;

  return (x->from << 16 | x->to << 8 | x->promo) -
         (y->from << 16 | y->to << 8 | y->promo);
}

/* The same position in both generators: pieces, side, castling, the en
 * passant square
 */

static void same(FAR const struct chess_pos_s *pos,
                 FAR const struct ref_s *r)
{
  struct ref_s mine;

  ref_from(&mine, pos);
  assert_memory_equal(mine.sq, r->sq, sizeof(r->sq));
  assert_int_equal(mine.side, r->side);
  assert_int_equal(mine.castle, r->castle);
  assert_int_equal(mine.ep, r->ep);
}

/* The engine's moves (chess_pseudo(), each made and kept unless
 * chess_exposed()) are chess_legal()'s, in the same order; with noisy,
 * its captures and promotions alone
 */

static void pseudo_agrees(FAR struct chess_pos_s *pos,
                          FAR const struct chess_moves_s *moves)
{
  uint16_t out[CHESS_PSEUDO_MAX];
  struct chess_undo_s undo;
  int noisy;
  int n;
  int k;
  int i;

  for (noisy = 0; noisy <= 1; noisy++)
    {
      n = chess_pseudo(pos, noisy, out);
      assert_in_range(n, 0, CHESS_PSEUDO_MAX);
      k = 0;
      for (i = 0; i < n; i++)
        {
          chess_make(pos, out[i], &undo);
          if (!chess_exposed(pos))
            {
              out[k++] = out[i];
            }

          chess_unmake(pos, &undo);
        }

      n = 0;
      for (i = 0; i < moves->n; i++)
        {
          if (!noisy || chess_captures(moves->move[i]) ||
              chess_promotion(moves->move[i]) != 0)
            {
              assert_true(n < k);
              assert_int_equal(out[n], moves->move[i]);
              n++;
            }
        }

      assert_int_equal(n, k);
    }
}

/* Both generators give the same moves here, and each move leads both to
 * the same position: the number of moves
 */

static int agree(FAR struct chess_pos_s *pos)
{
  struct ref_move_s theirs[REF_MOVES_MAX];
  struct ref_move_s mine[REF_MOVES_MAX];
  struct chess_moves_s moves;
  struct chess_undo_s undo;
  struct ref_s r;
  struct ref_s after;
  int n;
  int i;

  ref_from(&r, pos);
  n = ref_moves(&r, theirs);
  chess_legal(pos, &moves);
  assert_int_equal(moves.n, n);
  pseudo_agrees(pos, &moves);
  for (i = 0; i < n; i++)
    {
      as_ref(moves.move[i], &mine[i]);
    }

  qsort(theirs, n, sizeof(theirs[0]), ref_cmp);
  qsort(mine, n, sizeof(mine[0]), ref_cmp);
  assert_memory_equal(mine, theirs, n * sizeof(mine[0]));

  for (i = 0; i < moves.n; i++)
    {
      as_ref(moves.move[i], &mine[0]);
      ref_play(&r, &mine[0], &after);
      chess_make(pos, moves.move[i], &undo);
      same(pos, &after);
      assert_true(pos->hash == chess_hash(pos));
      chess_unmake(pos, &undo);
    }

  return n;
}

/* Both generators' counts, divided by the first move */

static void divide(FAR const char *text, int depth)
{
  struct chess_moves_s moves;
  struct chess_undo_s undo;
  struct chess_pos_s pos;
  struct ref_s r;
  uint64_t nodes = 0;
  int i;

  fen(&pos, text);
  agree(&pos);
  chess_legal(&pos, &moves);
  for (i = 0; i < moves.n; i++)
    {
      chess_make(&pos, moves.move[i], &undo);
      ref_from(&r, &pos);
      assert_int_equal(perft(&pos, depth - 1, &nodes),
                       ref_perft(&r, depth - 1));
      chess_unmake(&pos, &undo);
    }
}

static uint32_t lcg(FAR uint32_t *state)
{
  *state = *state * 1103515245u + 12345u;
  return *state >> 8;
}

/****************************************************************************
 * Tests
 ****************************************************************************/

static void test_chess_start(FAR void **state)
{
  struct chess_moves_s moves;
  struct chess_pos_s pos;
  struct chess_pos_s read;
  char text[CHESS_FEN_MAX];

  chess_start(&pos);
  assert_int_equal(chess_fen_write(&pos, text, sizeof(text)),
                   strlen(CHESS_FEN_START));
  assert_string_equal(text, CHESS_FEN_START);
  fen(&read, CHESS_FEN_START);
  assert_memory_equal(&read, &pos, sizeof(pos));
  assert_int_equal(chess_legal(&pos, &moves), 20);
  assert_int_equal(chess_king(&pos, CHESS_WHITE), 4);
  assert_int_equal(chess_king(&pos, CHESS_BLACK), 60);
  assert_int_equal(chess_at(&pos, 3), CHESS_QUEEN);
  assert_int_equal(chess_at(&pos, 59), CHESS_QUEEN | CHESS_BLACKS);
  assert_false(chess_in_check(&pos));
  assert_int_equal(chess_state(&pos), CHESS_PLAYING);
  assert_false(chess_dead(&pos));

  /* The keys are part of the LoRa format: the start's hash and check
   * byte never change
   */

  assert_true(pos.hash == chess_hash(&pos));
  assert_true(pos.hash == 0xd669576ea1fcb791ull);
  assert_int_equal(chess_check_byte(&pos), 0xd6);
  assert_int_equal(chess_hash_bits(pos.hash, 4), 0xd);
  assert_int_equal(chess_hash_bits(pos.hash, 0), 0);
}

static void test_chess_perft(FAR void **state)
{
  struct chess_pos_s pos;
  uint64_t nodes = 0;
  uint64_t leaves = 0;
  double t = now();
  size_t i;
  int d;

  for (i = 0; i < sizeof(g_known) / sizeof(g_known[0]); i++)
    {
      fen(&pos, g_known[i].fen);
      for (d = 1; d <= g_known[i].fast; d++)
        {
          uint64_t n = perft(&pos, d, &nodes);

          assert_true(n == g_known[i].count[d - 1]);
          leaves += n;
        }
    }

  t = now() - t;
  printf("perft: %llu leaves, %llu nodes in %.2f s, %.0f leaves/s\n",
         (unsigned long long)leaves, (unsigned long long)nodes, t,
         leaves / t);
}

static void test_chess_perft_deep(FAR void **state)
{
  struct chess_pos_s pos;
  uint64_t nodes = 0;
  double t;
  size_t i;
  uint64_t n;

  if (!deep())
    {
      skip();
    }

  for (i = 0; i < sizeof(g_known) / sizeof(g_known[0]); i++)
    {
      fen(&pos, g_known[i].fen);
      t = now();
      n = perft(&pos, g_known[i].deep, &nodes);
      printf("perft %s depth %d: %llu in %.1f s\n", g_known[i].fen,
             g_known[i].deep, (unsigned long long)n, now() - t);
      assert_true(n == g_known[i].count[g_known[i].deep - 1]);
    }

  for (i = 0; i < sizeof(g_corners) / sizeof(g_corners[0]); i++)
    {
      fen(&pos, g_corners[i].fen);
      n = perft(&pos, g_corners[i].depth, &nodes);
      printf("perft %s depth %d: %llu\n", g_corners[i].fen,
             g_corners[i].depth, (unsigned long long)n);
      assert_true(n == g_corners[i].count);
    }
}

/* Every position, divided by its first move, the same in both
 * generators; the corner positions too, shallower than their counts
 */

static void test_chess_reference(FAR void **state)
{
  size_t i;

  for (i = 0; i < sizeof(g_known) / sizeof(g_known[0]); i++)
    {
      divide(g_known[i].fen, i == 0 ? 3 : 2);
    }

  for (i = 0; i < sizeof(g_corners) / sizeof(g_corners[0]); i++)
    {
      divide(g_corners[i].fen, 3);
    }
}

/* Make and unmake leave the position bit for bit, and the hash kept is
 * the hash worked out afresh, at every node
 */

static void test_chess_unmake(FAR void **state)
{
  struct chess_pos_s pos;
  size_t i;

  for (i = 0; i < sizeof(g_known) / sizeof(g_known[0]); i++)
    {
      fen(&pos, g_known[i].fen);
      assert_true(perft_checked(&pos, 3) == g_known[i].count[2]);
    }

  for (i = 0; i < sizeof(g_corners) / sizeof(g_corners[0]); i++)
    {
      fen(&pos, g_corners[i].fen);
      perft_checked(&pos, 3);
    }
}

/* Games of random moves, from the start and from every known position:
 * both generators agree at every move, and the game ends as the rules
 * say
 */

static void test_chess_random(FAR void **state)
{
  struct chess_moves_s moves;
  struct chess_undo_s undo;
  struct chess_pos_s pos;
  uint32_t seed = 20261222;
  int game;
  int ply;
  int n;

  for (game = 0; game < 70; game++)
    {
      fen(&pos, g_known[game % (sizeof(g_known) / sizeof(g_known[0]))].fen);
      for (ply = 0; ply < 160; ply++)
        {
          n = agree(&pos);
          if (n == 0)
            {
              assert_int_not_equal(chess_state(&pos), CHESS_PLAYING);
              break;
            }

          assert_int_equal(chess_state(&pos), CHESS_PLAYING);
          chess_legal(&pos, &moves);
          chess_make(&pos, moves.move[lcg(&seed) % moves.n], &undo);
        }
    }
}

static void test_chess_castling(FAR void **state)
{
  struct chess_pos_s pos;
  struct chess_undo_s undo;
  uint16_t m;

  /* Both ways free */

  fen(&pos, "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1");
  m = chess_find(&pos, 4, 6, 0);
  assert_int_equal(CHESS_KIND(m), CHESS_SHORT);
  m = chess_find(&pos, 4, 2, 0);
  assert_int_equal(CHESS_KIND(m), CHESS_LONG);
  chess_make(&pos, m, &undo);
  assert_int_equal(chess_at(&pos, 3), CHESS_ROOK);
  assert_int_equal(chess_at(&pos, 0), 0);
  assert_int_equal(pos.castle, CHESS_BK | CHESS_BQ);

  /* Not through an attacked square (f1), not out of check, but b1 may
   * be attacked
   */

  fen(&pos, "r3k2r/8/8/8/8/8/5r2/R3K2R w KQkq - 0 1");
  assert_int_equal(chess_find(&pos, 4, 6, 0), CHESS_NOMOVE);
  fen(&pos, "r3k2r/8/8/8/8/8/1r6/R3K2R w KQkq - 0 1");
  assert_int_not_equal(chess_find(&pos, 4, 2, 0), CHESS_NOMOVE);
  fen(&pos, "r3k2r/8/8/8/8/8/2r5/R3K2R w KQkq - 0 1");
  assert_int_equal(chess_find(&pos, 4, 2, 0), CHESS_NOMOVE);
  fen(&pos, "r3k2r/8/8/8/8/8/4r3/R3K2R w KQkq - 0 1");
  assert_int_equal(chess_find(&pos, 4, 6, 0), CHESS_NOMOVE);
  assert_int_equal(chess_find(&pos, 4, 2, 0), CHESS_NOMOVE);

  /* A rook taken at home takes its right with it */

  fen(&pos, "r3k2r/8/8/8/8/8/6b1/R3K2R b KQkq - 0 1");
  chess_make(&pos, chess_find(&pos, 14, 7, 0), &undo);
  assert_int_equal(pos.castle, CHESS_WQ | CHESS_BK | CHESS_BQ);
  assert_true(pos.hash == chess_hash(&pos));
}

/* En passant: kept in FEN as written, in the hash only when a capture
 * is legal; not when it would leave the king in check along the rank
 */

static void test_chess_en_passant(FAR void **state)
{
  struct chess_pos_s pos;
  struct chess_pos_s none;
  struct chess_undo_s undo;
  char text[CHESS_FEN_MAX];
  uint16_t m;

  /* Legal: b5xc6 */

  fen(&pos, "4k3/8/8/1Pp5/8/8/8/4K3 w - c6 0 2");
  fen(&none, "4k3/8/8/1Pp5/8/8/8/4K3 w - - 0 2");
  assert_true(pos.epkey);
  assert_true(pos.hash != none.hash);
  m = chess_find(&pos, 33, 42, 0);
  assert_int_equal(CHESS_KIND(m), CHESS_ENPASSANT);
  chess_make(&pos, m, &undo);
  assert_int_equal(chess_at(&pos, 34), 0);
  assert_int_equal(pos.halfmove, 0);

  /* The rank pin: both pawns leave the fifth rank, the rook sees the
   * king; no capture, so the same hash as without the square
   */

  fen(&pos, "8/8/8/KPp4r/8/8/8/7k w - c6 0 2");
  fen(&none, "8/8/8/KPp4r/8/8/8/7k w - - 0 2");
  assert_false(pos.epkey);
  assert_true(pos.hash == none.hash);
  assert_int_equal(chess_find(&pos, 33, 42, 0), CHESS_NOMOVE);
  chess_fen_write(&pos, text, sizeof(text));
  assert_string_equal(text, "8/8/8/KPp4r/8/8/8/7k w - c6 0 2");

  /* No pawn beside: kept, not hashed; after a double step made */

  chess_start(&pos);
  chess_make(&pos, chess_find(&pos, 12, 28, 0), &undo);
  assert_int_equal(pos.ep, 0x24);
  assert_false(pos.epkey);
  chess_fen_write(&pos, text, sizeof(text));
  assert_string_equal(text, "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/"
                            "RNBQKBNR b KQkq e3 0 1");
}

static void test_chess_state(FAR void **state)
{
  struct chess_pos_s pos;
  struct chess_pos_s again;

  /* The fool's mate */

  fen(&pos, "rnb1kbnr/pppp1ppp/8/4p3/6Pq/5P2/PPPPP2P/RNBQKBNR w KQkq - 1 3");
  assert_true(chess_in_check(&pos));
  assert_int_equal(chess_state(&pos), CHESS_CHECKMATE);
  assert_false(chess_can_move(&pos));

  /* Stalemate */

  fen(&pos, "7k/5Q2/6K1/8/8/8/8/8 b - - 0 1");
  assert_false(chess_in_check(&pos));
  assert_int_equal(chess_state(&pos), CHESS_STALEMATE);

  /* Check, with a way out */

  fen(&pos, "4k3/8/8/8/8/8/8/4K2r w - - 0 1");
  assert_true(chess_in_check(&pos));
  assert_int_equal(chess_state(&pos), CHESS_PLAYING);
  assert_true(chess_attacked(&pos, 4, CHESS_BLACK));
  assert_false(chess_attacked(&pos, 4, CHESS_WHITE));
  assert_false(chess_attacked(&pos, -1, CHESS_BLACK));
  assert_false(chess_attacked(&pos, 64, CHESS_BLACK));
  assert_false(chess_attacked(&pos, 140, CHESS_BLACK));

  /* Set up with the side not to move in check: refused, the position
   * left as it was
   */

  pos.side = CHESS_BLACK;
  again = pos;
  assert_int_equal(chess_setup(&pos), -EINVAL);
  assert_memory_equal(&pos, &again, sizeof(pos));
}

/* Dead positions, and who could mate.  A lone knight cannot against
 * queens alone, nor a bishop against rooks or queens alone, or against
 * bishops of its colour and a rook: the other side's pieces can always
 * take the checker or come between.  A rook, a pawn or a bishop of the
 * other colour can hem a king in.
 */

static void test_chess_dead(FAR void **state)
{
  static const struct dead_s cases[] =
  {
    {
      "4k3/8/8/8/8/8/8/4K3 w - - 0 1", true, false, false
    },
    {
      "4k3/8/8/8/8/8/8/2N1K3 w - - 0 1", true, false, false
    },
    {
      "4k3/8/8/8/8/8/8/2B1K3 w - - 0 1", true, false, false
    },
    {
      "4kb2/8/8/8/8/8/8/2B1K3 w - - 0 1", true, false, false
    },
    {
      "2b1k3/8/8/8/8/8/8/2B1K3 w - - 0 1", false, true, true
    },
    {
      "4k3/8/8/8/8/8/8/1NN1K3 w - - 0 1", false, true, false
    },
    {
      "4kn2/8/8/8/8/8/8/2B1K3 w - - 0 1", false, true, true
    },
    {
      "4k3/8/8/8/8/8/3p4/2N1K3 w - - 0 1", false, true, true
    },
    {
      "4k3/8/8/8/8/8/8/B1B1K3 w - - 0 1", true, false, false
    },
    {
      "4k3/8/8/8/8/8/8/1BB1K3 w - - 0 1", false, true, false
    },
    {
      "4k3/8/8/8/8/8/8/R3K3 w - - 0 1", false, true, false
    },

    {
      "3qk3/8/8/8/8/8/8/4KN2 w - - 0 1", false, false, true
    },
    {
      "3rk3/8/8/8/8/8/8/4KB2 w - - 0 1", false, false, true
    },
    {
      "3qk3/8/8/8/8/8/8/4KB2 w - - 0 1", false, false, true
    },
    {
      "2brk3/8/8/8/8/8/8/4KB2 w - - 0 1", false, false, true
    },

    {
      "3rk3/8/8/8/8/8/8/4KN2 w - - 0 1", false, true, true
    },
    {
      "3qk3/7p/8/8/8/8/8/4KN2 w - - 0 1", false, true, true
    },
    {
      "1b1rk3/8/8/8/8/8/8/4KB2 w - - 0 1", false, true, true
    },
    {
      "4k3/7p/8/8/8/8/8/4KB2 w - - 0 1", false, true, true
    },
  };

  struct chess_pos_s pos;
  size_t i;

  for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
      fen(&pos, cases[i].fen);
      assert_int_equal(chess_dead(&pos), cases[i].dead);
      assert_int_equal(chess_can_mate(&pos, CHESS_WHITE), cases[i].white);
      assert_int_equal(chess_can_mate(&pos, CHESS_BLACK), cases[i].black);
      assert_int_equal(cases[i].dead, !cases[i].white && !cases[i].black);
    }
}

/* FEN: refused (among them castling rights without their king or rook
 * at home, one of each, and an en passant square on the rank of the
 * side to move's own pawns, all else as if a pawn had passed it), and
 * read and written back
 */

static void test_chess_fen(FAR void **state)
{
  static FAR const char *bad[] =
  {
    "",
    "8/8/8/8/8/8/8/8 w - - 0 1",
    "4k3/8/8/8/8/8/8/4K3",
    "4k3/8/8/8/8/8/8/4K3 x - - 0 1",
    "4k3/8/8/8/8/8/8/4K3 w - - 0",
    "4k3/8/8/8/8/8/8/4K3 w - - 0 1 7",
    "4k3/8/8/8/8/8/8/4K3 w - - a 1",
    "4k3/8/8/8/8/8/8/4K3 w - -  0 1x",
    "4k3/8/8/8/8/8/8/4K3 w - - 99999 1",
    "4k3/8/8/8/8/8/8/4K4 w - - 0 1",
    "4k3/8/8/8/8/8/8/4K2 w - - 0 1",
    "4k3/8/8/8/8/8/8/8/4K3 w - - 0 1",
    "4k3/8/8/8/8/8/4K3 w - - 0 1",
    "4k3/8/8/8/8/8/8/4K3/ w - - 0 1",
    "4k3/8/8/8/8/8/8/4X3 w - - 0 1",
    "4k3/8/8/8/8/8/8/4K3 w KK - 0 1",
    "4k3/8/8/8/8/8/8/4K3 w K - 0 1",
    "4k3/8/8/8/8/8/8/4K2R w Kx - 0 1",
    "4kk2/8/8/8/8/8/8/4K3 w - - 0 1",
    "4k3/8/8/8/8/8/8/3QK3 w - - 0 1x",
    "4k3/8/8/8/8/8/8/4K2P w - - 0 1",
    "P3k3/8/8/8/8/8/8/4K3 w - - 0 1",
    "4k2R/8/8/8/8/8/8/4K3 w - - 0 1",
    "4k3/8/8/8/8/8/8/4K3 w - e3 0 1",
    "4k3/8/8/4p3/8/8/8/4K3 w - e4 0 1",
    "4k3/8/8/4p3/8/8/8/4K3 w - i6 0 1",
    "4k3/4p3/8/4p3/8/8/8/4K3 w - e6 0 1",

    "4k3/8/8/8/8/8/8/3K3R w K - 0 1",
    "4k3/8/8/8/8/8/8/R2K4 w Q - 0 1",
    "4k3/8/8/8/8/8/8/4K3 w Q - 0 1",
    "3k3r/8/8/8/8/8/8/4K3 w k - 0 1",
    "r2k4/8/8/8/8/8/8/4K3 w q - 0 1",
    "4k3/8/8/8/8/8/8/4K3 w k - 0 1",
    "4k3/8/8/8/8/8/8/4K3 w q - 0 1",
    "4k3/8/8/8/8/8/8/4K2r w K - 0 1",

    "4k3/8/8/8/8/8/4p3/4K3 w - e3 0 1",
    "4k3/4P3/8/8/8/8/8/4K3 b - e6 0 1",
    "rnbqkbnr/pppppppp/n7/8/8/8/8/4K3 w - - 0 1",
    "4k3/8/8/8/8/8/8/4K3 w - - 0 1\n",
  };

  static FAR const char *good[] =
  {
    CHESS_FEN_START,
    POS2,
    POS3,
    POS4,
    POS4M,
    POS5,
    POS6,
    "4k3/8/8/8/3pP3/8/8/4K3 b - e3 17 42",
    "4k3/8/8/4p3/8/8/8/4K3 w - e6 0 1",
    "4k3/8/8/8/8/8/8/4K3 w - - 9999 9999",
  };

  struct chess_pos_s pos;
  struct chess_pos_s again;
  char text[CHESS_FEN_MAX];
  size_t i;

  for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
      chess_start(&pos);
      again = pos;
      if (chess_fen_read(&pos, bad[i]) != -EINVAL)
        {
          fail_msg("read: %s", bad[i]);
        }

      assert_memory_equal(&pos, &again, sizeof(pos));
    }

  for (i = 0; i < sizeof(good) / sizeof(good[0]); i++)
    {
      fen(&pos, good[i]);
      assert_int_equal(chess_fen_write(&pos, text, sizeof(text)),
                       strlen(good[i]));
      assert_string_equal(text, good[i]);
      fen(&again, text);
      assert_memory_equal(&pos, &again, sizeof(pos));
    }

  /* Counters left out are 0 and 1; a full move 0 is read as 1; too
   * small a buffer
   */

  fen(&pos, "4k3/8/8/8/8/8/8/4K3 b -  -");
  chess_fen_write(&pos, text, sizeof(text));
  assert_string_equal(text, "4k3/8/8/8/8/8/8/4K3 b - - 0 1");
  fen(&pos, "4k3/8/8/8/8/8/8/4K3 b - - 3 0");
  assert_int_equal(pos.fullmove, 1);
  assert_int_equal(chess_fen_write(&pos, text, 10), -ENOSPC);
}

/* The keys: none 0, none alike, no two xor-ing to a third, each bit set
 * about half the time; the check byte spread over its values
 */

static void test_chess_keys(FAR void **state)
{
  static uint64_t sorted[CHESS_KEYS];
  int bits[64];
  int bytes[256];
  int i;
  int j;
  int lo;
  int hi;

  memset(bits, 0, sizeof(bits));
  memset(bytes, 0, sizeof(bytes));
  for (i = 0; i < CHESS_KEYS; i++)
    {
      sorted[i] = chess_key(i);
      assert_true(sorted[i] != 0);
      for (j = 0; j < 64; j++)
        {
          bits[j] += (sorted[i] >> j) & 1;
        }

      bytes[chess_hash_bits(sorted[i], 8)]++;
    }

  assert_true(chess_key(CHESS_KEYS) == 0);
  assert_true(chess_key(-1) == 0);
  for (j = 0; j < 64; j++)
    {
      assert_in_range(bits[j], CHESS_KEYS * 40 / 100, CHESS_KEYS * 60 / 100);
    }

  for (j = 0; j < 256; j++)
    {
      assert_in_range(bytes[j], 0, 12);
    }

  for (i = 1; i < CHESS_KEYS; i++)
    {
      uint64_t k = sorted[i];

      for (j = i; j > 0 && sorted[j - 1] > k; j--)
        {
          sorted[j] = sorted[j - 1];
        }

      sorted[j] = k;
    }

  for (i = 1; i < CHESS_KEYS; i++)
    {
      assert_true(sorted[i] != sorted[i - 1]);
    }

  for (i = 0; i < CHESS_KEYS; i++)
    {
      for (j = i + 1; j < CHESS_KEYS; j++)
        {
          uint64_t x = sorted[i] ^ sorted[j];

          lo = 0;
          hi = CHESS_KEYS - 1;
          while (lo <= hi)
            {
              int mid = (lo + hi) / 2;

              if (sorted[mid] == x)
                {
                  fail_msg("keys %d ^ %d", i, j);
                }

              if (sorted[mid] < x)
                {
                  lo = mid + 1;
                }
              else
                {
                  hi = mid - 1;
                }
            }
        }
    }
}

/* A piece's targets and the moves found or checked one by one */

static void test_chess_targets(FAR void **state)
{
  struct chess_pos_s pos;
  uint64_t quiet;
  uint64_t captures;
  uint16_t m;

  chess_start(&pos);
  chess_targets(&pos, 6, &quiet, &captures);
  assert_true(quiet == ((uint64_t)1 << 21 | (uint64_t)1 << 23));
  assert_true(captures == 0);
  chess_targets(&pos, 60, &quiet, &captures);
  assert_true(quiet == 0 && captures == 0);

  /* A promotion found as a queen unless named; its four pieces */

  fen(&pos, "1n2k3/P7/8/8/8/8/8/4K3 w - - 0 1");
  m = chess_find(&pos, 48, 56, 0);
  assert_int_equal(chess_promotion(m), CHESS_QUEEN);
  assert_false(chess_captures(m));
  m = chess_find(&pos, 48, 57, CHESS_KNIGHT);
  assert_int_equal(chess_promotion(m), CHESS_KNIGHT);
  assert_true(chess_captures(m));
  assert_true(chess_is_legal(&pos, m));
  chess_targets(&pos, 48, &quiet, &captures);
  assert_true(quiet == (uint64_t)1 << 56);
  assert_true(captures == (uint64_t)1 << 57);

  /* Not legal: no piece, the other side's, a kind that is not the
   * move's, nonsense
   */

  assert_false(chess_is_legal(&pos, CHESS_NOMOVE));
  assert_false(chess_is_legal(&pos, CHESS_MOVE(20, 28, CHESS_PLAIN)));
  assert_false(chess_is_legal(&pos, CHESS_MOVE(60, 52, CHESS_PLAIN)));
  assert_false(chess_is_legal(&pos, CHESS_MOVE(48, 56, CHESS_PLAIN)));
  assert_false(chess_is_legal(&pos, CHESS_MOVE(4, 12, CHESS_CAPTURE)));
  assert_false(chess_is_legal(&pos, 0xffff));
  assert_true(chess_is_legal(&pos, CHESS_MOVE(4, 12, CHESS_PLAIN)));
  assert_int_equal(chess_find(&pos, 4, 30, 0), CHESS_NOMOVE);
  assert_int_equal(chess_find(&pos, 64, 3, 0), CHESS_NOMOVE);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_chess_start),
    cmocka_unit_test(test_chess_perft),
    cmocka_unit_test(test_chess_perft_deep),
    cmocka_unit_test(test_chess_reference),
    cmocka_unit_test(test_chess_unmake),
    cmocka_unit_test(test_chess_random),
    cmocka_unit_test(test_chess_castling),
    cmocka_unit_test(test_chess_en_passant),
    cmocka_unit_test(test_chess_state),
    cmocka_unit_test(test_chess_dead),
    cmocka_unit_test(test_chess_fen),
    cmocka_unit_test(test_chess_keys),
    cmocka_unit_test(test_chess_targets),
  };

  return cmocka_run_group_tests_name("chess", tests, NULL, NULL);
}

/****************************************************************************
 * pnut-os/tests/unit/test_chesssan.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Chess's notation (chesssan.c): SAN written with its disambiguation,
 * captures, promotions, castling and check marks; long algebraic; every
 * legal move's SAN and long algebraic read back as that move, from known
 * positions and along games of random moves; and typed input: whole
 * moves, the start of one, a move several moves fit, a promotion without
 * its piece, and text that is no move.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <string.h>

#include <cmocka.h>

#include "chess.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define BIT(sq)  ((uint64_t)1 << (sq))

/* Squares by name */

#define A1 0
#define B1 1
#define D1 3
#define F1 5
#define E1 4
#define G1 6
#define D2 11
#define E2 12
#define A3 16
#define C3 18
#define F3 21
#define H3 23
#define A4 24
#define E4 28
#define A5 32
#define D5 35
#define E7 52
#define D8 59
#define E8 60

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const char *g_positions[] =
{
  CHESS_FEN_START,
  "r3k2r/p1ppqpb1/bn2pnp1/3PN3/1p2P3/2N2Q1p/PPPBBPPP/R3K2R w KQkq - 0 1",
  "8/2p5/3p4/KP5r/1R3p1k/8/4P1P1/8 w - - 0 1",
  "r3k2r/Pppp1ppp/1b3nbN/nP6/BBP1P3/q4N2/Pp1P2PP/R2Q1RK1 w kq - 0 1",
  "rnbq1k1r/pp1Pbppp/2p5/8/2B5/8/PPP1NnPP/RNBQK2R w KQ - 1 8",
  "r4rk1/1pp1qppp/p1np1n2/2b1p1B1/2B1P1b1/P1NP1N2/1PP1QPPP/R4RK1 w - - 0 10",
  "8/8/1k6/8/4Q2Q/8/8/K6Q w - - 0 1",
  "1n2k3/2P5/8/8/8/8/8/4K3 w - - 0 1",
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void fen(FAR struct chess_pos_s *pos, FAR const char *text)
{
  assert_int_equal(chess_fen_read(pos, text), 0);
}

/* The SAN of the move from and to (promoting to promo) */

static void san_is(FAR struct chess_pos_s *pos, int from, int to,
                   int promo, FAR const char *want)
{
  char buf[CHESS_SAN_MAX];
  uint16_t m = chess_find(pos, from, to, promo);

  assert_int_not_equal(m, CHESS_NOMOVE);
  assert_int_equal(chess_san(pos, m, buf), strlen(want));
  assert_string_equal(buf, want);
}

/* What typed text gives */

static void typed(FAR struct chess_pos_s *pos, FAR const char *text,
                  int state, uint16_t move)
{
  struct chess_input_s in;

  chess_input(pos, text, &in);
  if (in.state != state || in.move != move)
    {
      fail_msg("\"%s\": state %d move %04x, not %d %04x", text, in.state,
               in.move, state, move);
    }
}

/* Every legal move's SAN distinct and read back as that move, as are its
 * long algebraic and both typed in small letters where they may be
 */

static void round_trip(FAR struct chess_pos_s *pos)
{
  char sans[CHESS_MOVES_MAX][CHESS_SAN_MAX];
  struct chess_moves_s moves;
  struct chess_pos_s was = *pos;
  char lan[CHESS_LAN_MAX];
  int i;
  int k;

  chess_legal(pos, &moves);
  for (i = 0; i < moves.n; i++)
    {
      chess_san(pos, moves.move[i], sans[i]);
      if (chess_parse(pos, sans[i]) != moves.move[i])
        {
          fail_msg("SAN %s", sans[i]);
        }

      for (k = 0; k < i; k++)
        {
          assert_string_not_equal(sans[k], sans[i]);
        }

      chess_lan(moves.move[i], lan);
      if (chess_parse(pos, lan) != moves.move[i])
        {
          fail_msg("long algebraic %s", lan);
        }

      if (sans[i][0] == 'N' || sans[i][0] == 'R' || sans[i][0] == 'Q' ||
          sans[i][0] == 'K')
        {
          sans[i][0] += 'a' - 'A';
          assert_int_equal(chess_parse(pos, sans[i]), moves.move[i]);
          sans[i][0] -= 'a' - 'A';
        }
    }

  assert_memory_equal(pos, &was, sizeof(was));
}

static uint32_t lcg(FAR uint32_t *state)
{
  *state = *state * 1103515245u + 12345u;
  return *state >> 8;
}

/****************************************************************************
 * Tests
 ****************************************************************************/

static void test_chesssan_san(FAR void **state)
{
  struct chess_pos_s pos;

  chess_start(&pos);
  san_is(&pos, G1, F3, 0, "Nf3");
  san_is(&pos, E2, E4, 0, "e4");

  /* Castling both ways; captures by a piece and a pawn */

  fen(&pos, g_positions[1]);
  san_is(&pos, E1, G1, 0, "O-O");
  san_is(&pos, E1, 2, 0, "O-O-O");
  san_is(&pos, 36, 53, 0, "Nxf7");
  san_is(&pos, E2, 40, 0, "Bxa6");
  san_is(&pos, D5, 44, 0, "dxe6");

  /* Disambiguation by file, by rank, by both, and none for a pinned
   * piece
   */

  fen(&pos, "4k3/8/8/8/8/5N2/8/1N2K3 w - - 0 1");
  san_is(&pos, B1, D2, 0, "Nbd2");
  san_is(&pos, F3, D2, 0, "Nfd2");
  fen(&pos, "4k3/8/8/R7/8/8/8/R3K3 w - - 0 1");
  san_is(&pos, A1, A3, 0, "R1a3");
  san_is(&pos, A5, A3, 0, "R5a3");
  fen(&pos, g_positions[6]);
  san_is(&pos, 31, E1, 0, "Qh4e1");
  san_is(&pos, E4, E1, 0, "Qee1");
  san_is(&pos, 7, E1, 0, "Q1e1");
  fen(&pos, "4k3/8/8/7b/8/5N2/8/1N1K4 w - - 0 1");
  san_is(&pos, B1, D2, 0, "Nd2");

  /* En passant, promotions, check and mate */

  fen(&pos, "4k3/8/8/1Pp5/8/8/8/4K3 w - c6 0 2");
  san_is(&pos, 33, 42, 0, "bxc6");
  fen(&pos, g_positions[7]);
  san_is(&pos, 50, 58, CHESS_QUEEN, "c8=Q+");
  san_is(&pos, 50, 57, CHESS_KNIGHT, "cxb8=N");
  san_is(&pos, 50, 57, CHESS_ROOK, "cxb8=R+");
  fen(&pos, "rnbqkbnr/pppp1ppp/8/4p3/6P1/5P2/PPPPP2P/RNBQKBNR b KQkq - 0 2");
  san_is(&pos, D8, 31, 0, "Qh4#");
  fen(&pos, "4k3/8/8/8/8/8/8/R3K3 w - - 0 1");
  san_is(&pos, A1, A1 + 56, 0, "Ra8+");
  san_is(&pos, E1, D2, 0, "Kd2");
}

static void test_chesssan_lan(FAR void **state)
{
  char buf[CHESS_LAN_MAX];

  assert_int_equal(chess_lan(CHESS_MOVE(E2, E4, CHESS_DOUBLE), buf), 4);
  assert_string_equal(buf, "e2e4");
  assert_int_equal(chess_lan(CHESS_MOVE(E7, E8, CHESS_PROMOTE + 3), buf),
                   5);
  assert_string_equal(buf, "e7e8q");
  chess_lan(CHESS_MOVE(E7, D8, CHESS_PROMOTE_X), buf);
  assert_string_equal(buf, "e7d8n");
  chess_lan(CHESS_MOVE(E1, G1, CHESS_SHORT), buf);
  assert_string_equal(buf, "e1g1");
}

/* Every legal move read back, from each position and along games of
 * random moves
 */

static void test_chesssan_round_trip(FAR void **state)
{
  struct chess_moves_s moves;
  struct chess_undo_s undo;
  struct chess_pos_s pos;
  uint32_t seed = 1222;
  size_t i;
  int game;
  int ply;

  for (i = 0; i < sizeof(g_positions) / sizeof(g_positions[0]); i++)
    {
      fen(&pos, g_positions[i]);
      round_trip(&pos);
    }

  for (game = 0; game < 10; game++)
    {
      fen(&pos, g_positions[game % 6]);
      for (ply = 0; ply < 80; ply++)
        {
          round_trip(&pos);
          if (chess_legal(&pos, &moves) == 0)
            {
              break;
            }

          chess_make(&pos, moves.move[lcg(&seed) % moves.n], &undo);
        }
    }
}

static void test_chesssan_typed(FAR void **state)
{
  struct chess_input_s in;
  struct chess_pos_s pos;
  uint16_t e4;
  uint16_t nf3;

  chess_start(&pos);
  e4 = chess_find(&pos, E2, E4, 0);
  nf3 = chess_find(&pos, G1, F3, 0);

  /* Whole moves, as SAN, without Shift, as long algebraic, with check
   * marks typed
   */

  typed(&pos, "e4", CHESS_INPUT_MOVE, e4);
  typed(&pos, "E4", CHESS_INPUT_NONE, 0);
  typed(&pos, "e2e4", CHESS_INPUT_MOVE, e4);
  typed(&pos, "e2-e4", CHESS_INPUT_MOVE, e4);
  typed(&pos, "Nf3", CHESS_INPUT_MOVE, nf3);
  typed(&pos, "nf3", CHESS_INPUT_MOVE, nf3);
  typed(&pos, "Ngf3", CHESS_INPUT_MOVE, nf3);
  typed(&pos, "Ng1f3", CHESS_INPUT_MOVE, nf3);
  typed(&pos, "g1f3", CHESS_INPUT_MOVE, nf3);
  typed(&pos, "Nf3+", CHESS_INPUT_MOVE, nf3);

  /* The start of moves: their squares, to dash them */

  chess_input(&pos, "N", &in);
  assert_int_equal(in.state, CHESS_INPUT_PARTIAL);
  assert_int_equal(in.ncand, 4);
  assert_true(in.from == (BIT(B1) | BIT(G1)));
  assert_true(in.to == (BIT(A3) | BIT(C3) | BIT(F3) | BIT(H3)));
  chess_input(&pos, "e", &in);
  assert_int_equal(in.state, CHESS_INPUT_PARTIAL);
  assert_true(in.from == BIT(E2));
  typed(&pos, "e2", CHESS_INPUT_PARTIAL, 0);

  /* Nothing, and no move */

  typed(&pos, "", CHESS_INPUT_EMPTY, 0);
  typed(&pos, "+", CHESS_INPUT_EMPTY, 0);
  typed(&pos, "e5", CHESS_INPUT_NONE, 0);
  typed(&pos, "Nf6", CHESS_INPUT_NONE, 0);
  typed(&pos, "x", CHESS_INPUT_NONE, 0);
  typed(&pos, "zz", CHESS_INPUT_NONE, 0);
  typed(&pos, "e4 ", CHESS_INPUT_NONE, 0);
  typed(&pos, "e2e4e2e4e2e4e2e4e2e4", CHESS_INPUT_NONE, 0);
  typed(&pos, "e+4", CHESS_INPUT_NONE, 0);
  typed(&pos, "Kxe2", CHESS_INPUT_NONE, 0);

  /* b is the b-file, B the bishop */

  fen(&pos, "rnbqkbnr/pppp1ppp/8/4p3/4P3/8/PPPP1PPP/RNBQKBNR w KQkq - 0 2");
  chess_input(&pos, "b", &in);
  assert_int_equal(in.state, CHESS_INPUT_PARTIAL);
  assert_true(in.from == (BIT(B1) | BIT(9)));
  chess_input(&pos, "B", &in);
  assert_true(in.from == BIT(5));
  typed(&pos, "Bc4", CHESS_INPUT_MOVE, chess_find(&pos, 5, 26, 0));
  typed(&pos, "bc4", CHESS_INPUT_NONE, 0);
  typed(&pos, "b4", CHESS_INPUT_MOVE, chess_find(&pos, 9, 25, 0));
}

static void test_chesssan_castling(FAR void **state)
{
  struct chess_pos_s pos;
  uint16_t s;
  uint16_t l;

  fen(&pos, "r3k2r/8/8/8/8/8/8/R3K2R w KQkq - 0 1");
  s = chess_find(&pos, E1, G1, 0);
  l = chess_find(&pos, E1, 2, 0);

  /* O-O is a move, and begins O-O-O */

  typed(&pos, "O-O", CHESS_INPUT_MOVE, s);
  typed(&pos, "oo", CHESS_INPUT_MOVE, s);
  typed(&pos, "0-0", CHESS_INPUT_MOVE, s);
  typed(&pos, "00", CHESS_INPUT_MOVE, s);
  typed(&pos, "e1g1", CHESS_INPUT_MOVE, s);
  typed(&pos, "O-O-O", CHESS_INPUT_MOVE, l);
  typed(&pos, "ooo", CHESS_INPUT_MOVE, l);
  typed(&pos, "O", CHESS_INPUT_PARTIAL, 0);
  typed(&pos, "O-", CHESS_INPUT_PARTIAL, 0);
}

static void test_chesssan_ambiguous(FAR void **state)
{
  struct chess_input_s in;
  struct chess_pos_s pos;
  uint16_t b;
  uint16_t f;

  /* Two knights onto d2: both dashed, b or f decides, typed in SAN's
   * place or after the square
   */

  fen(&pos, "4k3/8/8/8/8/5N2/8/1N2K3 w - - 0 1");
  b = chess_find(&pos, B1, D2, 0);
  f = chess_find(&pos, F3, D2, 0);
  chess_input(&pos, "Nd2", &in);
  assert_int_equal(in.state, CHESS_INPUT_AMBIGUOUS);
  assert_int_equal(in.nambig, 2);
  assert_true((in.ambig[0] == b && in.ambig[1] == f) ||
              (in.ambig[0] == f && in.ambig[1] == b));
  assert_true(in.from == (BIT(B1) | BIT(F3)));
  assert_true(in.to == BIT(D2));
  assert_string_equal(in.decide, "bf");
  typed(&pos, "Nd2b", CHESS_INPUT_MOVE, b);
  typed(&pos, "Nd2f", CHESS_INPUT_MOVE, f);
  typed(&pos, "Nbd2", CHESS_INPUT_MOVE, b);
  typed(&pos, "nfd2", CHESS_INPUT_MOVE, f);
  typed(&pos, "Nd2g", CHESS_INPUT_NONE, 0);

  /* After a check mark nothing decides: the letter goes before it */

  chess_input(&pos, "Nd2+", &in);
  assert_int_equal(in.state, CHESS_INPUT_AMBIGUOUS);
  assert_string_equal(in.decide, "");
  typed(&pos, "Nd2+b", CHESS_INPUT_NONE, 0);

  /* A file or rank that tells no piece from the others is no way of
   * writing the move, which would leave nothing to decide it: two rooks
   * on the first rank.  One that is not needed still names the piece.
   */

  fen(&pos, "4k3/8/8/8/8/8/8/R4RK1 w - - 0 1");
  chess_input(&pos, "Rd1", &in);
  assert_int_equal(in.state, CHESS_INPUT_AMBIGUOUS);
  assert_string_equal(in.decide, "af");
  typed(&pos, "R1", CHESS_INPUT_PARTIAL, 0);
  typed(&pos, "R1d", CHESS_INPUT_NONE, 0);
  typed(&pos, "R1d1", CHESS_INPUT_NONE, 0);
  typed(&pos, "Rad1", CHESS_INPUT_MOVE, chess_find(&pos, A1, D1, 0));
  typed(&pos, "Rf1d1", CHESS_INPUT_MOVE, chess_find(&pos, F1, D1, 0));
  typed(&pos, "R1a4", CHESS_INPUT_MOVE, chess_find(&pos, A1, A4, 0));
  chess_start(&pos);
  typed(&pos, "Ngf3", CHESS_INPUT_MOVE, chess_find(&pos, G1, F3, 0));
  typed(&pos, "N1f3", CHESS_INPUT_MOVE, chess_find(&pos, G1, F3, 0));

  /* Two rooks on a file: the rank decides */

  fen(&pos, "4k3/8/8/R7/8/8/8/R3K3 w - - 0 1");
  chess_input(&pos, "Ra3", &in);
  assert_int_equal(in.state, CHESS_INPUT_AMBIGUOUS);
  assert_string_equal(in.decide, "15");
  typed(&pos, "Ra35", CHESS_INPUT_MOVE, chess_find(&pos, A5, A3, 0));
  typed(&pos, "R1a3", CHESS_INPUT_MOVE, chess_find(&pos, A1, A3, 0));
  typed(&pos, "Raa3", CHESS_INPUT_NONE, 0);
  typed(&pos, "Rab1", CHESS_INPUT_MOVE, chess_find(&pos, A1, B1, 0));
}

static void test_chesssan_promotion(FAR void **state)
{
  struct chess_input_s in;
  struct chess_pos_s pos;
  uint16_t q;

  fen(&pos, "3n2k1/4P3/8/8/8/8/8/4K3 w - - 0 1");
  q = chess_find(&pos, E7, E8, CHESS_QUEEN);

  /* With its piece, any way it is typed */

  typed(&pos, "e8=Q", CHESS_INPUT_MOVE, q);
  typed(&pos, "e8Q", CHESS_INPUT_MOVE, q);
  typed(&pos, "e8q", CHESS_INPUT_MOVE, q);
  typed(&pos, "e7e8q", CHESS_INPUT_MOVE, q);
  typed(&pos, "e8=Q+", CHESS_INPUT_MOVE, q);
  typed(&pos, "e8n", CHESS_INPUT_MOVE, chess_find(&pos, E7, E8,
                                                  CHESS_KNIGHT));
  typed(&pos, "e8b", CHESS_INPUT_MOVE, chess_find(&pos, E7, E8,
                                                  CHESS_BISHOP));
  typed(&pos, "exd8=R", CHESS_INPUT_MOVE, chess_find(&pos, E7, D8,
                                                     CHESS_ROOK));

  /* Without it: asked, the queen's promotion given; its letters decide */

  chess_input(&pos, "e8", &in);
  assert_int_equal(in.state, CHESS_INPUT_PROMOTE);
  assert_int_equal(in.move, q);
  assert_int_equal(in.ncand, 4);
  assert_string_equal(in.decide, "QRBN");
  typed(&pos, "e7e8", CHESS_INPUT_PROMOTE, q);
  typed(&pos, "e8=", CHESS_INPUT_PROMOTE, q);
  chess_input(&pos, "e8=+", &in);
  assert_int_equal(in.state, CHESS_INPUT_PROMOTE);
  assert_string_equal(in.decide, "");
  typed(&pos, "exd8", CHESS_INPUT_PROMOTE,
        chess_find(&pos, E7, D8, CHESS_QUEEN));
  typed(&pos, "e", CHESS_INPUT_PARTIAL, 0);
  typed(&pos, "e8=K", CHESS_INPUT_NONE, 0);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_chesssan_san),
    cmocka_unit_test(test_chesssan_lan),
    cmocka_unit_test(test_chesssan_round_trip),
    cmocka_unit_test(test_chesssan_typed),
    cmocka_unit_test(test_chesssan_castling),
    cmocka_unit_test(test_chesssan_ambiguous),
    cmocka_unit_test(test_chesssan_promotion),
  };

  return cmocka_run_group_tests_name("chesssan", tests, NULL, NULL);
}

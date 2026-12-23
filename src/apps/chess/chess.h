/****************************************************************************
 * pnut-os/src/apps/chess/chess.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_CHESS_CHESS_H
#define __PNUT_OS_APPS_CHESS_CHESS_H

/* Chess's rules, all of them its own: a position on a 0x88 board with a
 * list of each side's pieces, its moves (legal ones only, made and
 * unmade), check, mate, stalemate and the dead positions, the position's
 * hash key kept as moves are made, FEN read and written, and the moves'
 * notation: SAN and long algebraic out, and what the owner types in.  No
 * input, output or allocation of its own: every buffer is the caller's.
 *
 * Squares outside this file are numbered 0 to 63, a1 0, b1 1, ... h8 63.
 * A function that tries moves to test them (legality, SAN's check marks,
 * typed input) changes the position it is given while it runs and
 * leaves it as it was.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The sides, the pieces' types; a piece is its type, | CHESS_BLACKS for
 * Black's
 */

#define CHESS_WHITE       0
#define CHESS_BLACK       1

#define CHESS_PAWN        1
#define CHESS_KNIGHT      2
#define CHESS_BISHOP      3
#define CHESS_ROOK        4
#define CHESS_QUEEN       5
#define CHESS_KING        6

#define CHESS_BLACKS      8
#define CHESS_TYPE(p)     ((p) & 7)
#define CHESS_SIDE(p)     ((p) >> 3)

/* Castling rights, bits of chess_pos_s.castle */

#define CHESS_WK          1     /* White's, the king's side (O-O) */
#define CHESS_WQ          2     /* White's, the queen's side (O-O-O) */
#define CHESS_BK          4
#define CHESS_BQ          8

/* A move in 16 bits: the square it goes to (bits 0-5), the one it
 * leaves (6-11), its kind (12-15).  0 is no move: no legal move goes
 * from a square to itself.
 */

#define CHESS_NOMOVE      0

#define CHESS_PLAIN       0     /* Onto an empty square */
#define CHESS_CAPTURE     1
#define CHESS_DOUBLE      2     /* A pawn's two steps */
#define CHESS_ENPASSANT   3
#define CHESS_SHORT       4     /* Castling, the king's side */
#define CHESS_LONG        5     /* Castling, the queen's side */
#define CHESS_PROMOTE     6     /* 6 to 9: to a knight, bishop, rook,
                                 * queen */
#define CHESS_PROMOTE_X   10    /* 10 to 13: the same, capturing */

#define CHESS_MOVE(f, t, k) ((uint16_t)((t) | (f) << 6 | (k) << 12))
#define CHESS_TO(m)       ((m) & 63)
#define CHESS_FROM(m)     (((m) >> 6) & 63)
#define CHESS_KIND(m)     ((m) >> 12)

/* Legal moves of a position at most (218 is the most known), a
 * position's pieces a side at most, its FEN's length at most with its
 * NUL, a move's SAN and long algebraic with their NUL
 */

#define CHESS_MOVES_MAX   256
#define CHESS_PIECES_MAX  16
#define CHESS_FEN_MAX     96
#define CHESS_SAN_MAX     8
#define CHESS_KEYS        793
#define CHESS_LAN_MAX     6

/* Moves chess_pseudo() writes at most: 16 pieces, 32 each */

#define CHESS_PSEUDO_MAX  512

/* The characters typed input takes (chess_input): files and ranks, the
 * pieces with Shift and without (n, r, q, k; b is the b-file), capture,
 * castling, the dash, promotion's '=', check marks typed out of habit
 */

#define CHESS_INPUT_CHARS "abcdefgh12345678KQRBNnrqkxXoO0-=+#"

/* Moves the typed text names at most (CHESS_INPUT_AMBIGUOUS); deciding
 * characters at most, with their NUL
 */

#define CHESS_AMBIG_MAX   8
#define CHESS_DECIDE_MAX  16

/* The start position's FEN */

#define CHESS_FEN_START \
  "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A position.  board is 0x88: rank r and file f (0 to 7) at r * 16 + f,
 * a piece or 0.  list holds each side's pieces' squares (0x88), the king
 * first; slot the place of a square's piece in its list.  ep is the
 * square a pawn that stepped two just passed (0x88), or 0xff: kept as
 * FEN has it, whether or not a capture there is legal.  The hash covers
 * the pieces, the side to move, the castling rights and, only when an
 * en passant capture is legal, ep's file: two positions with the same
 * moves possible share it, as the rules of repetition want.
 */

struct chess_pos_s
{
  uint8_t board[128];
  uint8_t slot[128];
  uint8_t list[2][CHESS_PIECES_MAX];
  uint8_t count[2];
  uint8_t side;
  uint8_t castle;
  uint8_t ep;
  bool epkey;                   /* ep's file is in the hash */
  uint16_t halfmove;            /* Since the last capture or pawn move */
  uint16_t fullmove;            /* From 1, up after Black's move */
  uint64_t hash;
};

/* What chess_make() changed, for chess_unmake() */

struct chess_undo_s
{
  uint64_t hash;
  uint16_t move;
  uint16_t halfmove;
  uint8_t captured;             /* The piece taken, or 0 */
  uint8_t capslot;              /* Its place in its list */
  uint8_t castle;
  uint8_t ep;
  bool epkey;
};

/* Moves, as chess_legal() gives them */

struct chess_moves_s
{
  uint16_t n;
  uint16_t move[CHESS_MOVES_MAX];
};

/* Where a position stands */

enum chess_state_e
{
  CHESS_PLAYING = 0,
  CHESS_CHECKMATE,              /* The side to move is mated */
  CHESS_STALEMATE
};

/* Typed input (chess_input()): what the text names so far */

enum chess_input_e
{
  CHESS_INPUT_EMPTY = 0,        /* Nothing typed */
  CHESS_INPUT_NONE,             /* No legal move is or begins so */
  CHESS_INPUT_PARTIAL,          /* Moves begin so: type on */
  CHESS_INPUT_MOVE,             /* One move: Enter plays it (longer ones
                                 * may still begin so: O-O, O-O-O) */
  CHESS_INPUT_AMBIGUOUS,        /* Several moves are written so (Nd2 with
                                 * two knights): a character decides */
  CHESS_INPUT_PROMOTE           /* A promotion without its piece: ask */
};

/* Typed input's answer.  from and to are the candidates' squares, bit n
 * square n: the moves the text names or still begins (to dash them).
 * move is the move Enter plays (MOVE), or the queen's promotion of the
 * pawn's move to ask about (PROMOTE).  ambig lists the moves of
 * AMBIGUOUS.  decide holds the characters that, typed next, leave one
 * move (MOVE): for Nd2, "bf"; for a promotion, its pieces' letters.
 */

struct chess_input_s
{
  uint8_t state;
  uint8_t nambig;
  uint16_t move;
  uint16_t ncand;               /* The candidates, moves */
  uint64_t from;
  uint64_t to;
  uint16_t ambig[CHESS_AMBIG_MAX];
  char decide[CHESS_DECIDE_MAX];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* chess.c: the board and its moves */

/* The start position */

void chess_start(FAR struct chess_pos_s *pos);

/* A position set up from its board, side, castle, ep, halfmove and
 * fullmove alone (the rest is made): its lists and hash made, checked as
 * chess_fen_read() says.  0, or -EINVAL with pos as it was.
 */

int chess_setup(FAR struct chess_pos_s *pos);

/* A position's piece on square sq (0 to 63), or 0 */

uint8_t chess_at(FAR const struct chess_pos_s *pos, int sq);

/* The square of side's king (0 to 63) */

int chess_king(FAR const struct chess_pos_s *pos, int side);

/* Whether square sq (0 to 63; false for any other) is attacked by side's
 * pieces
 */

bool chess_attacked(FAR const struct chess_pos_s *pos, int sq, int side);

/* Whether the side to move is in check */

bool chess_in_check(FAR const struct chess_pos_s *pos);

/* The legal moves into moves: their number.  At most CHESS_MOVES_MAX are
 * kept; no position a game can reach has more than 218, but one set up
 * by hand with many queens could.
 */

int chess_legal(FAR struct chess_pos_s *pos,
                FAR struct chess_moves_s *moves);

/* For an engine, faster than chess_legal(): the moves of the side to
 * move that would be legal if its king could be left in check (castling
 * out of or through check is never among them), into out, which holds
 * CHESS_PSEUDO_MAX: their number.  noisy: captures and promotions only.
 * Each is made with chess_make() and kept only if chess_exposed() is
 * then false.
 */

int chess_pseudo(FAR const struct chess_pos_s *pos, bool noisy,
                 FAR uint16_t *out);

/* After chess_make(): whether the side that moved left its own king
 * attacked, so that the move was not legal
 */

bool chess_exposed(FAR const struct chess_pos_s *pos);

/* Whether the side to move has a legal move (stops at the first) */

bool chess_can_move(FAR struct chess_pos_s *pos);

/* Whether move is legal here (any 16 bits: kinds checked too) */

bool chess_is_legal(FAR struct chess_pos_s *pos, uint16_t move);

/* The legal move from square from to square to, promoting to piece type
 * promo (0: none, or a queen if the move promotes); CHESS_NOMOVE for
 * none
 */

uint16_t chess_find(FAR struct chess_pos_s *pos, int from, int to,
                    int promo);

/* Where the piece on square from can go: the squares of its legal moves
 * onto empty squares and of its captures, bit n square n
 */

void chess_targets(FAR struct chess_pos_s *pos, int from,
                   FAR uint64_t *quiet, FAR uint64_t *captures);

/* A legal move made, what it changed kept in undo; and unmade, the
 * position again as it was, bit for bit
 */

void chess_make(FAR struct chess_pos_s *pos, uint16_t move,
                FAR struct chess_undo_s *undo);
void chess_unmake(FAR struct chess_pos_s *pos,
                  FAR const struct chess_undo_s *undo);

/* A move's promotion piece's type, or 0; whether it captures */

int chess_promotion(uint16_t move);
bool chess_captures(uint16_t move);

/* Checkmate, stalemate, or neither */

enum chess_state_e chess_state(FAR struct chess_pos_s *pos);

/* Whether neither side can ever mate, whatever is played (a dead
 * position, drawn at once): kings alone, a king and one knight or bishop
 * against a king, or bishops alone, all on squares of one colour
 */

bool chess_dead(FAR const struct chess_pos_s *pos);

/* Whether side could mate by some series of legal moves, however
 * unlikely, for a flag fallen (a side that cannot does not win): never
 * with a bare king; with one knight alone only if the other side has a
 * pawn, rook, knight or bishop; with bishops all on one colour only if
 * the other side has a pawn, a knight or a bishop on the other colour
 */

bool chess_can_mate(FAR const struct chess_pos_s *pos, int side);

/* The hash key worked out afresh (chess_pos_s.hash keeps it as moves are
 * made: a check of it)
 */

uint64_t chess_hash(FAR const struct chess_pos_s *pos);

/* Hash key index (0 to CHESS_KEYS - 1), for the tests and the engine:
 * 0-767 a piece on a square, (side * 6 + type - 1) * 64 + square; 768
 * Black to move; 769-784 the castling rights, by their bits; 785-792 an
 * en passant capture on a file
 */

uint64_t chess_key(int index);

/* The position check sent with a move over LoRa (the mesh note: one
 * byte with a game's 2-byte id): the hash's top bits, bits of them (1 to
 * 32).  The keys are part of that format: changing them changes every
 * check.
 */

uint32_t chess_hash_bits(uint64_t hash, int bits);
uint8_t chess_check_byte(FAR const struct chess_pos_s *pos);

/* chessfen.c: FEN */

/* A position from FEN (four to six fields): 0, or -EINVAL for text that
 * is not a position that can arise: a side without exactly one king or
 * with more than 16 pieces, a pawn on the first or last rank, the side
 * not to move in check, castling rights without their king and rook at
 * home, an en passant square no pawn just passed.  pos is changed only
 * on success.
 */

int chess_fen_read(FAR struct chess_pos_s *pos, FAR const char *fen);

/* A position as FEN into buf of size bytes (CHESS_FEN_MAX is enough):
 * its length, or -ENOSPC
 */

int chess_fen_write(FAR const struct chess_pos_s *pos, FAR char *buf,
                    size_t size);

/* chesssan.c: notation */

/* A legal move in SAN (Nf3, exd5, O-O, e8=Q+, Rad1#) into buf
 * (CHESS_SAN_MAX); its length
 */

int chess_san(FAR struct chess_pos_s *pos, uint16_t move, FAR char *buf);

/* What SAN writes between a piece's letter and its square to tell it
 * from another of its kind going there: "", a file, a rank, or both
 */

void chess_disambig(FAR struct chess_pos_s *pos, uint16_t move,
                    FAR char *buf);

/* A move in long algebraic (e2e4, e7e8q, e1g1 for White's O-O) into buf
 * (CHESS_LAN_MAX); its length
 */

int chess_lan(uint16_t move, FAR char *buf);

/* A legal move from its SAN or long algebraic text (also as typed:
 * Nf3, nf3, exd5, ed5, O-O, oo, e2e4, e2-e4, e7e8q, e8=Q+), or
 * CHESS_NOMOVE when the text names no single move
 */

uint16_t chess_parse(FAR struct chess_pos_s *pos, FAR const char *text);

/* What the owner has typed so far (CHESS_INPUT_CHARS): the state, the
 * candidates, the move Enter plays.  Pieces are English letters, with
 * Shift or (n, r, q, k) without; b is the b-file, B the bishop.  A
 * castling's O may be o or 0, its dashes left out.  A capture's x may be
 * left out.  A move written so that several moves fit (Nd2) is decided
 * by its file or rank typed after it (Nd2b) as well as in SAN's place
 * (Nbd2); a file or rank there that tells the piece from no other like
 * it (R1d1 with rooks on a1 and f1) is no move.  A promotion typed
 * without its piece (e8, e7e8) is PROMOTE.  After a check mark (Nd2+),
 * decide is empty.
 */

void chess_input(FAR struct chess_pos_s *pos, FAR const char *typed,
                 FAR struct chess_input_s *in);

#endif /* __PNUT_OS_APPS_CHESS_CHESS_H */

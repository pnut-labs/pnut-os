/****************************************************************************
 * pnut-os/src/apps/chess/chessgame.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_CHESS_CHESSGAME_H
#define __PNUT_OS_APPS_CHESS_CHESSGAME_H

/* A game of Chess: its start, its moves and the position they reach,
 * the keys of every position for repetition, how it ended, what the
 * Games list shows of it, and the game saved as bytes and loaded back.
 *
 * The end, as the design note's Games section has it: checkmate;
 * stalemate; a draw claimed at threefold repetition or 50 moves;
 * automatic at fivefold, 75 moves (a mate on that move still mates), or
 * when neither side can mate; resigned; a draw agreed; out of time
 * (LoRa).  A game of CHESS_PLIES_MAX plies ends drawn too, a length the
 * rules above make unreachable in practice.
 *
 * About 11 KB: the app holds it on its heap, never on a stack.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include "chess.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Plies a game holds at most; bytes of the opponent's reference at
 * most; a saved game's fixed bytes, and its bytes at most
 */

#define CHESS_PLIES_MAX   1024
#define CHESS_PEER_MAX    32
#define CHESS_SAVED_FIXED 30
#define CHESS_SAVED_MAX   (CHESS_SAVED_FIXED + CHESS_PEER_MAX + \
                           CHESS_FEN_MAX + 2 * CHESS_PLIES_MAX)

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The result */

enum chess_result_e
{
  CHESS_ONGOING = 0,
  CHESS_WHITE_WINS,
  CHESS_BLACK_WINS,
  CHESS_DRAWN
};

/* How it ended.  MATE, STALEMATE, FIVEFOLD, SEVENTYFIVE, DEAD and
 * LENGTH come by themselves with the move that makes them; the rest
 * only by the owner's, or the opponent's, word.
 */

enum chess_end_e
{
  CHESS_END_NONE = 0,
  CHESS_END_MATE,
  CHESS_END_STALEMATE,
  CHESS_END_FIVEFOLD,           /* The position a fifth time */
  CHESS_END_SEVENTYFIVE,        /* 75 moves each, no capture or pawn's */
  CHESS_END_DEAD,               /* Neither side can mate */
  CHESS_END_LENGTH,             /* CHESS_PLIES_MAX plies */
  CHESS_END_RESIGNED,
  CHESS_END_AGREED,             /* A draw offered and taken */
  CHESS_END_REPETITION,         /* A draw claimed: threefold */
  CHESS_END_FIFTY,              /* A draw claimed: 50 moves */
  CHESS_END_TIME,               /* Out of time */
  CHESS_END_TIME_DRAWN,         /* Out of time, but the other side could
                                 * never mate: drawn */
  CHESS_END_COUNT
};

/* A draw that can be claimed now (Options' Draw row claims it, and
 * offers a draw when there is none)
 */

enum chess_claim_e
{
  CHESS_CLAIM_NONE = 0,
  CHESS_CLAIM_REPETITION,
  CHESS_CLAIM_FIFTY
};

/* The opponent */

enum chess_vs_e
{
  CHESS_VS_PHONE = 0,
  CHESS_VS_LORA
};

/* What the app keeps of a game besides its moves (the Games list, New
 * game).  peer is the LoRa opponent as the app refers to it, opaque
 * here: how a contact is named over the mesh is not settled yet.
 */

struct chess_meta_s
{
  uint8_t opponent;             /* chess_vs_e */
  uint8_t level;                /* 1 to 8 against the phone; 0 LoRa */
  uint8_t colour;               /* The owner's: CHESS_WHITE, _BLACK */
  bool flipped;                 /* The board turned (Options' Flip) */
  uint8_t days;                 /* LoRa: days per move, 0 no limit */
  uint8_t offer;                /* A draw offered: 0 none, 1 by White,
                                 * 2 by Black */
  uint16_t id;                  /* LoRa: the game's id */
  uint32_t started;             /* Seconds since 1970, the app's */
  uint32_t last;                /* The last move's or change's */
  uint8_t npeer;
  uint8_t peer[CHESS_PEER_MAX];
};

/* A game.  hashes[i] is the key of the position before move i; pos is
 * the position after the moves.
 */

struct chess_game_s
{
  struct chess_meta_s meta;
  struct chess_pos_s start;
  struct chess_pos_s pos;
  bool custom;                  /* Started from a FEN of its own */
  uint8_t result;               /* chess_result_e */
  uint8_t end;                  /* chess_end_e */
  uint16_t plies;
  uint16_t moves[CHESS_PLIES_MAX];
  uint64_t hashes[CHESS_PLIES_MAX];
};

/* A saved game as its header has it, without its moves (chess_game_peek()),
 * for the Games list; the side to move and the move's number, as the
 * game's position has them
 */

struct chess_saved_s
{
  struct chess_meta_s meta;
  uint8_t result;               /* chess_result_e */
  uint8_t end;                  /* chess_end_e */
  uint8_t side;
  uint16_t plies;
  uint16_t move;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* A new game from the start position, or from FEN (0 or -EINVAL, the
 * game left as it was); the meta cleared, for the app to fill
 */

void chess_game_new(FAR struct chess_game_s *g);
int chess_game_new_fen(FAR struct chess_game_s *g, FAR const char *fen);

/* A move played: 0; -EINVAL when it is not legal, -EPERM when the game
 * is over.  A draw the other side offered lapses.  The game ends by
 * itself when the move makes it end.
 */

int chess_game_play(FAR struct chess_game_s *g, uint16_t move);

/* The last move taken back (against the phone): 0; -ENOENT for none,
 * -EPERM after an end by word (resigned, agreed, claimed, out of time).
 * An end the move made by itself is undone with it.
 */

int chess_game_undo(FAR struct chess_game_s *g);

/* How many times the position now has stood in the game, now included
 * (positions alike: the same pieces, side to move, castling rights and
 * en passant captures)
 */

int chess_game_repetitions(FAR const struct chess_game_s *g);

/* The draw the side to move may claim now; or with move written as its
 * next (the position it makes the third time, or the 50 moves it
 * completes)
 */

enum chess_claim_e chess_game_claim_allowed(FAR struct chess_game_s *g);
enum chess_claim_e chess_game_claim_with(FAR struct chess_game_s *g,
                                         uint16_t move);

/* A draw claimed, now (move CHESS_NOMOVE) or with move, which is played:
 * 0, or -EPERM when no claim is allowed
 */

int chess_game_claim(FAR struct chess_game_s *g, uint16_t move);

/* The ends by word: side resigns; a draw agreed; side's time is out (the
 * other side wins, or the game is drawn when it could never mate).  0,
 * or -EPERM once the game is over.
 */

int chess_game_resign(FAR struct chess_game_s *g, int side);
int chess_game_agree(FAR struct chess_game_s *g);
int chess_game_time_out(FAR struct chess_game_s *g, int side);

/* side offers a draw (kept in the meta until the other side moves): 0,
 * or -EPERM once the game is over
 */

int chess_game_offer(FAR struct chess_game_s *g, int side);

/* The game into bytes (little-endian, versioned, a CRC-32 at the end):
 * their number; -ENOSPC when size is too small (CHESS_SAVED_MAX is
 * enough), -EINVAL for a meta no saved game may hold (a phone game's
 * level outside 1 to 8, LoRa's fields on a phone game, ...), which
 * chess_game_load() would refuse.  The bytes it needs (0: -EINVAL).
 */

int chess_game_save(FAR const struct chess_game_s *g, FAR uint8_t *buf,
                    size_t size);
size_t chess_game_saved_size(FAR const struct chess_game_s *g);

/* What a saved game's header says: 0; -EINVAL for bytes that are not a
 * whole game; -ENOTSUP for one that a later version of Chess saved, of which
 * no more can be told.  Its moves are not played, so that a list of many
 * games needs no room for one, and is quick: chess_game_load() may still
 * refuse them.
 */

int chess_game_peek(FAR struct chess_saved_s *s, FAR const uint8_t *buf,
                    size_t len);

/* A game out of bytes, every move played again and checked: 0; -EINVAL
 * for bytes that are not a game, or -ENOTSUP for a later version's, as
 * chess_game_peek() (the game is then a new one)
 */

int chess_game_load(FAR struct chess_game_s *g, FAR const uint8_t *buf,
                    size_t len);

#endif /* __PNUT_OS_APPS_CHESS_CHESSGAME_H */

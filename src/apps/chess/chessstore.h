/****************************************************************************
 * pnut-os/src/apps/chess/chessstore.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_CHESS_CHESSSTORE_H
#define __PNUT_OS_APPS_CHESS_CHESSSTORE_H

/* Chess's games on flash: a file each, <number>.game, the bytes of
 * chess_game_save(), replaced whole at each change (pnut/file.h), so that a
 * write cut short leaves the game as it was before it.  Every call here
 * blocks on the file system: on the app's worker, never on its loop.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "chessgame.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Games kept at most: with New game's, the 200 rows a list may hold
 * (RFC 0037); the highest number a game may have
 */

#define CHESSSTORE_MAX      199
#define CHESSSTORE_NUMBERS  9999

/* A file's bytes read at most: one more than a game's, so that a file too
 * long is seen to be
 */

#define CHESSSTORE_BUF      (CHESS_SAVED_MAX + 1)

/* The numbers taken, a bit each */

#define CHESSSTORE_TAKEN    (CHESSSTORE_NUMBERS / 8 + 1)

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* Why a file gives no game: a later version of Chess wrote it, or it is
 * one against a person, which this one has no opponent for; or it was not
 * read, or holds no game
 */

enum chessstore_unread_e
{
  CHESSSTORE_READ = 0,
  CHESSSTORE_NEWER,
  CHESSSTORE_DAMAGED
};

/* A game as the Games list shows it */

struct chessstore_game_s
{
  uint32_t last;                /* When it last changed, UTC seconds */
  uint16_t number;              /* Its file's, from 1 */
  uint16_t moves;               /* The move being played; over: those made */
  uint8_t level;
  uint8_t colour;               /* The owner's */
  uint8_t side;                 /* To move */
  uint8_t result;               /* chess_result_e */
  uint8_t unread;               /* chessstore_unread_e: only its number is
                                 * known, unless it is READ */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The games in the folder, the last changed first, those not read at the
 * end: how many, or a negated errno (a folder that is not there yet: 0).
 * Of more than CHESSSTORE_MAX, the first so many in that order.  taken
 * (CHESSSTORE_TAKEN bytes) says which numbers have a file, those left out
 * too.
 * A file whose replacing was cut short is put right on the way: the new
 * one, whole, takes the old one's place, and half of one goes; one of a
 * later Chess's stays, as this one cannot tell.  buf holds CHESSSTORE_BUF
 * bytes, list CHESSSTORE_MAX games.
 */

int chessstore_list(FAR const char *dir, FAR uint8_t *buf,
                    FAR struct chessstore_game_s *list, FAR uint8_t *taken);

/* A game as the list shows it */

void chessstore_of(FAR struct chessstore_game_s *e, uint16_t number,
                   FAR const struct chess_game_s *g);

/* The list's order (qsort()'s) */

int chessstore_compare(FAR const void *a, FAR const void *b);

/* A number no game of the list has, nor a file when they were listed */

uint16_t chessstore_free(FAR const struct chessstore_game_s *list,
                         int count, FAR const uint8_t *taken);

/* A number free again, its file deleted */

void chessstore_gone(FAR uint8_t *taken, uint16_t number);

/* A game's file: read into buf (CHESSSTORE_BUF bytes), its length;
 * replaced; deleted (0 when it was gone already).  Or a negated errno.
 */

int chessstore_read(FAR const char *dir, uint16_t number, FAR uint8_t *buf);
int chessstore_write(FAR const char *dir, uint16_t number,
                     FAR const uint8_t *buf, size_t len);
int chessstore_delete(FAR const char *dir, uint16_t number);

#endif /* __PNUT_OS_APPS_CHESS_CHESSSTORE_H */

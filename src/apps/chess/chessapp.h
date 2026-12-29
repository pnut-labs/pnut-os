/****************************************************************************
 * pnut-os/src/apps/chess/chessapp.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_CHESS_CHESSAPP_H
#define __PNUT_OS_APPS_CHESS_CHESSAPP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/language.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "pnut/ui.pnut.h"

#include "chessengine.h"
#include "chessgame.h"
#include "chessstore.h"

#ifdef CONFIG_LIBC_LOCALE_GETTEXT   /* The configuration: pnut/module.h's */
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The app's id (its service's name), and the service it uses: the system
 * UI alone
 */

#define CHESSAPP_ID       "org.pnut.chess"
#define CHESSAPP_UI       "ui"

/* The games, in the app's data */

#define CHESSAPP_DIR      "/var/lib/apps/org.pnut.chess/data/games"

/* Its strings, English, translated in its own domain, its id (RFC 0037):
 * _() a text, N_() one marked where it stands and translated where it is
 * drawn, NG_() a plural.  Without gettext (the tests), the English.
 */

#ifndef _                         /* The system UI's tests have theirs */
#  ifdef CONFIG_LIBC_LOCALE_GETTEXT
#    define _(s)        gettext(s)
#  else
#    define _(s)        (s)
#  endif
#  define N_(s)         s
#  define NG_(s, p, n)  pnut_language_ngettext(s, p, n)
#endif

/* Its screens: the games (a List), New game (a List whose rows open what
 * they choose), the board, the moves (a List); and the sheets over one, each
 * this and what it asks (enum chessapp_ask_e), so that an answer tells which
 * it was given to
 */

#define CHESSAPP_GAMES    1
#define CHESSAPP_NEW      2
#define CHESSAPP_BOARD    3
#define CHESSAPP_MOVES    4
#define CHESSAPP_SHEET    5

/* Options' ids */

#define CHESSAPP_OPT_NEW      1
#define CHESSAPP_OPT_DELETE   2
#define CHESSAPP_OPT_UNDO     3
#define CHESSAPP_OPT_HINT     4
#define CHESSAPP_OPT_MOVES    5
#define CHESSAPP_OPT_FLIP     6
#define CHESSAPP_OPT_DRAW     7   /* Claimed where one may be, else offered */
#define CHESSAPP_OPT_RESIGN   8
#define CHESSAPP_OPT_LEVEL    9
#define CHESSAPP_OPT_EARLIER  10
#define CHESSAPP_OPT_LATER    11

/* Rows' ids: a game's is its number; New game's own; New game's rows */

#define CHESSAPP_ROW_NEW      (CHESSSTORE_NUMBERS + 1)
#define CHESSAPP_ROW_LEVEL    1
#define CHESSAPP_ROW_COLOUR   2

/* New game's colours, a Choice's ids */

#define CHESSAPP_RANDOM       1
#define CHESSAPP_WHITE        2
#define CHESSAPP_BLACK        3

#define CHESSAPP_LEVEL        3   /* New game's at first */

/* Rows a message holds; a page of the moves */

#define CHESSAPP_ROWS         20

/* What a Board's line holds typed, with its NUL */

#define CHESSAPP_TYPED        17

/* The last move's words: a number of up to 4 digits, its dots, the SAN */

#define CHESSAPP_LAST         (8 + CHESS_SAN_MAX)

/* No square: chess's (0 to 63, a1 to h8) or the board's (from the top left,
 * as it is turned)
 */

#define CHESSAPP_NOWHERE      (-1)

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* What the sheet asks */

enum chessapp_ask_e
{
  CHESSAPP_ASK_NONE = 0,
  CHESSAPP_ASK_LEVEL,             /* New game's level: a Choice */
  CHESSAPP_ASK_COLOUR,            /* New game's colour: a Choice */
  CHESSAPP_ASK_RELEVEL,           /* The level of the game open: a Choice */
  CHESSAPP_ASK_PROMOTE,           /* What the pawn becomes: a Choice */
  CHESSAPP_ASK_RESIGN,
  CHESSAPP_ASK_DELETE,
  CHESSAPP_ASK_DAMAGED,           /* A file that holds no game: delete it? */

  /* What went wrong, OK its only answer */

  CHESSAPP_ASK_FULL,              /* As many games as Chess keeps */
  CHESSAPP_ASK_NOT_OPENED,
  CHESSAPP_ASK_NEWER,             /* ... by this version of Chess */
  CHESSAPP_ASK_NOT_DELETED,
  CHESSAPP_ASK_NOT_SAVED
};

/* What the line under the board says once, until the next thing done */

enum chessapp_said_e
{
  CHESSAPP_SAID_NONE = 0,
  CHESSAPP_SAID_NO_MOVE,          /* "No such move" */
  CHESSAPP_SAID_STUCK,            /* The piece chosen cannot move */
  CHESSAPP_SAID_NO_UNDO,
  CHESSAPP_SAID_NO_MOVES          /* No moves to list yet */
};

/* What the worker is doing: one job at a time */

enum chessapp_job_e
{
  CHESSAPP_IDLE = 0,
  CHESSAPP_LISTING,
  CHESSAPP_READING,
  CHESSAPP_SAVING,
  CHESSAPP_DELETING,
  CHESSAPP_THINKING
};

/* What is asked of the engine; of the games */

enum chessapp_think_e
{
  CHESSAPP_THINK_NONE = 0,
  CHESSAPP_THINK_MOVE,            /* The phone's */
  CHESSAPP_THINK_HINT             /* The owner's */
};

enum chessapp_want_e
{
  CHESSAPP_WANT_NONE = 0,
  CHESSAPP_WANT_OPEN,
  CHESSAPP_WANT_NEW
};

/* chess_think(), or a test's */

typedef CODE void (*chessapp_think_t)(FAR struct chess_engine_s *e,
                                      FAR const struct chess_think_s *t,
                                      FAR struct chess_result_s *r);

struct chessapp_s;

/* A job on the games' files, the worker's while it runs: the folder and the
 * number; the bytes; the game read, played again there and checked; the
 * games listed; how it went
 */

struct chessapp_file_s
{
  FAR struct chessapp_s *app;     /* For the loop alone */
  FAR const char *dir;
  uint16_t number;
  int ret;
  size_t len;
  uint8_t buf[CHESSSTORE_BUF];
  struct chess_game_s game;
  struct chessstore_game_s list[CHESSSTORE_MAX];
  uint8_t taken[CHESSSTORE_TAKEN];
};

/* A think, the worker's while it runs, but for cancel, which the loop sets
 * to stop it.  halted: it was, and what it found is not wanted.
 */

struct chessapp_brain_s
{
  FAR struct chessapp_s *app;     /* For the loop alone */
  FAR struct chess_engine_s *engine;
  chessapp_think_t think;
  struct chess_think_s ask;
  struct chess_result_s found;
  atomic_bool cancel;
  bool halted;                    /* The loop's alone */
};

/* The app, from the heap (about 50 KB, and the engine once it thinks) */

struct chessapp_s
{
  struct pnut_module_s module;    /* First */
  struct pnut_ui_client_s ui;
  bool ui_open;
  bool welcomed;
  bool hidden;                    /* Behind: it shows nothing */
  bool stopping;                  /* It leaves once the game is kept */
  bool leaving;                   /* ... and has asked to */
  bool finishing;                 /* The loop is to stop, once it is kept */
  uint16_t stream;
  int ret;                        /* The program's exit */

  /* The folder of the games, the clock, the random numbers, how long until
   * a think that failed is tried again, ms; the tests' own
   */

  FAR const char *dir;
  CODE uint32_t (*now)(void);
  CODE uint32_t (*random)(void);
  uint32_t again;

  /* The games kept, the last changed first, and the numbers of all files;
   * whether they could be read
   */

  struct chessstore_game_s games[CHESSSTORE_MAX];
  uint8_t taken[CHESSSTORE_TAKEN];
  int ngames;
  bool listed;

  /* The game open: its number (0: none), whether it changed since it was
   * last written, why the last write failed; its last move's words
   */

  struct chess_game_s game;
  uint16_t number;
  bool changed;
  int unsaved;
  char last[CHESSAPP_LAST];

  /* Its board: a piece picked up, a move hinted; the cursor on the board,
   * and where it was last; what is typed; what is said; whether the phone
   * declined a draw with its last move; what the screen was last given
   */

  int8_t picked;
  uint16_t hint;
  int8_t cursor;
  uint8_t at;
  char typed[CHESSAPP_TYPED];
  uint8_t said;                   /* enum chessapp_said_e */
  bool declined;
  uint32_t owed;                  /* A serial its answer was not sent for */
  bool owed_clear;
  bool stale;                     /* The screen was not sent: no room */
  uint8_t shown_options;
  bool shown_board;
  bool shown_off;
  char shown_middle[17];
  char shown_tag[17];

  /* The screen, and the sheet over it: what it asks, of which game, for
   * which move, typed under which serial; what is to be told once nothing
   * asks, and whether the games were listed anew under a sheet
   */

  uint8_t screen;                 /* 0: none yet */
  uint8_t ask;                    /* enum chessapp_ask_e */
  uint8_t tell;                   /* The same: what went wrong, or NONE */
  bool renewed;
  uint16_t subject;
  uint8_t from;
  uint8_t to;
  uint32_t serial;

  uint16_t focus;                 /* The games' row focused; 0: the first */
  uint8_t level;                  /* New game's */
  uint8_t colour;
  uint16_t first;                 /* The moves' page: its first pair */

  /* The worker: what it does, what it is to do */

  uint8_t busy;                   /* enum chessapp_job_e */
  bool relist;
  uint16_t remove;                /* A game to delete, or 0 */
  uint8_t want;                   /* enum chessapp_want_e */
  uint16_t want_number;
  uint8_t think;                  /* enum chessapp_think_e: asked, or under
                                   * way */
  bool fresh;                     /* Another game than the last think's */
  FAR struct pnut_timer_s *retry; /* A think that failed: again later */
  bool starved;                   /* ... for want of memory */

  struct chessapp_file_s file;
  struct chessapp_brain_s brain;

  pnut_ui_show_request_t show;
  pnut_ui_update_request_t update;
  pnut_ui_rows_request_t rows;
  pnut_ui_resume_request_t resume;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The app's module, to add to a loop with one worker: it connects to the
 * system UI, opens, reads the games and shows them.  The engine's memory
 * given back, once the loop is gone.
 */

void chessapp_init(FAR struct chessapp_s *d);
void chessapp_free(FAR struct chessapp_s *d);

/* Whether the owner is to move in the game open; whether a hint is being
 * thought of
 */

bool chessapp_turn(FAR const struct chessapp_s *d);
bool chessapp_hinting(FAR const struct chessapp_s *d);

/* A square of chess's as the board's, and back: the same step both ways */

int chessapp_flip(FAR const struct chessapp_s *d, int square);

/* chesswords.c: the screens, each built into d->show from the state (so
 * that the screens' tests draw them as the app sends them): the games, New
 * game, the board, the moves, the sheet that asks (d->ask)
 */

void chessapp_build_games(FAR struct chessapp_s *d);
void chessapp_build_new(FAR struct chessapp_s *d);
void chessapp_build_board(FAR struct chessapp_s *d);
void chessapp_build_moves(FAR struct chessapp_s *d);
void chessapp_build_ask(FAR struct chessapp_s *d);

/* A row of the games, by its index, New game's the last; a row of New
 * game's, by its id
 */

void chessapp_row(FAR struct chessapp_s *d, FAR pnut_ui_row_t *row, int i);
void chessapp_new_row(FAR struct chessapp_s *d, FAR pnut_ui_row_t *row,
                      uint32_t id);

/* The board's parts, for an Update: its squares and its line, the middle
 * softkey's label and whether it is off, the header's tag; the options it
 * has now, told apart by a number, as only a Show changes them
 */

void chessapp_board(FAR struct chessapp_s *d, FAR pnut_ui_board_t *b);
FAR const char *chessapp_middle(FAR struct chessapp_s *d);
bool chessapp_middle_off(FAR struct chessapp_s *d);
void chessapp_tag(FAR struct chessapp_s *d, FAR char *tag, size_t size);
uint8_t chessapp_options(FAR struct chessapp_s *d);

/* The last move's words into d->last ("6. Nf3", "6… O-O"), after the game
 * changed; how many rows its moves take
 */

void chessapp_last(FAR struct chessapp_s *d);
int chessapp_pairs(FAR const struct chessapp_s *d);

#endif /* __PNUT_OS_APPS_CHESS_CHESSAPP_H */

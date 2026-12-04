/****************************************************************************
 * pnut-os/src/apps/twofold/foldapp.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_TWOFOLD_FOLDAPP_H
#define __PNUT_OS_APPS_TWOFOLD_FOLDAPP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/language.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "pnut/ui.pnut.h"

#include "fold.h"

#ifdef CONFIG_LIBC_LOCALE_GETTEXT   /* The configuration: pnut/module.h's */
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The app's id (its service's name), and the service it uses: the system
 * UI alone
 */

#define FOLDAPP_ID        "org.pnut.twofold"
#define FOLDAPP_UI        "ui"

/* The game in play, kept in the app's data */

#define FOLDAPP_PATH      "/var/lib/apps/org.pnut.twofold/data/game"

/* A change written this long after it (ms), with those made meanwhile,
 * and at once when the app goes: writing the game took a quarter to half
 * a second on the T-Deck Max (measured), its loop held meanwhile, and a
 * flash write holds the whole phone while it lasts; so a burst of moves
 * is written once
 */

#define FOLDAPP_KEEP_DELAY 2000

/* Its strings, English, translated in its own domain, its id (RFC 0037):
 * _() a text, NG_() a plural.  Without gettext (the tests), the English.
 */

#ifndef _                         /* The system UI's tests have theirs */
#  ifdef CONFIG_LIBC_LOCALE_GETTEXT
#    define _(s)        gettext(s)
#  else
#    define _(s)        (s)
#  endif
#  define NG_(s, p, n)  pnut_language_ngettext(s, p, n)
#endif

/* Its screen, the board (a Grid), and the sheet over it */

#define FOLDAPP_SCREEN    1
#define FOLDAPP_SHEET     2

/* Options' ids */

#define FOLDAPP_OPT_NEW   1       /* New game (Confirm while playing) */
#define FOLDAPP_OPT_UNDO  2
#define FOLDAPP_OPT_SIZE  3       /* Board size (a Choice) */

/* A tile of this level and up is drawn inverted, so that the large ones
 * stand out on e-paper
 */

#define FOLDAPP_INVERTED  6

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* What the sheet over the board asks */

enum foldapp_ask_e
{
  FOLDAPP_ASK_NONE = 0,
  FOLDAPP_ASK_NEW,                /* Start a new game? */
  FOLDAPP_ASK_SIZE,               /* Board size: 4 x 4 or 5 x 5 */
  FOLDAPP_ASK_RESIZE,             /* A new game on the size chosen? */
  FOLDAPP_ASK_OVER                /* No moves left: New game */
};

/* The app: its connection, the game, its file and its random numbers (the
 * tests' own), the write due and its delay (the tests' own too), what the
 * sheet asks, the size chosen for a new game asked about, the primary
 * action (Undo) as last shown; the requests it makes (large, so in this
 * state, which main() takes from the heap)
 */

struct foldapp_s
{
  struct pnut_module_s module;    /* First */
  struct pnut_ui_client_s ui;
  bool ui_open;
  bool welcomed;                  /* Welcome came: the game loaded */
  bool leaving;
  uint16_t stream;
  int ret;                        /* The program's exit */

  struct fold_s game;
  FAR const char *path;
  fold_random_t random;
  FAR void *random_arg;
  FAR struct pnut_timer_s *keep;  /* The write due, or NULL */
  uint32_t keep_delay;            /* FOLDAPP_KEEP_DELAY */
  bool changed;                   /* Since the game was written */
  uint8_t ask;                    /* enum foldapp_ask_e */
  uint8_t size;                   /* FOLDAPP_ASK_RESIZE's */
  bool undo_on;

  pnut_ui_show_request_t show;
  pnut_ui_update_request_t update;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The app's module, to add to a loop: it connects to the system UI, opens
 * and shows the game saved, or a new one
 */

void foldapp_init(FAR struct foldapp_s *d);

/* The game from its file (0, or a negated errno: a new game in its place),
 * and into it (0, or a negated errno)
 */

int foldapp_load(FAR struct foldapp_s *d);
int foldapp_save(FAR struct foldapp_s *d);

/* The board, built into d->show from the game (so that the screens' tests
 * draw it as the app sends it); its grid alone, for an Update; the sheet
 * that asks (ask)
 */

void foldapp_build(FAR struct foldapp_s *d);
void foldapp_grid(FAR struct foldapp_s *d, FAR pnut_ui_grid_t *g);
void foldapp_build_ask(FAR struct foldapp_s *d, uint8_t ask);

#endif /* __PNUT_OS_APPS_TWOFOLD_FOLDAPP_H */

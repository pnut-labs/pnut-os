/****************************************************************************
 * pnut-os/src/apps/notes/notesapp.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_NOTES_NOTESAPP_H
#define __PNUT_OS_APPS_NOTES_NOTESAPP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/language.h>
#include <pnut/module.h>

#include "pnut/ui.pnut.h"

#include "notestore.h"

#ifdef CONFIG_LIBC_LOCALE_GETTEXT   /* The configuration: pnut/module.h's */
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The app's id (its service's name), and the service it uses */

#define NOTESAPP_ID      "org.pnut.notes"
#define NOTESAPP_UI      "ui"

/* Its strings, English, translated in its own domain, its id (RFC 0037),
 * as Messages' (msgapp.h)
 */

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  define _(s)          gettext(s)
#else
#  define _(s)          (s)
#endif

/* A page of rows, as the system UI asks for them (RFC 0037) */

#define NOTESAPP_ROWS    20

/* Its screens' ids */

#define NOTESAPP_LIST    1        /* N1, or Empty */
#define NOTESAPP_NOTE    2        /* A note opened, or a new one */
#define NOTESAPP_SHEET   3        /* A Confirm over either */

/* Options' ids (N7: New note, Pin, Delete); a Confirm that only says
 * what failed
 */

#define NOTESAPP_OPT_NEW     1
#define NOTESAPP_OPT_PIN     2
#define NOTESAPP_OPT_DELETE  3
#define NOTESAPP_OPT_FAILED  4

/* A row's id: the listing's generation above its index + 1, so that a key
 * pressed on a row of an older listing finds no note rather than another
 * one (NOTES_MAX is under 256)
 */

#define NOTESAPP_ROW_BITS  8
#define NOTESAPP_GEN_MAX   0x7fffff

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The app: its connection to the system UI, the screen shown, the store
 * and its job, the Confirm open.  The store is large: main() takes the
 * whole state from the heap.
 */

struct notesapp_s
{
  struct pnut_module_s module;    /* First */
  struct pnut_ui_client_s ui;
  bool ui_open;
  bool welcomed;
  bool hidden;                    /* Kept warm behind (Hidden) */
  bool leaving;
  uint16_t stream;
  uint8_t screen;                 /* NOTESAPP_LIST, NOTESAPP_NOTE, or 0 */
  int ret;                        /* The program's exit */

  /* The notes listed: their generation (the rows' ids); whether they are
   * read, or could not be
   */

  uint32_t gen;
  bool listed;
  bool unreadable;

  /* The store's job: one at a time.  A list asked while one runs is read
   * once it is done; a pin or a delete asked then waits in op.
   */

  uint8_t job;                    /* NOTES_LIST..., 0: none */
  bool relist;
  uint8_t op;                     /* NOTES_PIN, NOTES_DELETE, 0: none */
  bool op_pinned;
  char op_name[NOTES_NAME_MAX + 1];

  /* A pin or a delete that failed, said once the list is shown again */

  uint8_t failed;
  int failed_ret;

  /* The note to focus once listed (by its file), or none */

  char focus[NOTES_NAME_MAX + 1];

  /* A page of rows asked for while the notes are listed: answered once
   * they are
   */

  bool page_owed;
  uint32_t page_first;

  /* What the Confirm open asks about: an option's id, the note */

  uint32_t asking;
  char subject[NOTES_NAME_MAX + 1];

  /* The note open on NOTESAPP_NOTE (its file; empty: a new one), and its
   * title
   */

  char open[NOTES_NAME_MAX + 1];
  char open_title[NOTES_LINE_MAX + 1];

  struct notes_s store;
  pnut_ui_show_request_t show;
  pnut_ui_rows_request_t rows;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The app's module, to add to a loop with a worker: it connects to the
 * system UI, opens, lists the notes in dir (NULL: NOTES_DIR) and shows
 * them
 */

void notesapp_init(FAR struct notesapp_s *d, FAR const char *dir);

/* Its screens, built in d->show from what it holds, for the system UI:
 * the list of the notes listed (N1), Empty without any, or that they
 * could not be read; a Confirm sheet; the note opened or a new one
 */

void notesapp_build_list(FAR struct notesapp_s *d);
void notesapp_build_confirm(FAR struct notesapp_s *d, uint32_t option,
                            FAR const char *question,
                            FAR const char *detail,
                            FAR const char *confirm);
void notesapp_build_note(FAR struct notesapp_s *d);

/* A listed note's row; the index of the note a row's id names, or -1 */

void notesapp_row(FAR struct notesapp_s *d, FAR pnut_ui_row_t *row,
                  uint16_t i);
int notesapp_index(FAR struct notesapp_s *d, uint32_t row);

#endif /* __PNUT_OS_APPS_NOTES_NOTESAPP_H */

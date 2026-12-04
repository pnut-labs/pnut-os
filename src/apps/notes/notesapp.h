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

#include "edtext.h"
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
#define NOTESAPP_NOTE    2        /* A note typed in the Editor (N4), or a
                                   * new one */
#define NOTESAPP_SHEET   3        /* A Confirm over one */
#define NOTESAPP_READ    4        /* A note read (N3, choice 1B) */

/* Options' ids (N7: New note, Pin, Delete); a Confirm that only says
 * what failed
 */

#define NOTESAPP_OPT_NEW     1
#define NOTESAPP_OPT_PIN     2
#define NOTESAPP_OPT_DELETE  3
#define NOTESAPP_OPT_FAILED  4
#define NOTESAPP_OPT_DISCARD 5    /* The Editor's Cancel, typed into */

/* What the store's save does (one waits at a time): the Editor's newest
 * text saved; Discard's, the note as opened put back, or a new one's file
 * deleted
 */

#define NOTESAPP_SAVE_TEXT     1
#define NOTESAPP_SAVE_DISCARD  2

/* The resume token (RFC 0037): a mode, the cursor (4 bytes, least
 * significant first), the note's file
 */

#define NOTESAPP_PLACE_READ  'R'
#define NOTESAPP_PLACE_EDIT  'E'
#define NOTESAPP_PLACE_NEW   'N'
#define NOTESAPP_PLACE_HEAD  5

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

  /* The note open, read or typed (N3, N4): its file (empty: a new one
   * not saved yet), its title; whether this opening made its file (a new
   * one: Discard deletes it), and whether the file changed since it was
   * opened (Discard puts it back).  The notes changed since they were
   * listed (stale): listed again for the list.
   */

  char open[NOTES_NAME_MAX + 1];
  char open_title[NOTES_LINE_MAX + 1];
  bool created;
  bool changed;
  bool stale;

  /* Its text as opened, or as adopted since (what Reading shows, what
   * Discard puts back), and the Editor's newest, read back into text
   * (latest: text has it, newer than orig, not saved or not adopted yet),
   * with where typing was
   */

  size_t orig_len;
  size_t text_len;
  bool latest;
  bool has_cursor;
  uint32_t cursor;

  /* The Editor's texts (UiEdited): the newest waiting to be read (one;
   * read once nothing is written, read or saved from text), and the
   * opening it came in (epoch: one more at each opening and Discard, so
   * that a text of before is never saved over); the text whose reading
   * failed and was asked once more (its serial, 0: none).  Cancel or
   * Discard left the Editor (cancelled): a text it sends up after is
   * dropped until it is shown again, never saved over the note (only
   * Done's Reading takes the text typed after it).
   */

  bool cancelled;
  uint32_t epoch;
  bool ev_waiting;
  pnut_ui_edited_t ev;
  uint32_t ev_epoch;
  uint32_t read_epoch;
  uint32_t retried;

  /* A save waiting (NOTESAPP_SAVE_*, 0: none), of which opening; Done's
   * Reading after it; the save running; the line under the Editor says
   * a save failed
   */

  uint8_t save;
  uint32_t save_epoch;
  bool save_done;
  uint8_t saving;
  uint32_t saving_epoch;
  bool saving_done;
  bool line_set;

  /* A note to open (a NOTESAPP_PLACE_*, 0: none), its file and where
   * typing starts (UINT32_MAX: the end): opened once the texts of the
   * one before are saved.  Then its text to read (its file in open), the
   * opening the read is for; the screen to show once its text is settled
   * (0: none), and whether the text saved for Reading (Done's, or one sent
   * up as the Editor gave way to it) is to be taken as the note's (adopt).
   * Stop came: the app leaves once the texts are saved.
   */

  uint8_t want;
  char want_name[NOTES_NAME_MAX + 1];
  uint32_t want_cursor;
  bool read_owed;
  uint8_t read_mode;
  uint32_t read_job_epoch;
  uint8_t owed;
  bool adopt;
  bool stopping;
  bool pumping;
  bool pump_again;

  struct edtext_s ed;
  struct notes_s store;
  pnut_ui_show_request_t show;
  pnut_ui_rows_request_t rows;
  pnut_ui_update_request_t update;
  pnut_ui_resume_request_t resume;
  char orig[NOTES_TEXT_MAX + 1];
  char text[NOTES_TEXT_MAX + 1];

  /* A text sent up as it is read back (edtext's buffer): copied into text
   * once read whole, so that a reading that fails part way leaves text as
   * it was
   */

  char up[NOTES_TEXT_MAX + 1];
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
 * could not be read; a Confirm sheet; the note open typed in the Editor
 * (N4) or a new one, and read (N3).  The Editor's Show names the size of
 * the text (text, typed: d->latest's; read: d->orig), which the app
 * writes after it (edtext.h).
 */

void notesapp_build_list(FAR struct notesapp_s *d);
void notesapp_build_confirm(FAR struct notesapp_s *d, uint32_t option,
                            FAR const char *question,
                            FAR const char *detail,
                            FAR const char *confirm);
void notesapp_build_note(FAR struct notesapp_s *d);
void notesapp_build_reading(FAR struct notesapp_s *d);

/* A listed note's row; the index of the note a row's id names, or -1 */

void notesapp_row(FAR struct notesapp_s *d, FAR pnut_ui_row_t *row,
                  uint16_t i);
int notesapp_index(FAR struct notesapp_s *d, uint32_t row);

#endif /* __PNUT_OS_APPS_NOTES_NOTESAPP_H */

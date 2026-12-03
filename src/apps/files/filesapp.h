/****************************************************************************
 * pnut-os/src/apps/files/filesapp.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_FILES_FILESAPP_H
#define __PNUT_OS_APPS_FILES_FILESAPP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/tz.h>

#include "pnut/storage.topics.h"
#include "pnut/time.topics.h"
#include "pnut/ui.pnut.h"

#include "edtext.h"
#include "filelist.h"
#include "fileops.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The app's id (its service's name), and the service it uses */

#define FILESAPP_ID      "org.pnut.files"
#define FILESAPP_UI      "ui"

/* A page of rows, as the system UI asks for them (RFC 0037) */

#define FILESAPP_ROWS    20

/* A listing that takes longer shows Busy (files.md, proposed) */

#define FILESAPP_BUSY_MS 700

/* Its screens' ids */

#define FILESAPP_VOLUMES 1        /* F1 */
#define FILESAPP_FOLDER  2        /* F2, Empty for its states, or Busy */
#define FILESAPP_DETAILS 3        /* A name's Details */
#define FILESAPP_RENAME  4        /* Rename's Form */
#define FILESAPP_SHEET   5        /* A Confirm or a Busy over one */
#define FILESAPP_TEXT    6        /* A text file read (choice 2B) */

/* Options' ids (F3: Rename R, Details I, Delete X); a Confirm that only
 * says something
 */

#define FILESAPP_OPT_RENAME   1
#define FILESAPP_OPT_DETAILS  2
#define FILESAPP_OPT_DELETE   3
#define FILESAPP_OPT_SAID     4

/* F1's row, the SD card; Rename's row, the name */

#define FILESAPP_CARD_ROW     1
#define FILESAPP_NAME_ROW     1

/* A folder row's id: the listing's generation above its index + 1, so
 * that a key pressed on a row of an older listing finds no name rather
 * than another one (FILES_ROWS is under 256)
 */

#define FILESAPP_ROW_BITS     8
#define FILESAPP_GEN_MAX      0x7fffff

/* What a details job is read for */

#define FILESAPP_FOR_SHOW     1   /* A folder's first page, then Show */
#define FILESAPP_FOR_ROWS     2   /* A page the system UI asked for */
#define FILESAPP_FOR_DETAILS  3   /* A name's Details */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The app: its connection to the system UI, the screen shown, the card's
 * state on the storage topic, the folder listed and the job on it, the
 * name the owner acts on.  The listing is large: main() takes the whole
 * state from the heap.
 */

struct filesapp_s
{
  struct pnut_module_s module;    /* First */
  struct pnut_ui_client_s ui;
  bool ui_open;
  bool welcomed;
  bool leaving;
  uint16_t stream;
  uint8_t screen;                 /* FILESAPP_VOLUMES..., or 0 */
  int ret;                        /* The program's exit */
  char root[FILES_PATH_MAX];      /* The card's mount */

  /* The clock: time(), or a test's */

  CODE time_t (*now)(FAR time_t *t);

  /* The storage topic: the card as Storage found it at start; one whose
   * calls failed since is gone (it stays "mounted")
   */

  struct pnut_storage_info_reader_s storage;
  bool storage_open;
  pnut_storage_info_t info;
  bool card_gone;

  /* The time topic: the owner's zone, for which year it is now */

  struct pnut_time_change_reader_s time;
  bool time_open;
  struct pnut_tz_s tz;

  /* The folder shown (or being read): what it shows (FILES_READY...),
   * its listing's generation (the rows' ids), whether it is listed
   */

  char path[FILES_PATH_MAX];
  uint8_t state;
  uint32_t gen;
  bool listed;

  /* The job running, one at a time: FILES_LIST, FILES_DETAILS (for
   * which, FILESAPP_FOR_*), FILES_RENAME, FILES_REMOVE; 0 none.  A
   * folder asked for meanwhile waits in want, read once it is done; a
   * page asked for, in page_owed.
   */

  uint8_t job;
  uint8_t detail_for;
  bool want_set;
  char want[FILES_PATH_MAX];
  bool page_owed;
  uint32_t page_first;
  int16_t details_owed;           /* A name's Details asked; -1 none */
  bool details_wanted;            /* ... still to show: no name chosen
                                   * since */

  /* The name to focus once listed, or none */

  char focus[FILES_NAME_MAX + 1];

  /* A listing slower than busy_ms shows Busy */

  FAR struct pnut_timer_s *busy_timer;
  uint32_t busy_ms;

  /* The name the owner acts on (Details, Rename, Delete): its name, the
   * folder it was listed in (renamed or deleted there, whatever folder
   * the app has gone to since), its kind, its details once read; the
   * screen Rename goes back to, whether its Form is still about the
   * subject (not once another name is chosen), the name it gives; the
   * Confirm open, and what follows it (void once the app goes to
   * another folder; Delete's, once another name is chosen)
   */

  char subject[FILES_NAME_MAX + 1];
  char subject_dir[FILES_PATH_MAX];
  uint8_t subject_kind;
  struct files_detail_s subject_detail;
  uint8_t back;
  bool renaming;
  char renamed[FILES_NAME_MAX + 1];
  uint32_t asking;
  bool relist_after;

  /* A text file opened (the subject, choice 2B): read whole on the
   * worker (text_wanted: still to show, not once another name or folder
   * is chosen), then shown in the Editor's read-only mode, its text kept
   * while it is (Shown shows it again)
   */

  struct files_text_s text_job;
  bool text_wanted;
  struct edtext_s ed;
  size_t text_len;

  struct files_op_s op;
  struct files_s list;
  pnut_ui_show_request_t show;
  pnut_ui_rows_request_t rows;
  char text[FILES_TEXT_MAX + 1];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The app's module, to add to a loop with a worker: it connects to the
 * system UI and the topics, opens, and shows the volumes (F1); the card
 * is at root (NULL: FILES_ROOT)
 */

void filesapp_init(FAR struct filesapp_s *d, FAR const char *root);

/* Its screens, built in d->show from what it holds, for the system UI:
 * the volumes (F1); the folder listed (F2), or Empty for what it shows
 * (no card, can't read, can't open, empty); Busy while it is read;
 * Details of the subject; Rename's Form; a Confirm sheet; Busy's sheet
 * while a folder is deleted; the subject, a text file, in the Editor's
 * read-only mode (its Show names the text's size: d->text_len)
 */

void filesapp_build_volumes(FAR struct filesapp_s *d);
void filesapp_build_folder(FAR struct filesapp_s *d);
void filesapp_build_reading(FAR struct filesapp_s *d);
void filesapp_build_details(FAR struct filesapp_s *d);
void filesapp_build_rename(FAR struct filesapp_s *d);
void filesapp_build_confirm(FAR struct filesapp_s *d, uint32_t option,
                            FAR const char *question,
                            FAR const char *detail,
                            FAR const char *confirm);
void filesapp_build_deleting(FAR struct filesapp_s *d);
void filesapp_build_text(FAR struct filesapp_s *d);

/* A listed name's row; the index of the name a row's id names, or -1
 * (also while the app goes to another folder: a row of the one left)
 */

void filesapp_row(FAR struct filesapp_s *d, FAR pnut_ui_row_t *row,
                  uint16_t i);
int filesapp_index(FAR struct filesapp_s *d, uint32_t row);

/* A day as a row's detail shows it ("Sat 26 Sep", another year's "26 Sep
 * 2025"), and a time as Details' Modified does ("Sat 26 Sep 2026,
 * 14:07"): of a stamp on the card, its wall time (a computer writes its
 * own, and NuttX's FAT reads it as if it were UTC), shown as it is; the
 * owner's zone says only which year it is now
 */

void filesapp_day(FAR struct filesapp_s *d, int64_t at, int64_t now,
                  FAR char *buf, size_t size);
void filesapp_when(FAR struct filesapp_s *d, int64_t at, FAR char *buf,
                   size_t size);

/* Where a folder is, as a title and Details' Where say it: "SD card »
 * Maps", its start cut for a long one
 */

void filesapp_where(FAR struct filesapp_s *d, FAR const char *path,
                    FAR char *buf, size_t size);

#endif /* __PNUT_OS_APPS_FILES_FILESAPP_H */

/****************************************************************************
 * pnut-os/src/apps/notes/notestore.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_NOTES_NOTESTORE_H
#define __PNUT_OS_APPS_NOTES_NOTESTORE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/loop.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Notes' store (the canvas's Note-Spec): one note, one Markdown file in
 * the app's data folder.  A file is named after the note's first line
 * with text (# marks left out), cut to 60 bytes, characters unsafe in a
 * file name replaced by '-', and " 2", " 3"... added when the name is
 * taken.  Pinned is "pinned: true" in the file's front matter, which the
 * Editor never sees: read gives the text after it, and save keeps it.
 * A save writes NOTES_TEMP and renames it over the note.
 *
 * Every call touches flash: list opens each note, and a save rewrites a
 * whole file (30-50 ms per KB, measured 2026-10-30).  The app runs them
 * on a worker with notes_start_*(), one at a time; the blocking calls are
 * for the tests, and for the worker.  A note's text and names are never
 * logged.
 */

#define NOTES_DIR        "/var/lib/apps/org.pnut.notes/data"
#define NOTES_MAX        200            /* Notes listed */
#define NOTES_TEXT_MAX   (32 * 1024)    /* A note's text, in bytes */
#define NOTES_ALL_MAX    (256 * 1024)   /* All notes' files together */
#define NOTES_NAME_MAX   64             /* A file name (littlefs's) */
#define NOTES_BASE_MAX   60             /* The first line, in a name */
#define NOTES_LINE_MAX   48             /* A title or a preview (UiRow) */
#define NOTES_DIR_MAX    62             /* The folder's path */
#define NOTES_PATH_MAX   (NOTES_DIR_MAX + 1 + NOTES_NAME_MAX + 1)
#define NOTES_HEAD       640            /* Read of a note for the list */
#define NOTES_FRONT_MAX  512            /* Its front matter, at most */
#define NOTES_TEMP       ".save"        /* A save's file, renamed after */
#define NOTES_EXT        ".md"

/* What a job does */

#define NOTES_LIST       1
#define NOTES_READ       2
#define NOTES_SAVE       3
#define NOTES_PIN        4
#define NOTES_DELETE     5

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A note as the list shows it */

struct notes_entry_s
{
  char name[NOTES_NAME_MAX + 1];  /* Its file's name */

  /* Its first line with text, and the next one */

  char title[NOTES_LINE_MAX + 1];
  char preview[NOTES_LINE_MAX + 1];
  int64_t modified;               /* Last written, seconds since 1970 */
  uint32_t size;                  /* Its file's bytes */
  bool pinned;
};

struct notes_s;

/* Called on the loop when a job is done: ret is the blocking call's */

typedef CODE void (*notes_done_t)(FAR struct notes_s *n, int ret,
                                  FAR void *arg);

/* A job: what, its input and its result */

struct notes_job_s
{
  uint8_t op;                     /* NOTES_LIST... */
  bool pinned;                    /* Pin: in */
  char name[NOTES_NAME_MAX + 1];  /* In: the note; save: out, its name */
  FAR char *text;                 /* Read: out; save: in */
  size_t len;                     /* Read: out; save: in */
  size_t size;                    /* Read: text's room */
  int ret;
  notes_done_t done;
  FAR void *arg;
};

/* The store: the folder, the notes listed, pinned first then newest, and
 * all notes counted (the limits); a job's state, and room to read in.
 * Large: the app keeps it on the heap.
 */

struct notes_s
{
  char dir[NOTES_DIR_MAX + 1];
  struct notes_entry_s entries[NOTES_MAX];
  uint16_t count;                 /* Entries listed */
  uint16_t all;                   /* Notes in the folder */
  uint32_t bytes;                 /* Their files' bytes */
  bool counted;                   /* all and bytes known */
  bool recovered;                 /* A save's leftover dealt with */
  bool busy;                      /* A job is running */
  struct notes_job_s job;
  char head[NOTES_HEAD];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The store in dir (NULL: NOTES_DIR), nothing listed yet: zero (OK), or
 * -ENAMETOOLONG for a path over NOTES_DIR_MAX
 */

int notes_init(FAR struct notes_s *n, FAR const char *dir);

/****************************************************************************
 * Name: notes_list
 *
 * Description:
 *   List the notes: at most NOTES_MAX, pinned first, then the newest; and
 *   count them all.  No folder yet is no notes.  A save's file left by a
 *   restart, or by a save or a pin whose rename failed, may be a note's
 *   only copy (NuttX's rename removes the file it replaces first): it
 *   becomes a note named after its first line, beside the old one if
 *   that is still there, or goes when it has no text.  A save or a pin
 *   does this first too, as they write that file, and fail while it
 *   can't be done.
 *
 * Returned Value:
 *   Zero (OK), or a negated errno value.
 *
 ****************************************************************************/

int notes_list(FAR struct notes_s *n);

/****************************************************************************
 * Name: notes_read
 *
 * Description:
 *   Read a note's text, without its front matter, NUL-terminated.
 *
 * Returned Value:
 *   Zero (OK), *len set; -EFBIG when it is size or more; -ENOENT; or
 *   another negated errno value.
 *
 ****************************************************************************/

int notes_read(FAR struct notes_s *n, FAR const char *name,
               FAR char *text, size_t size, FAR size_t *len);

/****************************************************************************
 * Name: notes_save
 *
 * Description:
 *   Save a note's text: a new one when name is NULL.  It is named after
 *   its first line; a changed first line renames it.  Its front matter
 *   (pinned, and lines kept for others) stays.
 *
 * Input Parameters:
 *   n     - The store.
 *   name  - The note's file, or NULL.
 *   text  - Its text, len bytes.
 *   saved - Its file's name once saved: NOTES_NAME_MAX + 1 bytes.
 *
 * Returned Value:
 *   Zero (OK); -EFBIG for a text over NOTES_TEXT_MAX ("Full: a note holds
 *   32 KB"); -ENOSPC when NOTES_ALL_MAX, NOTES_MAX notes or the flash
 *   would be passed ("Not saved: no room"); -ENODATA for a text with
 *   nothing in it, which is not saved; -ENOENT when the note is gone; or
 *   another negated errno value.  A save that failed leaves the note as
 *   it was, but for a rename that failed once NuttX had removed it: then
 *   the new text waits in NOTES_TEMP for the next list, save or pin to
 *   put in place, named after its first line, and saves and pins fail
 *   until that can be done.
 *
 ****************************************************************************/

int notes_save(FAR struct notes_s *n, FAR const char *name,
               FAR const char *text, size_t len, FAR char *saved);

/****************************************************************************
 * Name: notes_pin
 *
 * Description:
 *   Pin or unpin a note.  Its text and its time stay as they are.  A
 *   rename that fails leaves it as notes_save() says.
 *
 ****************************************************************************/

int notes_pin(FAR struct notes_s *n, FAR const char *name, bool pinned);

/****************************************************************************
 * Name: notes_delete
 *
 * Description:
 *   Delete a note's file.
 *
 ****************************************************************************/

int notes_delete(FAR struct notes_s *n, FAR const char *name);

/****************************************************************************
 * Name: notes_start_*
 *
 * Description:
 *   The calls above, on one of the loop's workers: done is called on the
 *   loop with what the call returned; a read's length is in n->job.len,
 *   a saved note's name in n->job.name.  One job at a time: until done
 *   runs, the loop leaves the store, the text and the buffer alone, but
 *   for the list (entries, count), which only a list job writes: rows
 *   can be answered from it during the others.  The loop needs a worker,
 *   with a stack of 6 KB as Data's has, for littlefs under the calls.
 *
 * Returned Value:
 *   Zero (OK); -EBUSY while a job runs, or when the queue is full;
 *   -ENOSYS when the loop has no workers.
 *
 ****************************************************************************/

int notes_start_list(FAR struct pnut_loop_s *loop, FAR struct notes_s *n,
                     notes_done_t done, FAR void *arg);
int notes_start_read(FAR struct pnut_loop_s *loop, FAR struct notes_s *n,
                     FAR const char *name, FAR char *text, size_t size,
                     notes_done_t done, FAR void *arg);
int notes_start_save(FAR struct pnut_loop_s *loop, FAR struct notes_s *n,
                     FAR const char *name, FAR const char *text,
                     size_t len, notes_done_t done, FAR void *arg);
int notes_start_pin(FAR struct pnut_loop_s *loop, FAR struct notes_s *n,
                    FAR const char *name, bool pinned, notes_done_t done,
                    FAR void *arg);
int notes_start_delete(FAR struct pnut_loop_s *loop, FAR struct notes_s *n,
                       FAR const char *name, notes_done_t done,
                       FAR void *arg);

/****************************************************************************
 * Name: notes_find
 *
 * Description:
 *   A listed note's index, by its file's name, or -1.
 *
 ****************************************************************************/

int notes_find(FAR const struct notes_s *n, FAR const char *name);

/****************************************************************************
 * Name: notes_title
 *
 * Description:
 *   A note's title as its row shows it, from its text: its first line
 *   with text, # marks and spaces left out, cut to NOTES_LINE_MAX bytes on
 *   a character's edge; empty when it has none.
 *
 * Input Parameters:
 *   title - NOTES_LINE_MAX + 1 bytes.
 *
 ****************************************************************************/

void notes_title(FAR const char *text, size_t len, FAR char *title);

/****************************************************************************
 * Name: notes_base
 *
 * Description:
 *   The start of a note's file name, from its text: its first line with
 *   text, # marks and spaces left out, unsafe characters replaced, cut to
 *   max bytes on a character's edge; "Note" when nothing is left.
 *
 * Input Parameters:
 *   base - max + 1 bytes.
 *
 ****************************************************************************/

void notes_base(FAR const char *text, size_t len, FAR char *base,
                size_t max);

#endif /* __PNUT_OS_APPS_NOTES_NOTESTORE_H */

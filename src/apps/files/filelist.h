/****************************************************************************
 * pnut-os/src/apps/files/filelist.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_FILES_FILELIST_H
#define __PNUT_OS_APPS_FILES_FILELIST_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/loop.h>

#include "pnut/storage.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Files' listing (the canvas's F1-F4 and Files rules 01-04): a folder of
 * the SD card, folders first, then files by name, letters' case aside.
 * Its names are read whole and sorted, up to FILES_NAMES_MAX; a folder
 * shows the first FILES_ROWS.  Sizes and dates are read for the page
 * shown alone.  Names that begin with '.' are left out.
 *
 * Every call but the last ones touches the card, which can be slow (FAT
 * on SD), so the app runs them on a worker with files_start_*(), one at
 * a time (RFC 0037: the app answers within 200 ms).  Names are never
 * logged.
 */

#define FILES_VOLUME     "sd0"            /* The SD card, on the topic */
#define FILES_ROOT       "/media/sd0"     /* Where it is mounted */
#define FILES_NAMES_MAX  1000             /* Names read and sorted */
#define FILES_ROWS       200              /* Rows a folder shows */
#define FILES_POOL       32768            /* The names' bytes, NULs too */
#define FILES_PAGE_MAX   20               /* Details read at once */
#define FILES_NAME_MAX   64               /* A name (NAME_MAX, FAT's) */
#define FILES_ROW_NAME   48               /* A name as a row shows it */
#define FILES_PATH_MAX   256              /* A path, with its NUL */

/* What Files shows of the card, or of a folder */

#define FILES_READY      0                /* Its rows */
#define FILES_NOCARD     1                /* "No SD card" */
#define FILES_CANTREAD   2                /* "Can't read this card" */
#define FILES_EMPTY      3                /* "Empty folder" */
#define FILES_CANTOPEN   4                /* "Can't open this folder" */

/* A name's kind */

#define FILES_FILE       0
#define FILES_DIR        1

/* What a job does */

#define FILES_LIST       1
#define FILES_DETAILS    2

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct files_entry_s
{
  uint16_t name;                  /* Its offset in names */
  uint8_t kind;                   /* FILES_FILE, FILES_DIR */
};

/* A name's size and date, for the page read */

struct files_detail_s
{
  uint64_t size;                  /* Bytes; a folder's as its stat says */
  int64_t modified;               /* Seconds since 1970 */
  bool ok;                        /* Read: false when stat failed */
};

struct files_s;

/* Called on the loop when a job is done: ret is the blocking call's */

typedef CODE void (*files_done_t)(FAR struct files_s *f, int ret,
                                  FAR void *arg);

/* The folder listed: its names, sorted, and the page whose details are
 * read; a job's state.  Large: the app keeps it on the heap.
 */

struct files_s
{
  char path[FILES_PATH_MAX];      /* The folder */
  struct files_entry_s entries[FILES_NAMES_MAX];
  uint16_t count;                 /* Names read */
  bool more;                      /* The folder holds more */
  uint16_t used;                  /* Bytes of names used */
  char names[FILES_POOL];

  uint16_t first;                 /* The page: its first name */
  uint8_t npage;                  /* ... and how many */
  struct files_detail_s page[FILES_PAGE_MAX];

  /* The job running */

  bool busy;
  uint8_t op;
  int ret;
  char want[FILES_PATH_MAX];      /* List: the folder asked */
  uint16_t want_first;            /* Details: the page asked */
  uint8_t want_count;
  files_done_t done;
  FAR void *arg;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: files_list
 *
 * Description:
 *   Read a folder's names and sort them: folders first, then by name,
 *   letters' case aside.  The page read before is dropped.
 *
 * Returned Value:
 *   Zero (OK); none read is an empty folder.  A negated errno value
 *   otherwise: files_failed() says what to show.
 *
 ****************************************************************************/

int files_list(FAR struct files_s *f, FAR const char *path);

/****************************************************************************
 * Name: files_details
 *
 * Description:
 *   Read the size and the date of count names from first: a page.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL for a first past the names; a negated errno value
 *   when the card is gone (files_failed() says FILES_NOCARD), the page
 *   read as far as it could be.
 *
 ****************************************************************************/

int files_details(FAR struct files_s *f, uint16_t first, uint8_t count);

/****************************************************************************
 * Name: files_start_list, files_start_details
 *
 * Description:
 *   The calls above, on one of the loop's workers: done is called on the
 *   loop with what the call returned.  One job at a time: until done
 *   runs, the loop leaves the listing alone, but for its names during a
 *   details job, which writes the page alone: files_name(),
 *   files_row_name() and files_join() may be called meanwhile.  The loop
 *   needs a worker, with a stack of 6 KB as Data's has, for FAT.
 *
 * Returned Value:
 *   Zero (OK); -EBUSY while a job runs, or when the queue is full;
 *   -ENOSYS when the loop has no workers; -ENAMETOOLONG.
 *
 ****************************************************************************/

int files_start_list(FAR struct pnut_loop_s *loop, FAR struct files_s *f,
                     FAR const char *path, files_done_t done,
                     FAR void *arg);
int files_start_details(FAR struct pnut_loop_s *loop,
                        FAR struct files_s *f, uint16_t first,
                        uint8_t count, files_done_t done, FAR void *arg);

/* A name listed, its details when its page is read (else NULL), its row
 * text (FILES_ROW_NAME + 1 bytes, cut on a character's edge, a '?' for
 * a control or a byte that starts no UTF-8 character), and its path
 * (FILES_PATH_MAX bytes: zero, or -ENAMETOOLONG)
 */

FAR const char *files_name(FAR const struct files_s *f, uint16_t i);
FAR const struct files_detail_s *files_detail(FAR const struct files_s *f,
                                              uint16_t i);
void files_row_name(FAR const struct files_s *f, uint16_t i,
                    FAR char *out);
int files_join(FAR const struct files_s *f, uint16_t i, FAR char *out);

/****************************************************************************
 * Name: files_state, files_failed
 *
 * Description:
 *   What to show of a volume, by the storage topic: FILES_READY when
 *   mounted, FILES_NOCARD when not in (or not on the topic),
 *   FILES_CANTREAD when it is not FAT or failed.  What to show when a
 *   listing failed: FILES_NOCARD when the card is gone (a card pulled
 *   out stays mounted, and its calls fail); else FILES_CANTREAD for the
 *   card's root (root true), FILES_CANTOPEN for a folder in it, which is
 *   not the card's fault: without CONFIG_FAT_LFN_UTF8, FAT looks up no
 *   name with a letter outside ASCII (-EINVAL).
 *
 ****************************************************************************/

int files_state(FAR const pnut_storage_info_t *info, FAR const char *name);
int files_failed(int ret, bool root);

/****************************************************************************
 * Name: files_size_text
 *
 * Description:
 *   A size as a row shows it: 512 B, 2 kB, 1,4 GB (sep the language's
 *   separator); powers of 1000, one decimal under 10 unless it is 0.
 *
 ****************************************************************************/

void files_size_text(uint64_t bytes, char sep, FAR char *buf, size_t size);

#endif /* __PNUT_OS_APPS_FILES_FILELIST_H */

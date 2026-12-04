/****************************************************************************
 * pnut-os/src/apps/files/fileops.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_FILES_FILEOPS_H
#define __PNUT_OS_APPS_FILES_FILEOPS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/loop.h>

#include "filelist.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Files' changes to the card (the canvas's F3, Files rules 05-07): a
 * name renamed, a file or a folder with everything in it deleted.  Like
 * the listing they touch the card, so the app runs them on a worker with
 * files_start_*(), one at a time, the listing's jobs included.  A folder
 * is deleted name by name, without recursion (the worker's stack is
 * 6 KB): its path is extended and cut in place, in the job's state.
 * Names are never logged.
 */

/* What a job does, after the listing's */

#define FILES_RENAME     3
#define FILES_REMOVE     4
#define FILES_READ       5

/* A text file the Editor reads (files.md, choice 2B): its names' ends,
 * letters' case aside, and its bytes at most (the Editor's)
 */

#define FILES_TEXT_EXTS  ".txt", ".md", ".csv", ".log"
#define FILES_TEXT_MAX   32768

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct files_op_s;

/* Called on the loop when a job is done: ret is the blocking call's */

typedef CODE void (*files_op_done_t)(FAR struct files_op_s *o, int ret,
                                     FAR void *arg);

/* A change: what, on which path; for a delete, whether the owner asked
 * to stop (set on the loop, read by the worker) and the names deleted
 */

struct files_op_s
{
  uint8_t op;                     /* FILES_RENAME, FILES_REMOVE */
  bool busy;
  volatile bool cancel;           /* Remove: stop at the next name */
  char path[FILES_PATH_MAX];      /* Rename: from; remove: what */
  char to[FILES_PATH_MAX];        /* Rename: to */
  uint32_t removed;               /* Remove: names deleted */
  int ret;
  files_op_done_t done;
  FAR void *arg;
};

/* A text file read whole: its path, into the app's buffer (size bytes,
 * the NUL's included), its bytes once read
 */

struct files_text_s;

typedef CODE void (*files_text_done_t)(FAR struct files_text_s *t, int ret,
                                       FAR void *arg);

struct files_text_s
{
  bool busy;
  char path[FILES_PATH_MAX];
  FAR char *buf;
  size_t size;
  size_t len;
  int ret;
  files_text_done_t done;
  FAR void *arg;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: files_name_ok
 *
 * Description:
 *   Whether a name can be given to a file or a folder on the card: 1 to
 *   FILES_NAME_MAX bytes, none of / \ : * ? " < > | or a control, not
 *   "." or "..", not starting with a dot (the listing leaves those out)
 *   or a space, not ending with a dot or a space (FAT drops them).
 *
 ****************************************************************************/

bool files_name_ok(FAR const char *name);

/****************************************************************************
 * Name: files_rename
 *
 * Description:
 *   Rename a file or a folder in its folder.  A name another one already
 *   has is refused, as rename() would replace it (NuttX's removes it
 *   first); so is the name's own case changed, which FAT finds as the
 *   same file, as NuttX would remove it before renaming it.
 *
 * Input Parameters:
 *   from - Its path.
 *   name - Its new name.
 *   o    - The path it is renamed to is left in o->to.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL for a name files_name_ok() refuses; -EEXIST for a
 *   name taken; -ENAMETOOLONG; or another negated errno value.
 *
 ****************************************************************************/

int files_rename(FAR struct files_op_s *o, FAR const char *from,
                 FAR const char *name);

/****************************************************************************
 * Name: files_remove
 *
 * Description:
 *   Delete o->path: a file, or a folder and everything in it.  Stops at
 *   the next name once o->cancel is set: what is deleted stays deleted.
 *
 * Returned Value:
 *   Zero (OK); -ECANCELED when stopped; a negated errno value for a name
 *   that could not be deleted, those before it deleted.
 *
 ****************************************************************************/

int files_remove(FAR struct files_op_s *o);

/****************************************************************************
 * Name: files_is_text
 *
 * Description:
 *   Whether a file's name says it is text the Editor reads: it ends with
 *   one of FILES_TEXT_EXTS, letters' case aside, after a name.
 *
 ****************************************************************************/

bool files_is_text(FAR const char *name);

/****************************************************************************
 * Name: files_read_text
 *
 * Description:
 *   Read a file whole into buf, NUL-terminated: *len its bytes.
 *
 * Returned Value:
 *   Zero (OK); -EFBIG for a file of size bytes or more; -EISDIR for one
 *   that is no file; or another negated errno value.
 *
 ****************************************************************************/

int files_read_text(FAR const char *path, FAR char *buf, size_t size,
                    FAR size_t *len);

/****************************************************************************
 * Name: files_text_lines
 *
 * Description:
 *   A text's line ends made "\n" in place, as the Editor breaks lines:
 *   "\r\n" (a Windows computer's) and "\r" alone (an old Mac's) would
 *   each draw an empty line more.
 *
 * Returned Value:
 *   The text's bytes now, NUL-terminated.
 *
 ****************************************************************************/

size_t files_text_lines(FAR char *text, size_t len);

/****************************************************************************
 * Name: files_start_rename, files_start_remove
 *
 * Description:
 *   The calls above, on one of the loop's workers: done is called on the
 *   loop with what the call returned.  Until it runs, the loop leaves o
 *   alone but for o->cancel.
 *
 * Returned Value:
 *   Zero (OK); -EBUSY while a job runs, or when the queue is full;
 *   -ENOSYS when the loop has no workers; -ENAMETOOLONG.
 *
 ****************************************************************************/

int files_start_rename(FAR struct pnut_loop_s *loop,
                       FAR struct files_op_s *o, FAR const char *from,
                       FAR const char *name, files_op_done_t done,
                       FAR void *arg);
int files_start_remove(FAR struct pnut_loop_s *loop,
                       FAR struct files_op_s *o, FAR const char *path,
                       files_op_done_t done, FAR void *arg);

/****************************************************************************
 * Name: files_start_read_text
 *
 * Description:
 *   files_read_text(), on one of the loop's workers: done is called on
 *   the loop with what it returned, the bytes in t->len.  Until it runs,
 *   the loop leaves t and the buffer alone.
 *
 * Returned Value:
 *   Zero (OK); -EBUSY while it runs, or when the queue is full; -ENOSYS
 *   when the loop has no workers; -ENAMETOOLONG.
 *
 ****************************************************************************/

int files_start_read_text(FAR struct pnut_loop_s *loop,
                          FAR struct files_text_s *t, FAR const char *path,
                          FAR char *buf, size_t size,
                          files_text_done_t done, FAR void *arg);

#endif /* __PNUT_OS_APPS_FILES_FILEOPS_H */

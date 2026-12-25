/****************************************************************************
 * pnut-os/src/lib/include/pnut/file.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_LIB_PNUT_FILE_H
#define __PNUT_OS_LIB_PNUT_FILE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The file written beside the one it replaces: <path>.new */

#define PNUT_FILE_NEW  ".new"

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* A file replaced safely (RFC 0011): written whole beside the old one,
 * flushed, then renamed over it, so that a write cut short, by an error,
 * a full disk or the power, never leaves half a file, nor loses the last
 * good one.  For any program's own files, a native app's under its
 * data/ among them.  Each call blocks on the file system: on a worker
 * (pnut/worker.h), never on the loop.  Two writers of one path at once
 * share its <path>.new: a program writes a path from one job at a time.
 */

/****************************************************************************
 * Name: pnut_file_replace
 *
 * Description:
 *   Replace a file with data, whole: <path>.new written, flushed and
 *   renamed over path, the folders above it made (0700) as needed.  On
 *   failure path is as it was, and <path>.new is removed.
 *
 * Returned Value:
 *   Zero (OK), or a negated errno value: -ENAMETOOLONG for a path whose
 *   <path>.new is longer than PATH_MAX, or its name than NAME_MAX; the
 *   file system's (-ENOSPC, ...).
 *
 ****************************************************************************/

int pnut_file_replace(FAR const char *path, FAR const void *data,
                      size_t len);

/****************************************************************************
 * Name: pnut_file_open_new
 *
 * Description:
 *   pnut_file_replace() in steps, for a file written as it comes (the
 *   fetch helper's): open <path>.new afresh (0600), the folders above it
 *   made (0700).  Then pnut_file_write() what comes,
 *   pnut_file_close_new(), and rename(temp, path); on any failure,
 *   unlink(temp).
 *
 * Input Parameters:
 *   path - The file to replace.
 *   temp - Where to return <path>.new's name.
 *   size - temp's size.
 *
 * Returned Value:
 *   The file's descriptor, or a negated errno value: -ENAMETOOLONG for a
 *   temp too small, or a name longer than NAME_MAX with ".new".
 *
 ****************************************************************************/

int pnut_file_open_new(FAR const char *path, FAR char *temp, size_t size);

/****************************************************************************
 * Name: pnut_file_write
 *
 * Description:
 *   Write len bytes whole, through short writes and signals.
 *
 * Returned Value:
 *   Zero (OK), or a negated errno value.
 *
 ****************************************************************************/

int pnut_file_write(int fd, FAR const void *data, size_t len);

/****************************************************************************
 * Name: pnut_file_close_new
 *
 * Description:
 *   Flush a file pnut_file_open_new() opened, and close it, whatever
 *   happens.  A file system without fsync() (EINVAL, ENOSYS) has nothing
 *   to flush.
 *
 * Returned Value:
 *   Zero (OK), or a negated errno value: the file is not safely written,
 *   and is not to be renamed.
 *
 ****************************************************************************/

int pnut_file_close_new(int fd);

#endif /* __PNUT_OS_LIB_PNUT_FILE_H */

/****************************************************************************
 * pnut-os/src/apps/reminders/remlists.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_REMINDERS_REMLISTS_H
#define __PNUT_OS_APPS_REMINDERS_REMLISTS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdint.h>

#include <pnut/compiler.h>

#include "pnut/reminders.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Reminders' lists (reminders.md, Data): pnut.RemindersLists in one
 * small file, written whole and renamed.  Inbox first, always there, never
 * renamed nor removed; then up to 15 lists the owner makes, in the order
 * made, each name up to 32 bytes.  A list's id is never given again.
 *
 * A list removed takes its reminders with it: remove them first
 * (remstore_delete_list()), then the list, then save, so that a reset
 * between leaves an empty list, not reminders in none.
 */

#define REMLISTS_PATH   "/var/lib/apps/org.pnut.reminders/data/lists"
#define REMLISTS_MAX    16
#define REMLISTS_NAME   32            /* Bytes, without the NUL */
#define REMLISTS_INBOX  1             /* Inbox's id: its name is empty,
                                       * the app's in the owner's language */

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: remlists_init, remlists_load, remlists_save
 *
 * Description:
 *   Inbox alone; the lists read from the file at path (REMLISTS_PATH, or
 *   a test's), Inbox alone when there is none, Inbox put back first when
 *   it lacks it; the lists written to it whole.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL for a file that does not decode (the lists are
 *   Inbox alone); another negated errno when the flash fails.
 *
 ****************************************************************************/

void remlists_init(FAR pnut_reminders_lists_t *lists);
int remlists_load(FAR pnut_reminders_lists_t *lists, FAR const char *path);
int remlists_save(FAR const pnut_reminders_lists_t *lists,
                  FAR const char *path);

/****************************************************************************
 * Name: remlists_find
 *
 * Description:
 *   The list with an id, or NULL.
 *
 ****************************************************************************/

FAR pnut_reminders_list_t *remlists_find(FAR pnut_reminders_lists_t *lists,
                                         uint32_t id);

/****************************************************************************
 * Name: remlists_add, remlists_rename, remlists_remove
 *
 * Description:
 *   A list made, with its id in *id; renamed; removed.  A name is cut to
 *   REMLISTS_NAME bytes at a whole character, its spaces around trimmed.
 *   In memory: remlists_save() writes them.
 *
 * Returned Value:
 *   Zero (OK); -ENOSPC past REMLISTS_MAX lists; -EEXIST for a name
 *   another list has; -EINVAL for an empty one; -ENOENT for no list with
 *   that id; -EPERM for Inbox.
 *
 ****************************************************************************/

int remlists_add(FAR pnut_reminders_lists_t *lists, FAR const char *name,
                 FAR uint32_t *id);
int remlists_rename(FAR pnut_reminders_lists_t *lists, uint32_t id,
                    FAR const char *name);
int remlists_remove(FAR pnut_reminders_lists_t *lists, uint32_t id);

#endif /* __PNUT_OS_APPS_REMINDERS_REMLISTS_H */

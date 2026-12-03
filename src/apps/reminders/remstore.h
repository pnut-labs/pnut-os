/****************************************************************************
 * pnut-os/src/apps/reminders/remstore.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_REMINDERS_REMSTORE_H
#define __PNUT_OS_APPS_REMINDERS_REMSTORE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "pnut/reminders.pb.h"

#include "journal.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Reminders' reminders (reminders.md, Data): pnut.Reminder in the apps'
 * journal, done ones included until "Delete all done".  Every reminder is
 * in memory (400 of about 120 bytes).  A tick appends one record and
 * syncs it, on the caller's thread (0.07 to 0.24 s on littlefs); once
 * half the file is stale it is compacted after the change (s->compacted
 * says how that went: the change stands either way).
 */

#define REMSTORE_PATH   "/var/lib/apps/org.pnut.reminders/data/reminders"
#define REMSTORE_MAX    400           /* Past it, adding says it is full */

/* PRIORITY as the app sets it (iCalendar's: 0 none, 1 highest) */

#define REMSTORE_HIGH    1
#define REMSTORE_MEDIUM  5
#define REMSTORE_LOW     9

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct remstore_s
{
  struct journal_s j;
  int compacted;                  /* The last compaction's result */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: remstore_init, remstore_load, remstore_free
 *
 * Description:
 *   An empty store for the file at path (REMSTORE_PATH, or a test's); the
 *   file read into it (journal_load()); its memory given back.
 *
 ****************************************************************************/

int remstore_init(FAR struct remstore_s *s, FAR const char *path);
int remstore_load(FAR struct remstore_s *s);
void remstore_free(FAR struct remstore_s *s);

/****************************************************************************
 * Name: remstore_count, remstore_at, remstore_find
 *
 * Description:
 *   The reminders: how many, done ones included; the one at index, in the
 *   order made; the one with an id, or NULL.  The pointers hold until the
 *   next change.
 *
 ****************************************************************************/

uint32_t remstore_count(FAR const struct remstore_s *s);
FAR const pnut_reminder_t *remstore_at(FAR struct remstore_s *s,
                                       uint32_t index);
FAR const pnut_reminder_t *remstore_find(FAR struct remstore_s *s,
                                         uint64_t id);

/****************************************************************************
 * Name: remstore_check
 *
 * Description:
 *   Whether a reminder may be saved: in a list; its due date a date, a
 *   time only with one, before 24:00; a repeat only with a due date;
 *   PRIORITY 0 to 9.
 *
 * Returned Value:
 *   Zero (OK) or -EINVAL.
 *
 ****************************************************************************/

int remstore_check(FAR const pnut_reminder_t *r);

/****************************************************************************
 * Name: remstore_save, remstore_delete
 *
 * Description:
 *   A reminder saved, new when its id is 0 (it is given one, in r too),
 *   or else changed whole; one deleted.
 *
 * Returned Value:
 *   Zero (OK); -ENOSPC for a new one past REMSTORE_MAX; -ENOENT;
 *   -EINVAL (remstore_check()); another negated errno when the flash
 *   fails.
 *
 ****************************************************************************/

int remstore_save(FAR struct remstore_s *s, FAR pnut_reminder_t *r);
int remstore_delete(FAR struct remstore_s *s, uint64_t id);

/****************************************************************************
 * Name: remstore_next_due
 *
 * Description:
 *   A repeating reminder's next due date once done: the first its rule
 *   gives after its due date and after today, so that one done late does
 *   not come back overdue.  A month without the day, or a year without
 *   29 Feb, gives none (RFC 5545 3.3.10).
 *
 * Returned Value:
 *   The date, YYYYMMDD; 0 for a reminder that does not repeat.
 *
 ****************************************************************************/

uint32_t remstore_next_due(FAR const pnut_reminder_t *r, uint32_t today);

/****************************************************************************
 * Name: remstore_done, remstore_undone
 *
 * Description:
 *   A reminder marked done at now (seconds since 1970 UTC), today being
 *   the phone's date: a repeating one moves to its next due date instead
 *   (remstore_next_due()), not done; a snooze ends either way.  Or done
 *   undone.
 *
 * Returned Value:
 *   Zero (OK) when done or undone; 1 when it moved to its next due date;
 *   -EALREADY when it is so already; -ENOENT; another negated errno when
 *   the flash fails.
 *
 ****************************************************************************/

int remstore_done(FAR struct remstore_s *s, uint64_t id, int64_t now,
                  uint32_t today);
int remstore_undone(FAR struct remstore_s *s, uint64_t id);

/****************************************************************************
 * Name: remstore_count_done, remstore_delete_done, remstore_delete_list
 *
 * Description:
 *   Delete all done (R7): how many done reminders a list has, or every
 *   list (list 0); they deleted, the file written anew without them, in
 *   one write.  A list's reminders deleted, in one write, before the list
 *   itself goes (remlists_remove()).
 *
 * Returned Value:
 *   The count; zero (OK), also when there are none; -EPERM for Inbox's;
 *   another negated errno when the flash fails.
 *
 ****************************************************************************/

uint32_t remstore_count_done(FAR struct remstore_s *s, uint32_t list);
int remstore_delete_done(FAR struct remstore_s *s, uint32_t list);
int remstore_delete_list(FAR struct remstore_s *s, uint32_t list);

/****************************************************************************
 * Name: remstore_adopt
 *
 * Description:
 *   Reminders of a list the lists file lacks (a file that does not
 *   decode is Inbox alone) go to Inbox, in memory: written with their
 *   next change, or the next compaction.  The lists' next id is past
 *   their old list's, so that a list made before then does not take them
 *   back at the next start.
 *
 * Returned Value:
 *   How many moved.
 *
 ****************************************************************************/

uint32_t remstore_adopt(FAR struct remstore_s *s,
                        FAR pnut_reminders_lists_t *lists);

#endif /* __PNUT_OS_APPS_REMINDERS_REMSTORE_H */

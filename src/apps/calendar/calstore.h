/****************************************************************************
 * pnut-os/src/apps/calendar/calstore.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_CALENDAR_CALSTORE_H
#define __PNUT_OS_APPS_CALENDAR_CALSTORE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/tz.h>

#include "pnut/calendar.pb.h"

#include "journal.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Calendar's events (calendar.md, Data): pnut.CalendarEvent in a
 * journal, one calendar, "On this phone".  Every event is in memory (300
 * of about 260 bytes).  Each change appends to the file and syncs it, on
 * the caller's thread: 0.07 to 0.24 s on littlefs (measured 2026-10-30).
 * Once half the file is stale it is compacted after the change, which
 * takes longer; a compaction that fails leaves the change standing
 * (s->compacted says why), and the next change tries again.
 */

#define CALSTORE_PATH  "/var/lib/apps/org.pnut.calendar/data/events"
#define CALSTORE_MAX   300            /* Past it, Save says it is full */

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct calstore_s
{
  struct journal_s j;
  int compacted;                  /* The last compaction's result */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: calstore_init, calstore_load, calstore_free
 *
 * Description:
 *   An empty store for the file at path (CALSTORE_PATH, or a test's);
 *   the file read into it (journal_load()); its memory given back.
 *
 * Returned Value:
 *   As journal_init() and journal_load().
 *
 ****************************************************************************/

int calstore_init(FAR struct calstore_s *s, FAR const char *path);
int calstore_load(FAR struct calstore_s *s);
void calstore_free(FAR struct calstore_s *s);

/****************************************************************************
 * Name: calstore_count, calstore_at, calstore_find
 *
 * Description:
 *   The events: how many; the one at index (0 to count - 1), in the order
 *   they were made; the one with an id, or NULL.  The pointers hold until
 *   the next change.
 *
 ****************************************************************************/

uint32_t calstore_count(FAR const struct calstore_s *s);
FAR const pnut_calendar_event_t *calstore_at(FAR struct calstore_s *s,
                                             uint32_t index);
FAR const pnut_calendar_event_t *calstore_find(FAR struct calstore_s *s,
                                               uint64_t id);

/****************************************************************************
 * Name: calstore_check
 *
 * Description:
 *   Whether an event may be saved: an all-day one's dates are dates, its
 *   end after its start; a timed one's end not before its start; its
 *   repeat one of the simple ones; its end date and skipped dates dates;
 *   and it has an occurrence not skipped (calrepeat_any(), in the phone's
 *   zone when it has none of its own).
 *
 * Returned Value:
 *   Zero (OK) or -EINVAL.
 *
 ****************************************************************************/

int calstore_check(FAR const pnut_calendar_event_t *ev,
                   FAR const struct pnut_tz_s *phone);

/****************************************************************************
 * Name: calstore_save, calstore_delete
 *
 * Description:
 *   An event saved: new when its id is 0 (it is given one, in ev too), or
 *   else changed whole; an event deleted, all of it.  One that does not
 *   repeat is saved with no end date or skipped dates (cleared in ev
 *   too).
 *
 * Returned Value:
 *   Zero (OK); -ENOSPC for a new one past CALSTORE_MAX: the calendar is
 *   full; -ENOENT for no event with that id; -EINVAL (calstore_check()),
 *   nothing written; another negated errno when the flash fails.
 *
 ****************************************************************************/

int calstore_save(FAR struct calstore_s *s, FAR pnut_calendar_event_t *ev,
                  FAR const struct pnut_tz_s *phone);
int calstore_delete(FAR struct calstore_s *s, uint64_t id);

/****************************************************************************
 * Name: calstore_delete_one, calstore_delete_following
 *
 * Description:
 *   Delete, for the occurrence on date of the event with an id (C14):
 *   only this one, skipped, or the event deleted once none is left; this
 *   and following, the event ending before it, or deleted from its first.
 *   An event that does not repeat is deleted.
 *
 * Returned Value:
 *   Zero (OK); -ENOSPC when 8 are skipped already; -ENOENT; another
 *   negated errno when the flash fails.
 *
 ****************************************************************************/

int calstore_delete_one(FAR struct calstore_s *s, uint64_t id,
                        uint32_t date, FAR const struct pnut_tz_s *phone);
int calstore_delete_following(FAR struct calstore_s *s, uint64_t id,
                              uint32_t date,
                              FAR const struct pnut_tz_s *phone);

/****************************************************************************
 * Name: calstore_change_following, calstore_change_all
 *
 * Description:
 *   Save the form, edited for the occurrence on date of the event with an
 *   id (C14): this and following, the event split in one write
 *   (calrepeat_split()), edited's id the new event's, the old one deleted
 *   when none of it is left; all of them, the
 *   event changed (calrepeat_shift()), edited's id the event's.  From the
 *   event's first occurrence, or for one that does not repeat, this and
 *   following changes all of them.
 *
 * Returned Value:
 *   Zero (OK); -ENOSPC when the new event would be one past CALSTORE_MAX;
 *   -ENOENT; -EINVAL when the event changed, or the new one, would have
 *   no occurrence (calstore_check()), nothing written; another negated
 *   errno when the flash fails.
 *
 ****************************************************************************/

int calstore_change_following(FAR struct calstore_s *s, uint64_t id,
                              uint32_t date,
                              FAR pnut_calendar_event_t *edited,
                              FAR const struct pnut_tz_s *phone);
int calstore_change_all(FAR struct calstore_s *s, uint64_t id,
                        uint32_t date, FAR pnut_calendar_event_t *edited,
                        FAR const struct pnut_tz_s *phone);

#endif /* __PNUT_OS_APPS_CALENDAR_CALSTORE_H */

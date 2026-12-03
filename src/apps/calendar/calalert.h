/****************************************************************************
 * pnut-os/src/apps/calendar/calalert.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_CALENDAR_CALALERT_H
#define __PNUT_OS_APPS_CALENDAR_CALALERT_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/tz.h>

#include "pnut/alarms.pb.h"
#include "pnut/calendar.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Calendar's reminders (calendar.md, choice 1a): Time keeps an app's
 * alarms, 32 of them, and posts each as the app's notification.  Calendar
 * hands it the next 32 reminders each time it runs; those beyond wait for
 * its next run.  Slot i is the alarm of id i + 1.  The plan, which
 * occurrence each slot holds, is kept beside the events, so that the
 * notification of an alarm that went off (its action's data: the alarm's
 * id) opens its event: a slot that went off is used again last.
 *
 * Nothing here reads the clock or the zone: the caller gives them.
 */

#define CALALERT_SLOTS    32
#define CALALERT_PATH     "/var/lib/apps/org.pnut.calendar/data/alerts"

/* The horizon a reminder is looked for in: a yearly event's next, and its
 * reminder a day before
 */

#define CALALERT_HORIZON  (400 * 86400)

/* How long a reminder that went off keeps its slot, when others want it:
 * its notification, opened in that time, names the slot (calalert_find())
 */

#define CALALERT_KEPT     86400

/* A slot's flags */

#define CALALERT_USED     0x01    /* Holds a reminder */
#define CALALERT_SNOOZED  0x02    /* Snoozed: at is the owner's, from C9 */
#define CALALERT_ALL_DAY  0x04    /* Of an all-day occurrence */
#define CALALERT_PENDING  0x08    /* Time has it not as planned: set it */

/* What a sync does to a slot's alarm */

#define CALALERT_KEEP     0       /* Nothing: as Time has it */
#define CALALERT_SET      1       /* Set anew (or replaced) */
#define CALALERT_CANCEL   2       /* Removed */

/* The plan file: a head (magic, version, slots) and each slot, little-
 * endian
 */

#define CALALERT_MAGIC    0x50414c43  /* "CLAP" */
#define CALALERT_VERSION  1
#define CALALERT_RECORD   32
#define CALALERT_FILE     (8 + CALALERT_SLOTS * CALALERT_RECORD)

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A reminder: the occurrence it is for, and when it goes off */

struct calalert_s
{
  uint64_t event;
  uint32_t date;                  /* The occurrence's (calrepeat_occ_s) */
  uint8_t flags;
  int64_t at;                     /* When it goes off, seconds since 1970
                                   * UTC */
  int64_t start;                  /* The occurrence's start */
};

struct calalert_plan_s
{
  struct calalert_s slots[CALALERT_SLOTS];
  bool unsynced;                  /* Written as a sync began, which did
                                   * not end: Time may have any of them */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: calalert_next
 *
 * Description:
 *   The next reminders of n events (a store's) after now, earliest first:
 *   each occurrence's start and its event's reminder, those going off
 *   after now, up to max into out.  An all-day occurrence's start is its
 *   first day's 00:00 on the phone's clock (calrepeat.h).
 *
 * Returned Value:
 *   How many were put in out.
 *
 ****************************************************************************/

size_t calalert_next(FAR const pnut_calendar_event_t *events, uint32_t n,
                     FAR const struct pnut_tz_s *phone, int64_t now,
                     FAR struct calalert_s *out, size_t max);

/****************************************************************************
 * Name: calalert_want
 *
 * Description:
 *   What the slots should hold now: the old plan's snoozed reminders still
 *   to go off whose occurrence is still there, then the next reminders,
 *   CALALERT_SLOTS in all, earliest first, into out.
 *
 * Returned Value:
 *   How many were put in out.
 *
 ****************************************************************************/

size_t calalert_want(FAR const struct calalert_plan_s *old,
                     FAR const pnut_calendar_event_t *events, uint32_t n,
                     FAR const struct pnut_tz_s *phone, int64_t now,
                     FAR struct calalert_s *out);

/****************************************************************************
 * Name: calalert_assign
 *
 * Description:
 *   The new plan from the old and the reminders wanted, and what to do to
 *   each slot's alarm (ops, CALALERT_SLOTS of them).  A reminder the old
 *   plan holds stays in its slot, untouched.  A new one, the earliest
 *   first, takes a free slot, then one whose reminder is no longer wanted,
 *   then one that went off CALALERT_KEPT ago or more, the earliest first,
 *   then the slot of the one that goes off last, if later and not snoozed,
 *   which waits for a later plan; none left, it waits.  A slot that went
 *   off and is not taken keeps its reminder, for its notification; when
 *   the soonest reminder finds none of these, the one that went off
 *   earliest gives way to it all the same.
 *
 ****************************************************************************/

void calalert_assign(FAR const struct calalert_plan_s *old,
                     FAR const struct calalert_s *want, size_t nwant,
                     int64_t now, FAR struct calalert_plan_s *plan,
                     FAR uint8_t *ops);

/****************************************************************************
 * Name: calalert_snooze
 *
 * Description:
 *   A reminder snoozed until at (C9): its slot, a free one, the slot of
 *   the reminder that went off earliest, or else of the one that goes off
 *   last, after at, holds it again, snoozed and pending
 *   (calalert_touch()).
 *
 * Returned Value:
 *   Zero (OK); -ENOSPC when every slot holds a reminder going off before
 *   at.
 *
 ****************************************************************************/

int calalert_snooze(FAR struct calalert_plan_s *plan,
                    FAR const struct calalert_s *a, int64_t at,
                    int64_t now);

/****************************************************************************
 * Name: calalert_touch
 *
 * Description:
 *   The slots of an event's reminders (0: every event's) marked pending:
 *   the next sync sets their alarms again, as after its title changed.
 *
 ****************************************************************************/

void calalert_touch(FAR struct calalert_plan_s *plan, uint64_t event);

/****************************************************************************
 * Name: calalert_find
 *
 * Description:
 *   The reminder of a notification: the slot of its alarm's id, when it
 *   went off by now; else (no id, or its slot holds another since) the
 *   latest that went off.  NULL for none.
 *
 ****************************************************************************/

FAR const struct calalert_s *
calalert_find(FAR const struct calalert_plan_s *plan, uint32_t alarm,
              int64_t now);

/****************************************************************************
 * Name: calalert_alarm
 *
 * Description:
 *   The alarm Time keeps for slot's reminder, titled: a notify alarm on
 *   the reminders channel, at its instant; an all-day one's, not snoozed,
 *   at its wall time on its day in the phone's zone, so that it follows a
 *   change of the zone.
 *
 ****************************************************************************/

void calalert_alarm(FAR const struct calalert_s *a, uint32_t slot,
                    FAR const char *title,
                    FAR const struct pnut_tz_s *phone,
                    FAR pnut_alarm_t *out);

/****************************************************************************
 * Name: calalert_load, calalert_save
 *
 * Description:
 *   The plan read from path, or written whole (journal_save()).  No file,
 *   or one that is not a plan, is an empty plan.  One read back unsynced
 *   (plan->unsynced) says Time may hold other alarms than its slots: the
 *   app removes them all and sets its slots again.
 *
 * Returned Value:
 *   Zero (OK); -ENOENT for no file or one not a plan (the plan empty);
 *   another negated errno.
 *
 ****************************************************************************/

int calalert_load(FAR const char *path, FAR struct calalert_plan_s *plan);
int calalert_save(FAR const char *path,
                  FAR const struct calalert_plan_s *plan);

#endif /* __PNUT_OS_APPS_CALENDAR_CALALERT_H */

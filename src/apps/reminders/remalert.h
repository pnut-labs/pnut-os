/****************************************************************************
 * pnut-os/src/apps/reminders/remalert.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_REMINDERS_REMALERT_H
#define __PNUT_OS_APPS_REMINDERS_REMALERT_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/tz.h>

#include "pnut/alarms.pb.h"
#include "pnut/reminders.pb.h"

#include "remstore.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Due alerts (reminders.md, Due alerts; choice 1a, Time's alarms): the
 * app hands Time an alarm for each of its nearest due reminders, up to an
 * app's 32, at every change and every start.  Each is a notify alarm, its
 * id the reminder's (a reminder's id never comes again), its label the
 * title, on the "due" channel: at a wall time on the due date in the
 * phone's zone, so that it follows a change of the zone, 09:00 for one
 * with no time; at an instant once snoozed.  Only those still to come:
 * Time refuses one more than 15 minutes past, and one that went off is
 * gone from it.
 */

#define REMALERT_SLOTS    32
#define REMALERT_NO_TIME  (9 * 60)        /* A day's reminder alerts at */
#define REMALERT_CHANNEL  "due"

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: remalert_at
 *
 * Description:
 *   A wall time on a date, minutes past midnight, in the zone, as seconds
 *   since 1970 UTC.
 *
 ****************************************************************************/

int64_t remalert_at(FAR const struct pnut_tz_s *tz, uint32_t date,
                    uint32_t minute);

/****************************************************************************
 * Name: remalert_fires
 *
 * Description:
 *   When a reminder's alert goes off, seconds since 1970 UTC, in the zone:
 *   its snooze while snoozed after now, else its due date at its time (or
 *   09:00).  0 for one done, or with no due date.
 *
 ****************************************************************************/

int64_t remalert_fires(FAR const pnut_reminder_t *r,
                       FAR const struct pnut_tz_s *tz, int64_t now);

/****************************************************************************
 * Name: remalert_alarm
 *
 * Description:
 *   A reminder's alarm, as the app sets it (remalert_fires()'s rules).
 *
 ****************************************************************************/

void remalert_alarm(FAR const pnut_reminder_t *r, int64_t now,
                    FAR pnut_alarm_t *out);

/****************************************************************************
 * Name: remalert_plan
 *
 * Description:
 *   The alarms the reminders want now: those that go off after now,
 *   earliest first (by id when at the same time), up to max.
 *
 * Returned Value:
 *   How many.
 *
 ****************************************************************************/

size_t remalert_plan(FAR struct remstore_s *s,
                     FAR const struct pnut_tz_s *tz, int64_t now,
                     FAR pnut_alarm_t *out, size_t max);

/****************************************************************************
 * Name: remalert_same
 *
 * Description:
 *   Whether the alarm Time holds is the one wanted: its id, label,
 *   channel, kind and when, and on.  Time's own fields aside.
 *
 ****************************************************************************/

bool remalert_same(FAR const pnut_alarm_t *held,
                   FAR const pnut_alarm_t *want);

#endif /* __PNUT_OS_APPS_REMINDERS_REMALERT_H */

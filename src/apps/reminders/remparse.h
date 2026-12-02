/****************************************************************************
 * pnut-os/src/apps/reminders/remparse.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_REMINDERS_REMPARSE_H
#define __PNUT_OS_APPS_REMINDERS_REMPARSE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "pnut/reminders.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Quick add (reminders.md, R5, choice 2a): one line, read in English
 * words, numbers and dates, the rest its title.  The app shows what was
 * read before adding.  Whole words only, any case:
 *
 * - today, tomorrow; next week (its Monday); a weekday, full or short
 *   (mon, tue, tues, wed, thu, thur, thurs, fri; not sat and sun, which
 *   are words), maybe after "next": the next one after today;
 * - a date: 23.9, 23.9., 23.09.2027, 23/9 (9/23 where the month comes
 *   first), 2027-09-23, 23 Sep, 23rd September, Sep 23, Sep 23, 2027.  One
 *   without a year is the next to come, today included.  A number such as
 *   2.5 followed by a unit (kg, l, m, %, ...) is no date;
 * - a time: 18:00, 6:30, 6pm, 6 pm, 6:30pm, 6.30pm, 12am (midnight), 12pm
 *   (noon).  A time with no date is today's, or tomorrow's once past;
 * - at, on or by before a date or a time go with it;
 * - "!", alone (one or more): high priority.
 *
 * The first date and the first time are read; another stays in the
 * title.  A date or time that is none (31.2, 25:00) stays in it too.
 */

#define REMPARSE_DATE      0x01   /* What was read */
#define REMPARSE_TIME      0x02
#define REMPARSE_PRIORITY  0x04

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The phone's clock as the line is read */

struct remparse_now_s
{
  uint32_t today;                 /* YYYYMMDD */
  uint16_t minute;                /* Minutes past midnight */
  bool month_first;               /* 9/23: the region writes the month
                                   * first */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: remparse
 *
 * Description:
 *   Read a quick add line into r: its title (the words not read, cut to
 *   64 bytes at a whole character), due date and time, and priority
 *   (REMSTORE_HIGH for "!", or 0); r's other fields are left as they are.
 *
 * Returned Value:
 *   What was read, REMPARSE_*; -ENODATA when no title is left (the rest
 *   read all the same): nothing to add.
 *
 ****************************************************************************/

int remparse(FAR const char *line, FAR const struct remparse_now_s *now,
             FAR pnut_reminder_t *r);

#endif /* __PNUT_OS_APPS_REMINDERS_REMPARSE_H */

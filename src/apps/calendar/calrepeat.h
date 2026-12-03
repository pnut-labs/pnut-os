/****************************************************************************
 * pnut-os/src/apps/calendar/calrepeat.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_CALENDAR_CALREPEAT_H
#define __PNUT_OS_APPS_CALENDAR_CALREPEAT_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/tz.h>

#include "pnut/calendar.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Calendar's occurrences (calendar.md, choice 3b: simple repeats).  They
 * are never stored: worked out for the instants asked, in the event's
 * zone, from its rule (RFC 5545's RRULE, its FREQ, UNTIL and EXDATE).
 *
 * - A timed event repeats at its wall time in its zone: a weekly 09:00 in
 *   Europe/Warsaw stays 09:00 there across summer time.  An event with no
 *   zone, or one the zone table lacks, takes the phone's.
 * - An all-day event has no zone: its days are the phone's, wherever it
 *   is.
 * - An occurrence on a date the rule makes invalid is not one (RFC 5545
 *   3.3.10): monthly on the 31st skips the months without it, yearly on
 *   29 Feb the years that are not leap.
 * - An occurrence is known by its date: the date it starts on in the
 *   event's zone (an all-day one's first day).  UNTIL and the skipped
 *   dates (EXDATE) name such dates, never the day shown in the phone's
 *   zone.  An event that does not repeat has no RRULE: its one
 *   occurrence, whatever end date or skipped dates are left in it.
 *
 * Nothing here reads the clock or the files: the caller gives the phone's
 * zone, parsed (pnut_tz_parse() of Time's rule), and the instants.
 */

/* Steps an occurrence walk takes at most: a window of ten years of a
 * daily event
 */

#define CALREPEAT_STEPS  4000

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct calrepeat_occ_s
{
  uint64_t id;                    /* The event's */
  uint32_t date;                  /* Which one: the date it starts on in
                                   * the event's zone, YYYYMMDD */
  bool all_day;
  int64_t start;                  /* Seconds since 1970 UTC: an all-day
                                   * one's from its first day's 00:00 on
                                   * the phone's clock */
  int64_t end;                    /* Exclusive */
};

/* Given each occurrence in turn: false stops the walk */

typedef CODE bool (*calrepeat_each_t)(FAR const struct calrepeat_occ_s *occ,
                                      FAR void *arg);

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: calrepeat_zone
 *
 * Description:
 *   The zone a timed event repeats in: its own, parsed, or the phone's
 *   when it has none or the zone table lacks it.
 *
 * Returned Value:
 *   true for its own zone; false for the phone's.
 *
 ****************************************************************************/

bool calrepeat_zone(FAR const pnut_calendar_event_t *ev,
                    FAR const struct pnut_tz_s *phone,
                    FAR struct pnut_tz_s *tz);

/****************************************************************************
 * Name: calrepeat_first, calrepeat_any
 *
 * Description:
 *   The date of an event's first occurrence (skipped or not), or 0 for an
 *   event that has none (all day with dates that are none); whether it
 *   has an occurrence not skipped.
 *
 ****************************************************************************/

uint32_t calrepeat_first(FAR const pnut_calendar_event_t *ev,
                         FAR const struct pnut_tz_s *phone);
bool calrepeat_any(FAR const pnut_calendar_event_t *ev,
                   FAR const struct pnut_tz_s *phone);

/****************************************************************************
 * Name: calrepeat_on
 *
 * Description:
 *   The occurrence of an event that starts on date, in its zone: false
 *   when there is none, or it is skipped.
 *
 ****************************************************************************/

bool calrepeat_on(FAR const pnut_calendar_event_t *ev,
                  FAR const struct pnut_tz_s *phone, uint32_t date,
                  FAR struct calrepeat_occ_s *occ);

/****************************************************************************
 * Name: calrepeat_each
 *
 * Description:
 *   An event's occurrences that overlap the instants from to to (to
 *   exclusive; a moment-long one at from overlaps), in order, each given
 *   to each() until it returns false.  A window of up to CALREPEAT_STEPS
 *   occurrences of a daily event.
 *
 ****************************************************************************/

void calrepeat_each(FAR const pnut_calendar_event_t *ev,
                    FAR const struct pnut_tz_s *phone, int64_t from,
                    int64_t to, calrepeat_each_t each, FAR void *arg);

/****************************************************************************
 * Name: calrepeat_window, calrepeat_day
 *
 * Description:
 *   The occurrences of n events (a store's, calstore_at(s, 0) and
 *   calstore_count(s)) that overlap the instants from to to, or a day of
 *   the phone's: all-day ones first, by their first day, then timed ones
 *   by their start, then end; up to max of them into out, the first in
 *   that order.
 *
 * Returned Value:
 *   How many there are, which may be more than max.
 *
 ****************************************************************************/

size_t calrepeat_window(FAR const pnut_calendar_event_t *events, uint32_t n,
                        FAR const struct pnut_tz_s *phone, int64_t from,
                        int64_t to, FAR struct calrepeat_occ_s *out,
                        size_t max);
size_t calrepeat_day(FAR const pnut_calendar_event_t *events, uint32_t n,
                     FAR const struct pnut_tz_s *phone, uint32_t date,
                     FAR struct calrepeat_occ_s *out, size_t max);

/****************************************************************************
 * Name: calrepeat_skip
 *
 * Description:
 *   Delete only this one (C14): the occurrence on date skipped, an EXDATE.
 *
 * Returned Value:
 *   Zero (OK); -EALREADY when it is skipped already; -ENOSPC when 8 are
 *   (the event's limit); -EINVAL for an event that does not repeat.
 *
 ****************************************************************************/

int calrepeat_skip(FAR pnut_calendar_event_t *ev, uint32_t date);

/****************************************************************************
 * Name: calrepeat_end_before
 *
 * Description:
 *   Delete this and following (C14): the event ends the day before date,
 *   its UNTIL, and the skipped dates from date on go.
 *
 * Returned Value:
 *   Zero (OK); -ENOENT when none would be left (date on or before its
 *   first): the whole event goes instead; -EINVAL for an event that does
 *   not repeat.
 *
 ****************************************************************************/

int calrepeat_end_before(FAR pnut_calendar_event_t *ev,
                         FAR const struct pnut_tz_s *phone, uint32_t date);

/****************************************************************************
 * Name: calrepeat_split
 *
 * Description:
 *   Change this and following (C14): the event ends the day before the
 *   occurrence on date, and tail, a new event (id 0), is edited, the form
 *   as saved for that occurrence.  Its end date, as the form left it,
 *   moves as the occurrence did; the skipped dates from date on move to
 *   tail when it repeats as the event did from that date.  A tail that
 *   does not repeat has neither.
 *
 * Returned Value:
 *   Zero (OK); -ENOENT when date is on or before the event's first: all
 *   of them change instead; -EINVAL for an event that does not repeat.
 *
 ****************************************************************************/

int calrepeat_split(FAR pnut_calendar_event_t *ev,
                    FAR const pnut_calendar_event_t *edited, uint32_t date,
                    FAR const struct pnut_tz_s *phone,
                    FAR pnut_calendar_event_t *tail);

/****************************************************************************
 * Name: calrepeat_shift
 *
 * Description:
 *   Change all of them (C14): out is edited, the form as saved for the
 *   occurrence on date, with the event's id, its start moved back to the
 *   series' first day by as many days as the occurrence is after it: a
 *   new time, or a move by some days, applies to every occurrence.  Its
 *   end date, as the form left it, moves with it; its skipped dates too
 *   while the repeat stays, and go when it changes.  An event that does
 *   not repeat is edited as it is; one that no longer does, with no end
 *   date or skipped dates.
 *
 ****************************************************************************/

void calrepeat_shift(FAR const pnut_calendar_event_t *ev,
                     FAR const pnut_calendar_event_t *edited,
                     uint32_t date, FAR const struct pnut_tz_s *phone,
                     FAR pnut_calendar_event_t *out);

#endif /* __PNUT_OS_APPS_CALENDAR_CALREPEAT_H */

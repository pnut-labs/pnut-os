/****************************************************************************
 * pnut-os/src/apps/calendar/calrepeat.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>
#include <time.h>

#include "dates.h"

#include "calrepeat.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CALREPEAT_DAY   86400
#define CALREPEAT_NONE  INT32_MAX       /* No such day */

#define CALREPEAT_SKIPS \
  (sizeof(((FAR pnut_calendar_event_t *)0)->skipped) / sizeof(uint32_t))

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* An event's rule, worked out once for a walk */

struct calrepeat_rule_s
{
  FAR const pnut_calendar_event_t *ev;
  FAR const struct pnut_tz_s *phone;
  struct pnut_tz_s tz;            /* A timed one's zone */
  int32_t first;                  /* DTSTART's day, in its zone */
  int32_t until;                  /* The last day one starts on */
  int64_t len;                    /* Timed: seconds; all day: days */
  int32_t tod;                    /* Timed: seconds into its day */
  int month;                      /* DTSTART's month and day */
  int mday;
  int wday;
};

/* A window's occurrences, kept in order */

struct calrepeat_win_s
{
  FAR struct calrepeat_occ_s *out;
  size_t max;
  size_t kept;
  size_t total;
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The day an instant falls on in a zone */

static int32_t calrepeat_local(FAR const struct pnut_tz_s *tz, int64_t t,
                               FAR int32_t *tod)
{
  struct tm tm;

  pnut_tz_local(tz, (time_t)t, &tm, NULL);
  if (tod != NULL)
    {
      *tod = tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec;
    }

  return dates_days(dates_make(tm.tm_year + 1900, tm.tm_mon + 1,
                               tm.tm_mday));
}

/* The instant of a wall time on a day in a zone */

static int64_t calrepeat_utc(FAR const struct pnut_tz_s *tz, int32_t day,
                             int32_t tod)
{
  uint32_t date = dates_date(day);
  struct tm tm;

  memset(&tm, 0, sizeof(tm));
  tm.tm_year = DATES_YEAR(date) - 1900;
  tm.tm_mon  = DATES_MONTH(date) - 1;
  tm.tm_mday = DATES_DAY(date);
  tm.tm_hour = tod / 3600;
  tm.tm_min  = tod / 60 % 60;
  tm.tm_sec  = tod % 60;
  return (int64_t)pnut_tz_utc(tz, &tm);
}

/****************************************************************************
 * Name: calrepeat_rule
 *
 * Description:
 *   An event's rule worked out; false for one whose dates are none.
 *
 ****************************************************************************/

static bool calrepeat_rule(FAR struct calrepeat_rule_s *r,
                           FAR const pnut_calendar_event_t *ev,
                           FAR const struct pnut_tz_s *phone)
{
  uint32_t date;

  r->ev    = ev;
  r->phone = phone;
  if (ev->repeat < PNUT_CALENDAR_EVENT_REPEAT_NEVER ||
      ev->repeat > PNUT_CALENDAR_EVENT_REPEAT_YEARLY)
    {
      return false;
    }

  if (ev->all_day)
    {
      if (!dates_valid(ev->start_date) || !dates_valid(ev->end_date))
        {
          return false;
        }

      r->first = dates_days(ev->start_date);
      r->len   = dates_days(ev->end_date) - r->first;
      if (r->len < 1)
        {
          r->len = 1;
        }

      r->tod = 0;
    }
  else
    {
      calrepeat_zone(ev, phone, &r->tz);
      r->first = calrepeat_local(&r->tz, ev->start, &r->tod);
      r->len   = ev->end > ev->start ? ev->end - ev->start : 0;
    }

  date     = dates_date(r->first);
  r->month = DATES_MONTH(date);
  r->mday  = DATES_DAY(date);
  r->wday  = dates_wday(r->first);
  r->until = CALREPEAT_NONE;
  if (ev->repeat != PNUT_CALENDAR_EVENT_REPEAT_NEVER &&
      dates_valid(ev->until))
    {
      r->until = dates_days(ev->until);
    }

  return true;
}

/* The first day on or after day that the rule makes one, skipped or not,
 * UNTIL aside: CALREPEAT_NONE for none
 */

static int32_t calrepeat_rule_next(FAR const struct calrepeat_rule_s *r,
                                   int32_t day)
{
  uint32_t date;
  int year;
  int month;
  int i;
  int w;

  switch (r->ev->repeat)
    {
      case PNUT_CALENDAR_EVENT_REPEAT_DAILY:
        return day;

      case PNUT_CALENDAR_EVENT_REPEAT_WEEKDAYS:
        w = dates_wday(day);
        return day + (w == 6 ? 2 : w == 0 ? 1 : 0);

      case PNUT_CALENDAR_EVENT_REPEAT_WEEKLY:
        return day + (r->wday - dates_wday(day) + 7) % 7;

      case PNUT_CALENDAR_EVENT_REPEAT_MONTHLY:
        date  = dates_date(day);
        year  = DATES_YEAR(date);
        month = DATES_MONTH(date);
        if (DATES_DAY(date) > r->mday)
          {
            month++;
          }

        for (i = 0; i < 24; i++, month++)
          {
            if (month > 12)
              {
                month = 1;
                year++;
              }

            if (dates_make(year, month, r->mday) != 0)
              {
                return dates_days(dates_make(year, month, r->mday));
              }
          }

        return CALREPEAT_NONE;

      case PNUT_CALENDAR_EVENT_REPEAT_YEARLY:
        date = dates_date(day);
        year = DATES_YEAR(date);
        if (DATES_MONTH(date) * 100 + DATES_DAY(date) >
            r->month * 100 + r->mday)
          {
            year++;
          }

        for (i = 0; i < 9; i++, year++)
          {
            if (dates_make(year, r->month, r->mday) != 0)
              {
                return dates_days(dates_make(year, r->month, r->mday));
              }
          }

        return CALREPEAT_NONE;

      default:
        return day == r->first ? day : CALREPEAT_NONE;
    }
}

/* Likewise, from its first day on, up to its UNTIL */

static int32_t calrepeat_next(FAR const struct calrepeat_rule_s *r,
                              int32_t day)
{
  if (day < r->first)
    {
      day = r->first;
    }

  if (day > r->until)
    {
      return CALREPEAT_NONE;
    }

  day = calrepeat_rule_next(r, day);
  return day <= r->until ? day : CALREPEAT_NONE;
}

/* Whether the occurrence on date is skipped: never the one of an event
 * that does not repeat, whose end date and skipped dates mean nothing
 */

static bool calrepeat_skipped(FAR const pnut_calendar_event_t *ev,
                              uint32_t date)
{
  pb_size_t i;

  if (ev->repeat == PNUT_CALENDAR_EVENT_REPEAT_NEVER)
    {
      return false;
    }

  for (i = 0; i < ev->skipped_count && i < CALREPEAT_SKIPS; i++)
    {
      if (ev->skipped[i] == date)
        {
          return true;
        }
    }

  return false;
}

/* The occurrence the rule makes on day */

static void calrepeat_make(FAR const struct calrepeat_rule_s *r,
                           int32_t day, FAR struct calrepeat_occ_s *occ)
{
  occ->id      = r->ev->id;
  occ->date    = dates_date(day);
  occ->all_day = r->ev->all_day;
  if (r->ev->all_day)
    {
      occ->start = calrepeat_utc(r->phone, day, 0);
      occ->end   = calrepeat_utc(r->phone, day + (int32_t)r->len, 0);
    }
  else
    {
      occ->start = calrepeat_utc(&r->tz, day, r->tod);
      occ->end   = occ->start + r->len;
    }
}

static void calrepeat_walk(FAR const struct calrepeat_rule_s *r,
                           int64_t from, int64_t to,
                           calrepeat_each_t each, FAR void *arg)
{
  struct calrepeat_occ_s occ;
  int32_t back;
  int32_t day;
  int steps;

  /* From as many days before from as one lasts, to catch those that
   * started before it and still run
   */

  if (r->ev->all_day)
    {
      back = (int32_t)r->len;
      day  = calrepeat_local(r->phone, from, NULL);
    }
  else
    {
      back = (int32_t)((r->len + CALREPEAT_DAY - 1) / CALREPEAT_DAY) + 1;
      day  = calrepeat_local(&r->tz, from, NULL);
    }

  day = calrepeat_next(r, day - back);
  for (steps = 0; day != CALREPEAT_NONE && steps < CALREPEAT_STEPS;
       steps++)
    {
      calrepeat_make(r, day, &occ);
      if (occ.start >= to)
        {
          break;
        }

      if (!calrepeat_skipped(r->ev, occ.date) &&
          (occ.end > from || occ.start >= from) && !each(&occ, arg))
        {
          break;
        }

      if (r->ev->repeat == PNUT_CALENDAR_EVENT_REPEAT_NEVER)
        {
          break;
        }

      day = calrepeat_next(r, day + 1);
    }
}

/* Whether a comes before b in a day's list */

static bool calrepeat_before(FAR const struct calrepeat_occ_s *a,
                             FAR const struct calrepeat_occ_s *b)
{
  if (a->all_day != b->all_day)
    {
      return a->all_day;
    }

  if (a->start != b->start)
    {
      return a->start < b->start;
    }

  if (a->end != b->end)
    {
      return a->end < b->end;
    }

  return a->id < b->id;
}

static bool calrepeat_keep(FAR const struct calrepeat_occ_s *occ,
                           FAR void *arg)
{
  FAR struct calrepeat_win_s *w = arg;
  size_t i;

  w->total++;
  if (w->max == 0)
    {
      return true;
    }

  if (w->kept == w->max)
    {
      if (!calrepeat_before(occ, &w->out[w->max - 1]))
        {
          return true;
        }

      w->kept--;                  /* The last one goes */
    }

  for (i = w->kept; i > 0 && calrepeat_before(occ, &w->out[i - 1]); i--)
    {
      w->out[i] = w->out[i - 1];
    }

  w->out[i] = *occ;
  w->kept++;
  return true;
}

static void calrepeat_drop_from(FAR pnut_calendar_event_t *ev,
                                uint32_t date)
{
  pb_size_t i;
  pb_size_t n = 0;

  for (i = 0; i < ev->skipped_count && i < CALREPEAT_SKIPS; i++)
    {
      if (ev->skipped[i] < date)
        {
          ev->skipped[n++] = ev->skipped[i];
        }
    }

  ev->skipped_count = n;
}

/* An event's DTSTART day, in its zone: its first, skipped or not */

static int32_t calrepeat_start(FAR const pnut_calendar_event_t *ev,
                               FAR const struct pnut_tz_s *phone)
{
  struct calrepeat_rule_s r;

  return calrepeat_rule(&r, ev, phone) ? r.first : CALREPEAT_NONE;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

bool calrepeat_zone(FAR const pnut_calendar_event_t *ev,
                    FAR const struct pnut_tz_s *phone,
                    FAR struct pnut_tz_s *tz)
{
  FAR const char *rule;

  rule = ev->zone[0] != '\0' ? pnut_tz_find(ev->zone) : NULL;
  if (rule != NULL && pnut_tz_parse(rule, tz) == 0)
    {
      return true;
    }

  *tz = *phone;
  return false;
}

uint32_t calrepeat_first(FAR const pnut_calendar_event_t *ev,
                         FAR const struct pnut_tz_s *phone)
{
  struct calrepeat_rule_s r;
  int32_t day;

  if (!calrepeat_rule(&r, ev, phone))
    {
      return 0;
    }

  day = calrepeat_next(&r, r.first);
  return day != CALREPEAT_NONE ? dates_date(day) : 0;
}

bool calrepeat_any(FAR const pnut_calendar_event_t *ev,
                   FAR const struct pnut_tz_s *phone)
{
  struct calrepeat_rule_s r;
  int32_t day;
  int i;

  if (!calrepeat_rule(&r, ev, phone))
    {
      return false;
    }

  day = calrepeat_next(&r, r.first);
  for (i = 0; day != CALREPEAT_NONE && i <= (int)CALREPEAT_SKIPS; i++)
    {
      if (!calrepeat_skipped(ev, dates_date(day)))
        {
          return true;
        }

      if (ev->repeat == PNUT_CALENDAR_EVENT_REPEAT_NEVER)
        {
          break;
        }

      day = calrepeat_next(&r, day + 1);
    }

  return false;
}

bool calrepeat_on(FAR const pnut_calendar_event_t *ev,
                  FAR const struct pnut_tz_s *phone, uint32_t date,
                  FAR struct calrepeat_occ_s *occ)
{
  struct calrepeat_rule_s r;
  int32_t day;

  if (!dates_valid(date) || !calrepeat_rule(&r, ev, phone))
    {
      return false;
    }

  day = dates_days(date);
  if (calrepeat_next(&r, day) != day || calrepeat_skipped(ev, date))
    {
      return false;
    }

  calrepeat_make(&r, day, occ);
  return true;
}

void calrepeat_each(FAR const pnut_calendar_event_t *ev,
                    FAR const struct pnut_tz_s *phone, int64_t from,
                    int64_t to, calrepeat_each_t each, FAR void *arg)
{
  struct calrepeat_rule_s r;

  if (calrepeat_rule(&r, ev, phone))
    {
      calrepeat_walk(&r, from, to, each, arg);
    }
}

size_t calrepeat_window(FAR const pnut_calendar_event_t *events, uint32_t n,
                        FAR const struct pnut_tz_s *phone, int64_t from,
                        int64_t to, FAR struct calrepeat_occ_s *out,
                        size_t max)
{
  struct calrepeat_win_s w;
  uint32_t i;

  memset(&w, 0, sizeof(w));
  w.out = out;
  w.max = max;
  for (i = 0; i < n; i++)
    {
      calrepeat_each(&events[i], phone, from, to, calrepeat_keep, &w);
    }

  return w.total;
}

size_t calrepeat_day(FAR const pnut_calendar_event_t *events, uint32_t n,
                     FAR const struct pnut_tz_s *phone, uint32_t date,
                     FAR struct calrepeat_occ_s *out, size_t max)
{
  int32_t day;

  if (!dates_valid(date))
    {
      return 0;
    }

  day = dates_days(date);
  return calrepeat_window(events, n, phone, calrepeat_utc(phone, day, 0),
                          calrepeat_utc(phone, day + 1, 0), out, max);
}

int calrepeat_skip(FAR pnut_calendar_event_t *ev, uint32_t date)
{
  pb_size_t i;

  if (ev->repeat == PNUT_CALENDAR_EVENT_REPEAT_NEVER || !dates_valid(date))
    {
      return -EINVAL;
    }

  if (calrepeat_skipped(ev, date))
    {
      return -EALREADY;
    }

  if (ev->skipped_count >= CALREPEAT_SKIPS)
    {
      return -ENOSPC;
    }

  /* In order */

  for (i = ev->skipped_count; i > 0 && ev->skipped[i - 1] > date; i--)
    {
      ev->skipped[i] = ev->skipped[i - 1];
    }

  ev->skipped[i] = date;
  ev->skipped_count++;
  return OK;
}

int calrepeat_end_before(FAR pnut_calendar_event_t *ev,
                         FAR const struct pnut_tz_s *phone, uint32_t date)
{
  uint32_t first;

  if (ev->repeat == PNUT_CALENDAR_EVENT_REPEAT_NEVER || !dates_valid(date))
    {
      return -EINVAL;
    }

  first = calrepeat_first(ev, phone);
  if (first == 0 || date <= first)
    {
      return -ENOENT;
    }

  ev->until = dates_add(date, -1);
  calrepeat_drop_from(ev, date);
  return OK;
}

int calrepeat_split(FAR pnut_calendar_event_t *ev,
                    FAR const pnut_calendar_event_t *edited, uint32_t date,
                    FAR const struct pnut_tz_s *phone,
                    FAR pnut_calendar_event_t *tail)
{
  pnut_calendar_event_t old = *ev;
  int32_t start;
  pb_size_t i;
  int ret;

  ret = calrepeat_end_before(ev, phone, date);
  if (ret < 0)
    {
      return ret;
    }

  *tail = *edited;
  tail->id = 0;
  tail->skipped_count = 0;
  if (tail->repeat == PNUT_CALENDAR_EVENT_REPEAT_NEVER)
    {
      tail->until = 0;
      return OK;
    }

  /* The end date, as the form left it, moves as the occurrence did */

  start = calrepeat_start(tail, phone);
  if (start != CALREPEAT_NONE && edited->until == old.until &&
      dates_valid(old.until))
    {
      tail->until = dates_add(old.until, start - dates_days(date));
    }

  /* The skipped dates after it stay skipped, while it repeats as it did
   * from the same day
   */

  if (tail->repeat == old.repeat && start == dates_days(date))
    {
      for (i = 0; i < old.skipped_count && i < CALREPEAT_SKIPS; i++)
        {
          if (old.skipped[i] >= date)
            {
              tail->skipped[tail->skipped_count++] = old.skipped[i];
            }
        }
    }

  return OK;
}

void calrepeat_shift(FAR const pnut_calendar_event_t *ev,
                     FAR const pnut_calendar_event_t *edited,
                     uint32_t date, FAR const struct pnut_tz_s *phone,
                     FAR pnut_calendar_event_t *out)
{
  struct calrepeat_rule_s r;
  struct pnut_tz_s tz;
  int32_t delta;
  int32_t first;
  int32_t days;
  int32_t tod;
  int64_t len;
  uint32_t moved;
  pb_size_t i;
  pb_size_t n = 0;

  *out = *edited;
  out->id = ev->id;
  if (edited->repeat == PNUT_CALENDAR_EVENT_REPEAT_NEVER)
    {
      out->until         = 0;
      out->skipped_count = 0;
      return;
    }

  if (ev->repeat == PNUT_CALENDAR_EVENT_REPEAT_NEVER ||
      !dates_valid(date) || !calrepeat_rule(&r, edited, phone))
    {
      return;
    }

  first = calrepeat_start(ev, phone);
  if (first == CALREPEAT_NONE)
    {
      return;
    }

  /* As many days from the series' first as the occurrence moved */

  delta = r.first - dates_days(date);
  if (edited->all_day)
    {
      days             = dates_days(edited->end_date) - r.first;
      out->start_date  = dates_date(first + delta);
      out->end_date    = dates_date(first + delta + days);
    }
  else
    {
      len = edited->end - edited->start;
      calrepeat_zone(edited, phone, &tz);
      calrepeat_local(&tz, edited->start, &tod);
      out->start = calrepeat_utc(&tz, first + delta, tod);
      out->end   = out->start + len;
    }

  /* The end date, as the form left it, moves too; the skipped dates
   * while the repeat stays, or else go: they were the old rule's
   */

  if (edited->until == ev->until && dates_valid(ev->until))
    {
      out->until = dates_add(ev->until, delta);
    }

  if (edited->repeat != ev->repeat)
    {
      out->skipped_count = 0;
      return;
    }

  for (i = 0; i < ev->skipped_count && i < CALREPEAT_SKIPS; i++)
    {
      moved = dates_add(ev->skipped[i], delta);
      if (moved != 0)
        {
          out->skipped[n++] = moved;
        }
    }

  out->skipped_count = n;
}

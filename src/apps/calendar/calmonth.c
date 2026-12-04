/****************************************************************************
 * pnut-os/src/apps/calendar/calmonth.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Calendar's Month view (calendar.md, Cal 7; the canvas's Cal-Month, C3)
 * on the Month template (U-M): the grid and its moves are the system
 * UI's, the marks and the focused day's events the app's.  Under a day, a
 * dot for each timed event of that day alone, and a bar for an all-day
 * event or one of several days: one bar across the days it covers, those
 * of several such events on a day merged into one.  Under the grid, the
 * day focused and its events, as many as the template takes, the others
 * counted.  Each move of the grid's focus is answered with an Update for
 * that day; the day chosen opens the Day view (calapp.c).  The
 * occurrences are worked out for the month shown, never stored (calrepeat
 * walks each event once over the month).  An event's title and place are
 * never logged.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include <time.h>

#include <pnut/log.h>

#include "calapp.h"
#include "dates.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A day's events a Month takes (ui.proto's UiMonth) */

#define CALMONTH_EVENTS  4

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The marks of a month as the walk finds them: each day's dots, whether a
 * bar is under it, going on from the day before or to the day after
 */

struct calmonth_marks_s
{
  FAR const struct pnut_tz_s *tz;
  uint32_t first;                 /* The month's first day, YYYYMMDD */
  uint32_t last;                  /* ... and its last */
  uint8_t dots[31];
  bool bar[31];
  bool left[31];
  bool right[31];
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The instant a day starts on the phone's clock */

static int64_t calmonth_midnight(FAR const struct pnut_tz_s *tz,
                                 uint32_t date)
{
  struct tm tm;

  memset(&tm, 0, sizeof(tm));
  tm.tm_year = DATES_YEAR(date) - 1900;
  tm.tm_mon  = DATES_MONTH(date) - 1;
  tm.tm_mday = DATES_DAY(date);
  return (int64_t)pnut_tz_utc(tz, &tm);
}

/* The minutes since midnight of an instant on the phone's clock */

static uint32_t calmonth_minutes(FAR const struct pnut_tz_s *tz,
                                 int64_t at)
{
  struct tm tm;

  pnut_tz_local(tz, (time_t)at, &tm, NULL);
  return (uint32_t)(tm.tm_hour * 60 + tm.tm_min);
}

/* An occurrence's first and last day on the phone's clock */

static void calmonth_span(FAR const struct pnut_tz_s *tz,
                          FAR const struct calrepeat_occ_s *occ,
                          FAR uint32_t *first, FAR uint32_t *last)
{
  *first = calapp_local_date(tz, occ->start);
  *last  = occ->end > occ->start ? calapp_local_date(tz, occ->end - 1) :
           *first;
}

/* An occurrence over the month: a dot under its day, or a bar under each
 * of its days in the month
 */

static bool calmonth_mark(FAR const struct calrepeat_occ_s *occ,
                          FAR void *arg)
{
  FAR struct calmonth_marks_s *m = arg;
  uint32_t first;
  uint32_t last;
  uint32_t day;
  int i;

  calmonth_span(m->tz, occ, &first, &last);
  if (!occ->all_day && first == last)
    {
      if (first >= m->first && first <= m->last)
        {
          i = DATES_DAY(first) - 1;
          if (m->dots[i] < UINT8_MAX)
            {
              m->dots[i]++;
            }
        }

      return true;
    }

  for (day = first < m->first ? m->first : first;
       day <= last && day <= m->last; day = dates_add(day, 1))
    {
      i = DATES_DAY(day) - 1;
      m->bar[i]   = true;
      m->left[i]  = m->left[i] || day > first;
      m->right[i] = m->right[i] || day < last;
    }

  return true;
}

/* A day's bar: alone, or where it is in a bar across days */

static int calmonth_bar(FAR const struct calmonth_marks_s *m, int i)
{
  if (!m->bar[i])
    {
      return PNUT_UI_MONTH_DAY_BAR_NONE;
    }

  if (m->left[i])
    {
      return m->right[i] ? PNUT_UI_MONTH_DAY_BAR_MIDDLE :
                           PNUT_UI_MONTH_DAY_BAR_LAST;
    }

  return m->right[i] ? PNUT_UI_MONTH_DAY_BAR_FIRST :
                       PNUT_UI_MONTH_DAY_BAR_ONE;
}

/* The marks of the month of day: every event walked over it once */

static void calmonth_marks(FAR struct calapp_s *d, uint32_t day,
                           FAR pnut_ui_month_t *out)
{
  struct calmonth_marks_s marks;
  FAR struct calmonth_marks_s *m = &marks;
  FAR pnut_ui_month_day_t *md;
  int year = DATES_YEAR(day);
  int month = DATES_MONTH(day);
  int days = dates_mdays(year, month);
  uint32_t i;
  int64_t from;
  int64_t to;

  memset(m, 0, sizeof(*m));
  m->tz    = &d->tz;
  m->first = dates_make(year, month, 1);
  m->last  = dates_make(year, month, days);
  from = calmonth_midnight(&d->tz, m->first);
  to   = calmonth_midnight(&d->tz, dates_add(m->last, 1));
  for (i = 0; i < calstore_count(&d->store); i++)
    {
      calrepeat_each(calstore_at(&d->store, i), &d->tz, from, to,
                     calmonth_mark, m);
    }

  for (i = 0; i < days; i++)
    {
      if (m->dots[i] == 0 && !m->bar[i])
        {
          continue;
        }

      md = &out->days[out->days_count++];
      md->day  = i + 1;
      md->dots = m->dots[i];
      md->bar  = calmonth_bar(m, i);
    }
}

/* One of the day's events as the Month's rows show it: all day, or its
 * start and end that day (the day before's start as 00:00, an end the
 * day after none); "2 / 3" for the second of its three days
 */

static void calmonth_event(FAR struct calapp_s *d, uint16_t i,
                           uint32_t day, FAR pnut_ui_month_event_t *e)
{
  FAR const struct calrepeat_occ_s *occ = &d->occs[i];
  FAR const pnut_calendar_event_t *ev = calstore_find(&d->store, occ->id);
  int64_t start = calmonth_midnight(&d->tz, day);
  int64_t end = calmonth_midnight(&d->tz, dates_add(day, 1));
  uint32_t first;
  uint32_t last;
  int32_t count;
  int32_t nth;

  memset(e, 0, sizeof(*e));
  e->id = i + 1;
  if (ev != NULL)
    {
      calapp_cut(calapp_title(ev), e->title, sizeof(e->title));
      calapp_cut(ev->place, e->detail, sizeof(e->detail));
    }

  e->all_day = occ->all_day || (occ->start <= start && occ->end >= end);
  if (!e->all_day)
    {
      e->start = occ->start >= start ?
                 calmonth_minutes(&d->tz, occ->start) : 0;
      if (occ->end > occ->start && occ->end < end)
        {
          e->has_end = true;
          e->end     = calmonth_minutes(&d->tz, occ->end);
        }
    }

  calmonth_span(&d->tz, occ, &first, &last);
  nth   = dates_days(day) - dates_days(first) + 1;
  count = dates_days(last) - dates_days(first) + 1;
  if (count > 1 && count < 1000 && nth >= 1 && nth <= count)
    {
      snprintf(e->value, sizeof(e->value), "%u / %u", (unsigned int)nth,
               (unsigned int)count);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void calapp_month_of(FAR struct calapp_s *d, uint32_t day,
                     FAR pnut_ui_month_t *m)
{
  size_t n;
  uint16_t i;

  memset(m, 0, sizeof(*m));
  m->has_focus   = true;
  m->focus.year  = DATES_YEAR(day);
  m->focus.month = DATES_MONTH(day);
  m->focus.day   = DATES_DAY(day);
  d->nocc        = 0;
  if (!d->loaded)
    {
      return;
    }

  calmonth_marks(d, day, m);

  n = calrepeat_day(calstore_at(&d->store, 0), calstore_count(&d->store),
                    &d->tz, day, d->occs, CALAPP_DAY_MAX);
  d->nocc = n < CALAPP_DAY_MAX ? (uint16_t)n : CALAPP_DAY_MAX;
  for (i = 0; i < d->nocc && m->events_count < CALMONTH_EVENTS; i++)
    {
      calmonth_event(d, i, day, &m->events[m->events_count++]);
    }

  m->more = (uint32_t)(n - m->events_count);
}

void calapp_build_month(FAR struct calapp_s *d)
{
  static const uint8_t ids[3] =
  {
    CALAPP_OPT_TODAY, CALAPP_OPT_GOTO, CALAPP_OPT_NEW
  };

  static FAR const char * const letters[3] =
  {
    "t", "g", "n"
  };

  FAR pnut_ui_show_request_t *in = &d->show;
  FAR const char *labels[3];
  int i;

  memset(in, 0, sizeof(*in));
  in->screen = CALAPP_MONTH;
  calapp_date(d->day, in->title, sizeof(in->title));  /* Not drawn */
  strlcpy(in->middle, _("Day"), sizeof(in->middle));

  labels[0] = _("Today");
  labels[1] = _("Go to date");
  labels[2] = _("New event");
  in->options_count = 3;
  for (i = 0; i < 3; i++)
    {
      in->options[i].id = ids[i];
      strlcpy(in->options[i].label, labels[i],
              sizeof(in->options[i].label));
      strlcpy(in->options[i].letter, letters[i],
              sizeof(in->options[i].letter));
    }

  calapp_views(in, CALAPP_MONTH);
  in->which_content = PNUT_UI_SHOW_REQUEST_MONTH_TAG;
  calapp_month_of(d, d->day, &in->content.month);
  d->screen = CALAPP_MONTH;
}

void calapp_show_month(FAR struct calapp_s *d, uint32_t day)
{
  d->asking = 0;
  if (!dates_valid(day))
    {
      day = calapp_local_date(&d->tz, calapp_now(d));
    }

  d->view = CALAPP_MONTH;
  if (!d->loaded)
    {
      d->view = CALAPP_DAY;       /* Its screen says it couldn't read */
      calapp_show_day(d, day, 0);
      return;
    }

  d->day   = day;
  d->focus = 0;
  calapp_build_month(d);
  calapp_send(d);
  calapp_place(d);
}

/* The grid's focus moved: that day's marks and events, its place */

void calapp_month_focused(FAR struct calapp_s *d, uint32_t day)
{
  FAR pnut_ui_update_request_t *up = &d->update;

  d->day   = day;
  d->focus = 0;
  memset(up, 0, sizeof(*up));
  up->screen = CALAPP_MONTH;
  up->which_change = PNUT_UI_UPDATE_REQUEST_MONTH_TAG;
  calapp_month_of(d, day, &up->change.month);
  calapp_send_update(d);
  calapp_place(d);
}

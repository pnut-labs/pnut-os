/****************************************************************************
 * pnut-os/tests/unit/test_calrepeat.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Calendar's occurrences (calendar.md, choice 3b): the simple repeats in
 * the event's zone, across summer time and from another zone; weekdays;
 * the 31st and 29 Feb skipped where there is none; the end date and
 * skipped dates; all-day events on the phone's days; events that run
 * past midnight; a day's order; the "which ones" of C14; and a repeat
 * changed, or dropped, for all of them or this and following.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include <cmocka.h>

#include "calrepeat.h"
#include "dates.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define R_OCCS  64

#define R_NEVER     PNUT_CALENDAR_EVENT_REPEAT_NEVER
#define R_DAILY     PNUT_CALENDAR_EVENT_REPEAT_DAILY
#define R_WEEKDAYS  PNUT_CALENDAR_EVENT_REPEAT_WEEKDAYS
#define R_WEEKLY    PNUT_CALENDAR_EVENT_REPEAT_WEEKLY
#define R_MONTHLY   PNUT_CALENDAR_EVENT_REPEAT_MONTHLY
#define R_YEARLY    PNUT_CALENDAR_EVENT_REPEAT_YEARLY

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct pnut_tz_s g_warsaw;
static struct pnut_tz_s g_newyork;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void r_zone(FAR const char *name, FAR struct pnut_tz_s *tz)
{
  FAR const char *rule = pnut_tz_find(name);

  assert_non_null(rule);
  assert_int_equal(pnut_tz_parse(rule, tz), 0);
}

static int r_setup(void **state)
{
  r_zone("Europe/Warsaw", &g_warsaw);
  r_zone("America/New_York", &g_newyork);
  return 0;
}

/* An instant in UTC */

static int64_t r_z(uint32_t date, int hour, int min)
{
  return (int64_t)dates_days(date) * 86400 + hour * 3600 + min * 60;
}

/* A wall time in a zone */

static int64_t r_at(FAR const struct pnut_tz_s *tz, uint32_t date, int hour,
                    int min)
{
  struct tm tm;

  memset(&tm, 0, sizeof(tm));
  tm.tm_year = DATES_YEAR(date) - 1900;
  tm.tm_mon  = DATES_MONTH(date) - 1;
  tm.tm_mday = DATES_DAY(date);
  tm.tm_hour = hour;
  tm.tm_min  = min;
  return pnut_tz_utc(tz, &tm);
}

static void r_timed(FAR pnut_calendar_event_t *ev, FAR const char *zone,
                    FAR const struct pnut_tz_s *tz, uint32_t date,
                    int hour, int min, int minutes, int repeat)
{
  memset(ev, 0, sizeof(*ev));
  ev->id = 1;
  strlcpy(ev->title, "Standup", sizeof(ev->title));
  strlcpy(ev->zone, zone, sizeof(ev->zone));
  ev->start  = r_at(tz, date, hour, min);
  ev->end    = ev->start + minutes * 60;
  ev->repeat = repeat;
}

static void r_allday(FAR pnut_calendar_event_t *ev, uint32_t first,
                     uint32_t after, int repeat)
{
  memset(ev, 0, sizeof(*ev));
  ev->id = 2;
  strlcpy(ev->title, "Holiday", sizeof(ev->title));
  ev->all_day    = true;
  ev->start_date = first;
  ev->end_date   = after;
  ev->repeat     = repeat;
}

struct r_list_s
{
  struct calrepeat_occ_s occ[R_OCCS];
  int n;
};

static bool r_add(FAR const struct calrepeat_occ_s *occ, FAR void *arg)
{
  FAR struct r_list_s *l = arg;

  assert_true(l->n < R_OCCS);
  l->occ[l->n++] = *occ;
  return true;
}

static int r_walk(FAR const pnut_calendar_event_t *ev,
                  FAR const struct pnut_tz_s *phone, int64_t from,
                  int64_t to, FAR struct r_list_s *l)
{
  memset(l, 0, sizeof(*l));
  calrepeat_each(ev, phone, from, to, r_add, l);
  return l->n;
}

/****************************************************************************
 * Name: test_calrepeat_summer
 *
 * Description:
 *   A daily 09:00 in Warsaw stays 09:00 there as summer time starts:
 *   08:00 UTC, then 07:00.
 *
 ****************************************************************************/

static void test_calrepeat_summer(void **state)
{
  pnut_calendar_event_t ev;
  struct r_list_s l;

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260325, 9, 0, 60, R_DAILY);
  assert_int_equal(ev.start, r_z(20260325, 8, 0));

  assert_int_equal(r_walk(&ev, &g_warsaw, r_z(20260327, 0, 0),
                          r_z(20260401, 0, 0), &l), 5);
  assert_int_equal(l.occ[0].date, 20260327);
  assert_int_equal(l.occ[0].start, r_z(20260327, 8, 0));
  assert_int_equal(l.occ[1].start, r_z(20260328, 8, 0));
  assert_int_equal(l.occ[2].date, 20260329);
  assert_int_equal(l.occ[2].start, r_z(20260329, 7, 0));
  assert_int_equal(l.occ[2].end, r_z(20260329, 8, 0));
  assert_int_equal(l.occ[4].date, 20260331);
  assert_int_equal(l.occ[4].start, r_z(20260331, 7, 0));
  assert_int_equal(l.occ[4].id, 1);
  assert_false(l.occ[4].all_day);

  /* None before it started */

  assert_int_equal(r_walk(&ev, &g_warsaw, r_z(20260301, 0, 0),
                          r_z(20260325, 8, 0), &l), 0);
}

/****************************************************************************
 * Name: test_calrepeat_zones
 *
 * Description:
 *   A weekly 09:00 in New York, seen from Warsaw: it follows New York's
 *   summer time, which starts three weeks before Warsaw's; each is known
 *   by its New York date.  An event with no zone, or an unknown one,
 *   takes the phone's.
 *
 ****************************************************************************/

static void test_calrepeat_zones(void **state)
{
  pnut_calendar_event_t ev;
  struct pnut_tz_s tz;
  struct r_list_s l;

  r_timed(&ev, "America/New_York", &g_newyork, 20260302, 9, 0, 60,
          R_WEEKLY);
  assert_int_equal(ev.start, r_z(20260302, 14, 0));
  assert_true(calrepeat_zone(&ev, &g_warsaw, &tz));
  assert_int_equal(tz.std_off, -5 * 3600);

  assert_int_equal(r_walk(&ev, &g_warsaw, r_z(20260301, 0, 0),
                          r_z(20260406, 0, 0), &l), 5);
  assert_int_equal(l.occ[0].start, r_z(20260302, 14, 0));
  assert_int_equal(l.occ[1].date, 20260309);
  assert_int_equal(l.occ[1].start, r_z(20260309, 13, 0));
  assert_int_equal(l.occ[4].date, 20260330);
  assert_int_equal(l.occ[4].start, r_z(20260330, 13, 0));

  /* Late on a Monday in New York is Tuesday in Warsaw: its date is New
   * York's
   */

  r_timed(&ev, "America/New_York", &g_newyork, 20260921, 22, 0, 30,
          R_WEEKLY);
  assert_int_equal(calrepeat_day(&ev, 1, &g_warsaw, 20260922, l.occ,
                                 R_OCCS), 1);
  assert_int_equal(l.occ[0].date, 20260921);
  assert_int_equal(calrepeat_day(&ev, 1, &g_warsaw, 20260921, l.occ,
                                 R_OCCS), 0);

  /* No zone, or one the table lacks: the phone's */

  r_timed(&ev, "", &g_newyork, 20260921, 9, 0, 30, R_DAILY);
  assert_false(calrepeat_zone(&ev, &g_newyork, &tz));
  assert_int_equal(r_walk(&ev, &g_newyork, r_z(20260923, 0, 0),
                          r_z(20260924, 0, 0), &l), 1);
  assert_int_equal(l.occ[0].start, r_z(20260923, 13, 0));
  strlcpy(ev.zone, "Mars/Olympus", sizeof(ev.zone));
  assert_false(calrepeat_zone(&ev, &g_newyork, &tz));
  assert_int_equal(r_walk(&ev, &g_newyork, r_z(20260923, 0, 0),
                          r_z(20260924, 0, 0), &l), 1);
  assert_int_equal(l.occ[0].start, r_z(20260923, 13, 0));
}

/****************************************************************************
 * Name: test_calrepeat_rules
 *
 * Description:
 *   Weekdays only Monday to Friday, and one starting on a Saturday first
 *   on the Monday; monthly on the 31st only in months that have it;
 *   yearly on 29 Feb only in leap years; weekly from 2000 still on its
 *   weekday in 2026.
 *
 ****************************************************************************/

static void test_calrepeat_rules(void **state)
{
  static const uint32_t months[] =
  {
    20260131, 20260331, 20260531, 20260731, 20260831, 20261031, 20261231
  };

  pnut_calendar_event_t ev;
  struct r_list_s l;
  int i;

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260918, 8, 0, 15,
          R_WEEKDAYS);
  assert_int_equal(r_walk(&ev, &g_warsaw, r_z(20260918, 0, 0),
                          r_z(20260926, 0, 0), &l), 6);
  assert_int_equal(l.occ[0].date, 20260918);
  assert_int_equal(l.occ[1].date, 20260921);
  assert_int_equal(l.occ[5].date, 20260925);

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260919, 8, 0, 15,
          R_WEEKDAYS);
  assert_int_equal(calrepeat_first(&ev, &g_warsaw), 20260921);

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260131, 10, 0, 60,
          R_MONTHLY);
  assert_int_equal(r_walk(&ev, &g_warsaw, r_z(20260101, 0, 0),
                          r_z(20270101, 0, 0), &l), 7);
  for (i = 0; i < 7; i++)
    {
      assert_int_equal(l.occ[i].date, months[i]);
    }

  r_allday(&ev, 20240229, 20240301, R_YEARLY);
  assert_int_equal(r_walk(&ev, &g_warsaw, r_z(20240101, 0, 0),
                          r_z(20330101, 0, 0), &l), 3);
  assert_int_equal(l.occ[0].date, 20240229);
  assert_int_equal(l.occ[1].date, 20280229);
  assert_int_equal(l.occ[2].date, 20320229);
  assert_true(l.occ[1].all_day);

  r_allday(&ev, 20000104, 20000105, R_WEEKLY);
  assert_int_equal(calrepeat_day(&ev, 1, &g_warsaw, 20260922, l.occ,
                                 R_OCCS), 1);
  assert_int_equal(l.occ[0].date, 20260922);
  assert_int_equal(calrepeat_day(&ev, 1, &g_warsaw, 20260923, l.occ,
                                 R_OCCS), 0);

  /* Never: the one */

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260922, 9, 0, 60, R_NEVER);
  assert_int_equal(r_walk(&ev, &g_warsaw, r_z(20260101, 0, 0),
                          r_z(20270101, 0, 0), &l), 1);
  assert_int_equal(l.occ[0].date, 20260922);
}

/****************************************************************************
 * Name: test_calrepeat_until
 *
 * Description:
 *   The end date is the last an occurrence starts on, itself included; a
 *   skipped date is no occurrence.
 *
 ****************************************************************************/

static void test_calrepeat_until(void **state)
{
  pnut_calendar_event_t ev;
  struct calrepeat_occ_s occ;
  struct r_list_s l;

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260901, 18, 0, 90,
          R_WEEKLY);
  ev.until          = 20260922;
  ev.skipped[0]     = 20260915;
  ev.skipped_count  = 1;

  assert_int_equal(r_walk(&ev, &g_warsaw, r_z(20260801, 0, 0),
                          r_z(20261101, 0, 0), &l), 3);
  assert_int_equal(l.occ[0].date, 20260901);
  assert_int_equal(l.occ[1].date, 20260908);
  assert_int_equal(l.occ[2].date, 20260922);

  /* An end date that is no occurrence's: the last before it */

  ev.until = 20260924;
  assert_int_equal(r_walk(&ev, &g_warsaw, r_z(20260801, 0, 0),
                          r_z(20261101, 0, 0), &l), 3);
  assert_int_equal(l.occ[2].date, 20260922);
  ev.until = 20260922;

  assert_true(calrepeat_on(&ev, &g_warsaw, 20260922, &occ));
  assert_int_equal(occ.start, r_at(&g_warsaw, 20260922, 18, 0));
  assert_int_equal(occ.end, occ.start + 90 * 60);
  assert_false(calrepeat_on(&ev, &g_warsaw, 20260915, &occ));
  assert_false(calrepeat_on(&ev, &g_warsaw, 20260923, &occ));
  assert_false(calrepeat_on(&ev, &g_warsaw, 20260929, &occ));
  assert_false(calrepeat_on(&ev, &g_warsaw, 20260825, &occ));
  assert_true(calrepeat_any(&ev, &g_warsaw));

  ev.until         = 20260908;
  ev.skipped[1]    = 20260908;
  ev.skipped[0]    = 20260901;
  ev.skipped_count = 2;
  assert_false(calrepeat_any(&ev, &g_warsaw));
}

/****************************************************************************
 * Name: test_calrepeat_days
 *
 * Description:
 *   All-day events are dates on the phone's clock, wherever it is, and
 *   show on each of their days; a timed event that runs past midnight
 *   shows on the next day too; a moment-long one shows at its start.
 *
 ****************************************************************************/

static void test_calrepeat_days(void **state)
{
  pnut_calendar_event_t ev;
  struct r_list_s l;

  r_allday(&ev, 20260922, 20260925, R_NEVER);
  assert_int_equal(calrepeat_day(&ev, 1, &g_newyork, 20260921, l.occ,
                                 R_OCCS), 0);
  assert_int_equal(calrepeat_day(&ev, 1, &g_newyork, 20260924, l.occ,
                                 R_OCCS), 1);
  assert_int_equal(l.occ[0].date, 20260922);
  assert_int_equal(l.occ[0].start, r_z(20260922, 4, 0));
  assert_int_equal(l.occ[0].end, r_z(20260925, 4, 0));
  assert_int_equal(calrepeat_day(&ev, 1, &g_newyork, 20260925, l.occ,
                                 R_OCCS), 0);
  assert_int_equal(calrepeat_day(&ev, 1, &g_warsaw, 20260922, l.occ,
                                 R_OCCS), 1);
  assert_int_equal(l.occ[0].start, r_z(20260921, 22, 0));

  /* 22:00 to 02:00 every day: the night before's and the evening's */

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260920, 22, 0, 240, R_DAILY);
  assert_int_equal(calrepeat_day(&ev, 1, &g_warsaw, 20260923, l.occ,
                                 R_OCCS), 2);
  assert_int_equal(l.occ[0].date, 20260922);
  assert_int_equal(l.occ[1].date, 20260923);

  /* A moment */

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260923, 10, 0, 0, R_NEVER);
  assert_int_equal(r_walk(&ev, &g_warsaw, ev.start, ev.start + 3600, &l),
                   1);
  assert_int_equal(r_walk(&ev, &g_warsaw, ev.start - 3600, ev.start, &l),
                   0);
}

/****************************************************************************
 * Name: test_calrepeat_order
 *
 * Description:
 *   A day's occurrences: all-day ones first, then timed ones by their
 *   start; the count of all of them, even past max.
 *
 ****************************************************************************/

static void test_calrepeat_order(void **state)
{
  pnut_calendar_event_t ev[4];
  struct calrepeat_occ_s occ[4];

  r_timed(&ev[0], "Europe/Warsaw", &g_warsaw, 20260922, 14, 0, 60,
          R_NEVER);
  ev[0].id = 1;
  r_timed(&ev[1], "Europe/Warsaw", &g_warsaw, 20260915, 9, 0, 30,
          R_WEEKLY);
  ev[1].id = 2;
  r_allday(&ev[2], 20260922, 20260923, R_NEVER);
  ev[2].id = 3;
  r_timed(&ev[3], "Europe/Warsaw", &g_warsaw, 20260923, 9, 0, 30,
          R_NEVER);
  ev[3].id = 4;

  assert_int_equal(calrepeat_day(ev, 4, &g_warsaw, 20260922, occ, 4), 3);
  assert_int_equal(occ[0].id, 3);
  assert_int_equal(occ[1].id, 2);
  assert_int_equal(occ[2].id, 1);

  assert_int_equal(calrepeat_day(ev, 4, &g_warsaw, 20260922, occ, 2), 3);
  assert_int_equal(occ[0].id, 3);
  assert_int_equal(occ[1].id, 2);
}

/****************************************************************************
 * Name: test_calrepeat_which
 *
 * Description:
 *   C14's answers on an event: only this one skipped, up to 8; this and
 *   following ended before it, or a new event split off with the skipped
 *   dates after; all of them moved by the change to the occurrence.
 *
 ****************************************************************************/

static void test_calrepeat_which(void **state)
{
  pnut_calendar_event_t ev;
  pnut_calendar_event_t edited;
  pnut_calendar_event_t tail;
  pnut_calendar_event_t out;
  int i;

  /* Only this one */

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260901, 18, 0, 60,
          R_WEEKLY);
  assert_int_equal(calrepeat_skip(&ev, 20260915), 0);
  assert_int_equal(calrepeat_skip(&ev, 20260915), -EALREADY);
  for (i = 1; i < 8; i++)
    {
      assert_int_equal(calrepeat_skip(&ev, dates_add(20260915, 7 * i)), 0);
    }

  assert_int_equal(ev.skipped_count, 8);
  assert_int_equal(calrepeat_skip(&ev, 20260908), -ENOSPC);
  ev.repeat = R_NEVER;
  assert_int_equal(calrepeat_skip(&ev, 20260908), -EINVAL);

  /* This and following, deleted */

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260901, 18, 0, 60,
          R_WEEKLY);
  ev.skipped[0]    = 20260908;
  ev.skipped[1]    = 20260929;
  ev.skipped_count = 2;
  assert_int_equal(calrepeat_end_before(&ev, &g_warsaw, 20260901),
                   -ENOENT);
  assert_int_equal(calrepeat_end_before(&ev, &g_warsaw, 20260922), 0);
  assert_int_equal(ev.until, 20260921);
  assert_int_equal(ev.skipped_count, 1);
  assert_int_equal(ev.skipped[0], 20260908);

  /* This and following, changed: from 22 Sep at 19:00 */

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260901, 18, 0, 60,
          R_WEEKLY);
  ev.id            = 5;
  ev.skipped[0]    = 20260908;
  ev.skipped[1]    = 20260929;
  ev.skipped_count = 2;
  edited       = ev;
  edited.start = r_at(&g_warsaw, 20260922, 19, 0);
  edited.end   = edited.start + 3600;
  strlcpy(edited.title, "Standup, later", sizeof(edited.title));
  assert_int_equal(calrepeat_split(&ev, &edited, 20260901, &g_warsaw,
                                   &tail), -ENOENT);
  assert_int_equal(calrepeat_split(&ev, &edited, 20260922, &g_warsaw,
                                   &tail), 0);
  assert_int_equal(tail.id, 0);
  assert_int_equal(tail.start, r_at(&g_warsaw, 20260922, 19, 0));
  assert_string_equal(tail.title, "Standup, later");
  assert_int_equal(tail.skipped_count, 1);
  assert_int_equal(tail.skipped[0], 20260929);
  assert_int_equal(ev.until, 20260921);
  assert_int_equal(ev.skipped_count, 1);
  assert_int_equal(ev.skipped[0], 20260908);
  assert_string_equal(ev.title, "Standup");

  /* ... and moved to Wednesday: the skipped dates were Tuesdays */

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260901, 18, 0, 60,
          R_WEEKLY);
  ev.skipped[0]    = 20260929;
  ev.skipped_count = 1;
  edited       = ev;
  edited.start = r_at(&g_warsaw, 20260923, 18, 0);
  edited.end   = edited.start + 3600;
  assert_int_equal(calrepeat_split(&ev, &edited, 20260922, &g_warsaw,
                                   &tail), 0);
  assert_int_equal(tail.skipped_count, 0);

  /* All of them: the occurrence of 22 Sep moved to Wednesday 10:00 */

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260901, 18, 0, 60,
          R_WEEKLY);
  ev.id            = 5;
  ev.until         = 20261027;
  ev.skipped[0]    = 20260908;
  ev.skipped_count = 1;
  edited       = ev;
  edited.start = r_at(&g_warsaw, 20260923, 10, 0);
  edited.end   = edited.start + 1800;
  calrepeat_shift(&ev, &edited, 20260922, &g_warsaw, &out);
  assert_int_equal(out.id, 5);
  assert_int_equal(out.start, r_at(&g_warsaw, 20260902, 10, 0));
  assert_int_equal(out.end, out.start + 1800);
  assert_int_equal(out.skipped_count, 1);
  assert_int_equal(out.skipped[0], 20260909);
  assert_int_equal(out.until, 20261028);

  /* ... no longer repeating: as edited */

  edited.repeat = R_NEVER;
  calrepeat_shift(&ev, &edited, 20260922, &g_warsaw, &out);
  assert_int_equal(out.id, 5);
  assert_int_equal(out.start, r_at(&g_warsaw, 20260923, 10, 0));

  /* A yearly all-day one, its 2027 occurrence moved by two days */

  r_allday(&ev, 20260922, 20260923, R_YEARLY);
  edited            = ev;
  edited.start_date = 20270924;
  edited.end_date   = 20270925;
  calrepeat_shift(&ev, &edited, 20270922, &g_warsaw, &out);
  assert_int_equal(out.start_date, 20260924);
  assert_int_equal(out.end_date, 20260925);
}

/****************************************************************************
 * Name: test_calrepeat_rule_changed
 *
 * Description:
 *   An event that does not repeat has its one occurrence, whatever end
 *   date or skipped dates are left in it, and one changed to Never keeps
 *   none.  A repeat changed for all of them, or this and following,
 *   moves the end date as the occurrence moved and drops the skipped
 *   dates, which were the old rule's.
 *
 ****************************************************************************/

static void test_calrepeat_rule_changed(void **state)
{
  pnut_calendar_event_t ev;
  pnut_calendar_event_t edited;
  pnut_calendar_event_t tail;
  pnut_calendar_event_t out;
  struct calrepeat_occ_s occ;
  struct r_list_s l;

  /* Never, with an end date before it and its own date skipped */

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260920, 18, 0, 60, R_NEVER);
  ev.until         = 20260909;
  ev.skipped[0]    = 20260920;
  ev.skipped_count = 1;
  assert_true(calrepeat_any(&ev, &g_warsaw));
  assert_int_equal(calrepeat_first(&ev, &g_warsaw), 20260920);
  assert_true(calrepeat_on(&ev, &g_warsaw, 20260920, &occ));
  assert_int_equal(r_walk(&ev, &g_warsaw, r_z(20260901, 0, 0),
                          r_z(20261001, 0, 0), &l), 1);

  /* A daily one from 1 Sep to 9 Sep, 7 Sep skipped: all of them, the
   * 5 Sep one to Never on 20 Sep
   */

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260901, 18, 0, 60, R_DAILY);
  ev.id            = 5;
  ev.until         = 20260909;
  ev.skipped[0]    = 20260907;
  ev.skipped_count = 1;
  edited        = ev;
  edited.repeat = R_NEVER;
  edited.start  = r_at(&g_warsaw, 20260920, 18, 0);
  edited.end    = edited.start + 3600;
  calrepeat_shift(&ev, &edited, 20260905, &g_warsaw, &out);
  assert_int_equal(out.id, 5);
  assert_int_equal(out.start, r_at(&g_warsaw, 20260920, 18, 0));
  assert_int_equal(out.until, 0);
  assert_int_equal(out.skipped_count, 0);

  /* ... to weekly, the 5 Sep one moved to 15 Sep: from 11 Sep to 19 Sep */

  edited.repeat = R_WEEKLY;
  edited.start  = r_at(&g_warsaw, 20260915, 18, 0);
  edited.end    = edited.start + 3600;
  calrepeat_shift(&ev, &edited, 20260905, &g_warsaw, &out);
  assert_int_equal(out.start, r_at(&g_warsaw, 20260911, 18, 0));
  assert_int_equal(out.until, 20260919);
  assert_int_equal(out.skipped_count, 0);
  assert_int_equal(r_walk(&out, &g_warsaw, r_z(20260901, 0, 0),
                          r_z(20261101, 0, 0), &l), 2);
  assert_int_equal(l.occ[0].date, 20260911);
  assert_int_equal(l.occ[1].date, 20260918);

  /* This and following from 5 Sep, moved to 15 Sep: to 19 Sep */

  edited.repeat = R_DAILY;
  assert_int_equal(calrepeat_split(&ev, &edited, 20260905, &g_warsaw,
                                   &tail), 0);
  assert_int_equal(ev.until, 20260904);
  assert_int_equal(tail.start, r_at(&g_warsaw, 20260915, 18, 0));
  assert_int_equal(tail.until, 20260919);
  assert_int_equal(tail.skipped_count, 0);
  assert_int_equal(r_walk(&tail, &g_warsaw, r_z(20260901, 0, 0),
                          r_z(20261101, 0, 0), &l), 5);

  /* ... to Never */

  r_timed(&ev, "Europe/Warsaw", &g_warsaw, 20260901, 18, 0, 60, R_DAILY);
  ev.until      = 20260909;
  edited        = ev;
  edited.repeat = R_NEVER;
  edited.start  = r_at(&g_warsaw, 20260915, 18, 0);
  edited.end    = edited.start + 3600;
  assert_int_equal(calrepeat_split(&ev, &edited, 20260905, &g_warsaw,
                                   &tail), 0);
  assert_int_equal(tail.until, 0);
  assert_int_equal(tail.skipped_count, 0);
  assert_true(calrepeat_on(&tail, &g_warsaw, 20260915, &occ));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_calrepeat_summer),
    cmocka_unit_test(test_calrepeat_zones),
    cmocka_unit_test(test_calrepeat_rules),
    cmocka_unit_test(test_calrepeat_until),
    cmocka_unit_test(test_calrepeat_days),
    cmocka_unit_test(test_calrepeat_order),
    cmocka_unit_test(test_calrepeat_which),
    cmocka_unit_test(test_calrepeat_rule_changed),
  };

  return cmocka_run_group_tests_name("calrepeat", tests, r_setup, NULL);
}

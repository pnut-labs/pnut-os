/****************************************************************************
 * pnut-os/tests/unit/test_calalert.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Calendar's reminders handed to Time (calendar.md, choice 1a): the next
 * 32, which slot each takes and what a sync does to it, a snooze, a
 * notification's reminder, the alarm and the plan's file.  Made-up events.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <cmocka.h>

#include "calalert.h"
#include "dates.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOW  1790078820           /* Tue 22 Sep 2026 14:07 in Warsaw */

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct pnut_tz_s g_warsaw;
static pnut_calendar_event_t g_events[4];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int setup(void **state)
{
  assert_int_equal(pnut_tz_parse(pnut_tz_find("Europe/Warsaw"), &g_warsaw),
                   0);
  memset(g_events, 0, sizeof(g_events));
  return 0;
}

/* An instant in Warsaw */

static int64_t at(uint32_t date, int hour, int min)
{
  struct tm tm;

  memset(&tm, 0, sizeof(tm));
  tm.tm_year = DATES_YEAR(date) - 1900;
  tm.tm_mon  = DATES_MONTH(date) - 1;
  tm.tm_mday = DATES_DAY(date);
  tm.tm_hour = hour;
  tm.tm_min  = min;
  return pnut_tz_utc(&g_warsaw, &tm);
}

static void timed(int i, uint64_t id, uint32_t date, int hour, int repeat,
                  int reminder)
{
  FAR pnut_calendar_event_t *ev = &g_events[i];

  memset(ev, 0, sizeof(*ev));
  ev->id = id;
  snprintf(ev->title, sizeof(ev->title), "Event %d", (int)id);
  strcpy(ev->zone, "Europe/Warsaw");
  ev->start  = at(date, hour, 0);
  ev->end    = ev->start + 1800;
  ev->repeat = repeat;
  ev->has_reminder = true;
  ev->reminder = reminder;
}

/****************************************************************************
 * Name: test_calalert_next
 *
 * Description:
 *   The next reminders, earliest first: a daily one's each day, a single
 *   one's once, none for an event without a reminder or one gone off;
 *   at most as many as asked.
 ****************************************************************************/

static void test_calalert_next(void **state)
{
  struct calalert_s out[CALALERT_SLOTS];
  size_t n;

  /* Standup daily at 15:00, 10 minutes before; Lunch today at 14:00
   * (gone), at start; Climbing tomorrow 18:30, 1 h before; one without
   */

  timed(0, 1, 20260922, 15, PNUT_CALENDAR_EVENT_REPEAT_DAILY, -600);
  timed(1, 2, 20260922, 14, PNUT_CALENDAR_EVENT_REPEAT_NEVER, 0);
  timed(2, 3, 20260923, 18, PNUT_CALENDAR_EVENT_REPEAT_NEVER, -3600);
  timed(3, 4, 20260923, 9, PNUT_CALENDAR_EVENT_REPEAT_NEVER, 0);
  g_events[3].has_reminder = false;

  n = calalert_next(g_events, 4, &g_warsaw, NOW, out, CALALERT_SLOTS);
  assert_int_equal(n, CALALERT_SLOTS);
  assert_int_equal(out[0].event, 1);
  assert_int_equal(out[0].date, 20260922);
  assert_int_equal(out[0].at, at(20260922, 14, 50));
  assert_int_equal(out[0].start, at(20260922, 15, 0));
  assert_int_equal(out[0].flags, CALALERT_USED);
  assert_int_equal(out[1].event, 1);
  assert_int_equal(out[1].date, 20260923);
  assert_int_equal(out[2].event, 3);
  assert_int_equal(out[2].at, at(20260923, 17, 0));
  assert_int_equal(out[3].date, 20260924);
  assert_int_equal(out[31].event, 1);
  assert_int_equal(out[31].date, 20261022);

  n = calalert_next(g_events, 4, &g_warsaw, NOW, out, 2);
  assert_int_equal(n, 2);
  assert_int_equal(out[1].date, 20260923);
  assert_int_equal(out[1].event, 1);

  /* Just after the first went off */

  n = calalert_next(g_events, 4, &g_warsaw, at(20260922, 14, 50), out, 1);
  assert_int_equal(n, 1);
  assert_int_equal(out[0].date, 20260923);
}

/****************************************************************************
 * Name: test_calalert_all_day
 *
 * Description:
 *   An all-day event's reminder from its first day's 00:00: on the day at
 *   09:00, the day before at 18:00; its alarm a wall time on its day.
 ****************************************************************************/

static void test_calalert_all_day(void **state)
{
  struct calalert_s out[2];
  pnut_alarm_t alarm;
  size_t n;

  g_events[0].id = 7;
  strcpy(g_events[0].title, "Tomek's birthday");
  g_events[0].all_day = true;
  g_events[0].start_date = 20260926;
  g_events[0].end_date = 20260928;
  g_events[0].has_reminder = true;
  g_events[0].reminder = -6 * 3600;   /* Day before, 18:00 */

  n = calalert_next(g_events, 1, &g_warsaw, NOW, out, 2);
  assert_int_equal(n, 1);
  assert_int_equal(out[0].at, at(20260925, 18, 0));
  assert_int_equal(out[0].flags, CALALERT_USED | CALALERT_ALL_DAY);

  calalert_alarm(&out[0], 4, g_events[0].title, &g_warsaw, &alarm);
  assert_int_equal(alarm.id, 5);
  assert_int_equal(alarm.kind, PNUT_ALARM_KIND_NOTIFY);
  assert_true(alarm.on);
  assert_string_equal(alarm.channel, "reminders");
  assert_string_equal(alarm.label, "Tomek's birthday");
  assert_int_equal(alarm.at, 0);
  assert_int_equal(alarm.date, 20260925);
  assert_int_equal(alarm.minute, 18 * 60);

  /* Snoozed, an instant */

  out[0].flags |= CALALERT_SNOOZED;
  calalert_alarm(&out[0], 0, g_events[0].title, &g_warsaw, &alarm);
  assert_int_equal(alarm.at, out[0].at);
  assert_int_equal(alarm.date, 0);
}

/****************************************************************************
 * Name: test_calalert_assign
 *
 * Description:
 *   A first plan: each reminder a slot, set.  Planned again unchanged:
 *   nothing to do.  An event deleted: its slot's alarm removed, the slot
 *   taken by the next.  A slot that went off is kept for its
 *   notification, and taken last.
 ****************************************************************************/

static void test_calalert_assign(void **state)
{
  struct calalert_plan_s old;
  struct calalert_plan_s plan;
  struct calalert_s want[CALALERT_SLOTS];
  uint8_t ops[CALALERT_SLOTS];
  size_t n;
  int j;

  timed(0, 1, 20260922, 15, PNUT_CALENDAR_EVENT_REPEAT_NEVER, -600);
  timed(1, 2, 20260923, 18, PNUT_CALENDAR_EVENT_REPEAT_NEVER, -3600);

  memset(&old, 0, sizeof(old));
  n = calalert_want(&old, g_events, 2, &g_warsaw, NOW, want);
  assert_int_equal(n, 2);
  calalert_assign(&old, want, n, NOW, &plan, ops);
  assert_int_equal(ops[0], CALALERT_SET);
  assert_int_equal(ops[1], CALALERT_SET);
  assert_int_equal(ops[2], CALALERT_KEEP);
  assert_int_equal(plan.slots[0].event, 1);
  assert_int_equal(plan.slots[1].event, 2);
  assert_int_equal(plan.slots[2].flags, 0);

  /* Again: Time has them */

  old = plan;
  n = calalert_want(&old, g_events, 2, &g_warsaw, NOW, want);
  calalert_assign(&old, want, n, NOW, &plan, ops);
  for (j = 0; j < CALALERT_SLOTS; j++)
    {
      assert_int_equal(ops[j], CALALERT_KEEP);
    }

  assert_int_equal(plan.slots[0].event, 1);

  /* Event 1 deleted, event 3 new: 3 takes a free slot, 1's removed */

  timed(0, 3, 20260924, 8, PNUT_CALENDAR_EVENT_REPEAT_NEVER, 0);
  old = plan;
  n = calalert_want(&old, g_events, 2, &g_warsaw, NOW, want);
  calalert_assign(&old, want, n, NOW, &plan, ops);
  assert_int_equal(ops[0], CALALERT_CANCEL);
  assert_int_equal(ops[1], CALALERT_KEEP);
  assert_int_equal(ops[2], CALALERT_SET);
  assert_int_equal(plan.slots[0].flags, 0);
  assert_int_equal(plan.slots[2].event, 3);

  /* Event 2's went off: kept, not removed */

  old = plan;
  n = calalert_want(&old, g_events, 2, &g_warsaw, at(20260923, 17, 1),
                    want);
  assert_int_equal(n, 1);
  calalert_assign(&old, want, n, at(20260923, 17, 1), &plan, ops);
  assert_int_equal(ops[1], CALALERT_KEEP);
  assert_int_equal(plan.slots[1].event, 2);
  assert_int_equal(plan.slots[2].event, 3);
}

/****************************************************************************
 * Name: test_calalert_full
 *
 * Description:
 *   32 slots, all still to go off, and a nearer reminder: the latest
 *   is dropped, its slot's alarm replaced by the nearer one.  Slots that
 *   went off a day ago or more are taken, the earliest first, once no
 *   other is free.
 ****************************************************************************/

static void test_calalert_full(void **state)
{
  struct calalert_plan_s old;
  struct calalert_plan_s plan;
  struct calalert_s want[CALALERT_SLOTS];
  uint8_t ops[CALALERT_SLOTS];
  size_t n;
  int sets;
  int j;

  timed(0, 1, 20260923, 9, PNUT_CALENDAR_EVENT_REPEAT_DAILY, 0);
  memset(&old, 0, sizeof(old));
  n = calalert_want(&old, g_events, 1, &g_warsaw, NOW, want);
  assert_int_equal(n, CALALERT_SLOTS);
  calalert_assign(&old, want, n, NOW, &plan, ops);

  /* A single event tomorrow at 08:00 */

  timed(1, 2, 20260923, 8, PNUT_CALENDAR_EVENT_REPEAT_NEVER, 0);
  old = plan;
  n = calalert_want(&old, g_events, 2, &g_warsaw, NOW, want);
  assert_int_equal(n, CALALERT_SLOTS);
  assert_int_equal(want[0].event, 2);
  calalert_assign(&old, want, n, NOW, &plan, ops);
  sets = 0;
  for (j = 0; j < CALALERT_SLOTS; j++)
    {
      sets += ops[j] == CALALERT_SET;
      assert_int_not_equal(ops[j], CALALERT_CANCEL);
    }

  assert_int_equal(sets, 1);
  assert_int_equal(plan.slots[31].event, 2);   /* The latest's slot */

  /* Two days on: three went off (2's, and the daily one's two); the next
   * take the slots of those that went off a day ago or more, the earliest
   * first; the one that went off a minute ago keeps its slot, for its
   * notification, and the third waits
   */

  old = plan;
  n = calalert_want(&old, g_events, 2, &g_warsaw, at(20260924, 9, 1),
                    want);
  calalert_assign(&old, want, n, at(20260924, 9, 1), &plan, ops);
  assert_int_equal(ops[31], CALALERT_SET);
  assert_int_equal(ops[0], CALALERT_SET);
  assert_int_equal(ops[1], CALALERT_KEEP);
  assert_int_equal(ops[2], CALALERT_KEEP);
  assert_int_equal(plan.slots[31].date, 20261024);
  assert_int_equal(plan.slots[0].date, 20261025);
  assert_int_equal(plan.slots[1].date, 20260924);
  assert_int_equal(plan.slots[2].date, 20260925);
  assert_ptr_equal(calalert_find(&plan, 2, at(20260924, 9, 1)),
                   &plan.slots[1]);

  /* A day later, it gives way too */

  old = plan;
  n = calalert_want(&old, g_events, 2, &g_warsaw, at(20260925, 9, 2),
                    want);
  calalert_assign(&old, want, n, at(20260925, 9, 2), &plan, ops);
  assert_int_equal(ops[1], CALALERT_SET);
  assert_int_equal(plan.slots[1].date, 20261026);
}

/****************************************************************************
 * Name: test_calalert_sooner
 *
 * Description:
 *   32 slots: one went off under a day ago, kept for its notification,
 *   31 still to go off, all wanted.  A sooner reminder added takes the
 *   slot of the one that goes off last, set; that one waits for a later
 *   plan, which keeps all as they are.
 ****************************************************************************/

static void test_calalert_sooner(void **state)
{
  struct calalert_plan_s old;
  struct calalert_plan_s plan;
  struct calalert_s want[CALALERT_SLOTS];
  uint8_t ops[CALALERT_SLOTS];
  int64_t now = at(20260922, 15, 30);
  size_t n;
  int sets;
  int j;

  /* Daily at 15:00, 10 minutes before: today's to 23 Oct; today's went
   * off at 14:50
   */

  timed(0, 1, 20260922, 15, PNUT_CALENDAR_EVENT_REPEAT_DAILY, -600);
  memset(&old, 0, sizeof(old));
  n = calalert_want(&old, g_events, 1, &g_warsaw, at(20260922, 14, 0),
                    want);
  assert_int_equal(n, CALALERT_SLOTS);
  calalert_assign(&old, want, n, at(20260922, 14, 0), &plan, ops);
  assert_int_equal(plan.slots[0].date, 20260922);
  assert_int_equal(plan.slots[31].date, 20261023);

  /* At 15:30, an event today at 16:00, 10 minutes before */

  timed(1, 2, 20260922, 16, PNUT_CALENDAR_EVENT_REPEAT_NEVER, -600);
  old = plan;
  n = calalert_want(&old, g_events, 2, &g_warsaw, now, want);
  assert_int_equal(n, CALALERT_SLOTS);
  assert_int_equal(want[0].event, 2);
  calalert_assign(&old, want, n, now, &plan, ops);
  sets = 0;
  for (j = 0; j < CALALERT_SLOTS; j++)
    {
      sets += ops[j] == CALALERT_SET;
      assert_int_not_equal(ops[j], CALALERT_CANCEL);
    }

  assert_int_equal(sets, 1);
  assert_int_equal(ops[31], CALALERT_SET);
  assert_int_equal(plan.slots[31].event, 2);
  assert_int_equal(plan.slots[31].at, at(20260922, 15, 50));
  assert_int_equal(ops[0], CALALERT_KEEP);
  assert_int_equal(plan.slots[0].date, 20260922);
  assert_ptr_equal(calalert_find(&plan, 1, now), &plan.slots[0]);

  /* Planned again: Time has them all; 23 Oct's waits */

  old = plan;
  n = calalert_want(&old, g_events, 2, &g_warsaw, now, want);
  calalert_assign(&old, want, n, now, &plan, ops);
  for (j = 0; j < CALALERT_SLOTS; j++)
    {
      assert_int_equal(ops[j], CALALERT_KEEP);
    }

  /* A snoozed reminder going off last does not give way: it is in no
   * other place, and would be lost
   */

  memset(&old, 0, sizeof(old));
  for (j = 0; j < CALALERT_SLOTS; j++)
    {
      old.slots[j].event = 100 + j;
      old.slots[j].date  = 20261001;
      old.slots[j].flags = CALALERT_USED;
      old.slots[j].at    = now + 3600 + j;
    }

  old.slots[0].at = now - 60;           /* Went off a minute ago */
  old.slots[31].flags |= CALALERT_SNOOZED;
  old.slots[31].at = now + 86400;

  /* Wanted, earliest first: a new one, the 30 to come, the snoozed */

  memset(&want[0], 0, sizeof(want[0]));
  want[0].event = 99;
  want[0].date  = 20261001;
  want[0].flags = CALALERT_USED;
  want[0].at    = now + 600;
  for (j = 1; j < CALALERT_SLOTS; j++)
    {
      want[j] = old.slots[j];
    }

  calalert_assign(&old, want, CALALERT_SLOTS, now, &plan, ops);
  assert_int_equal(ops[31], CALALERT_KEEP);
  assert_int_equal(plan.slots[31].event, old.slots[31].event);
  assert_int_equal(ops[30], CALALERT_SET);
  assert_int_equal(plan.slots[30].event, 99);
}

/****************************************************************************
 * Name: test_calalert_all_gone
 *
 * Description:
 *   All 32 slots went off within a day, each kept for its notification:
 *   the soonest reminder still takes the slot that went off earliest, so
 *   that Time has it; the next wait.  So too when the others hold one
 *   snoozed past it, which does not give way.
 ****************************************************************************/

static void test_calalert_all_gone(void **state)
{
  struct calalert_plan_s old;
  struct calalert_plan_s plan;
  struct calalert_s want[3];
  uint8_t ops[CALALERT_SLOTS];
  int sets;
  int j;

  memset(&old, 0, sizeof(old));
  for (j = 0; j < CALALERT_SLOTS; j++)
    {
      old.slots[j].event = 100 + j;
      old.slots[j].date  = 20260922;
      old.slots[j].flags = CALALERT_USED;
      old.slots[j].at    = NOW - 3600 + 60 * j;
    }

  old.slots[5].at = NOW - 7200;         /* The earliest */

  memset(want, 0, sizeof(want));
  want[0].event = 1;
  want[0].date  = 20260922;
  want[0].flags = CALALERT_USED;
  want[0].at    = NOW + 600;
  want[1] = want[0];
  want[1].event = 2;
  want[1].at    = NOW + 1200;
  calalert_assign(&old, want, 2, NOW, &plan, ops);
  sets = 0;
  for (j = 0; j < CALALERT_SLOTS; j++)
    {
      sets += ops[j] == CALALERT_SET;
      assert_int_not_equal(ops[j], CALALERT_CANCEL);
    }

  assert_int_equal(sets, 1);
  assert_int_equal(ops[5], CALALERT_SET);
  assert_int_equal(plan.slots[5].event, 1);
  assert_int_equal(plan.slots[6].event, 106);

  /* Slot 9 snoozed until tomorrow, wanted last */

  old.slots[9].flags |= CALALERT_SNOOZED;
  old.slots[9].at = NOW + 86400;
  want[2] = old.slots[9];
  calalert_assign(&old, want, 3, NOW, &plan, ops);
  sets = 0;
  for (j = 0; j < CALALERT_SLOTS; j++)
    {
      sets += ops[j] == CALALERT_SET;
      assert_int_not_equal(ops[j], CALALERT_CANCEL);
    }

  assert_int_equal(sets, 1);
  assert_int_equal(ops[5], CALALERT_SET);
  assert_int_equal(plan.slots[5].event, 1);
  assert_int_equal(ops[9], CALALERT_KEEP);
  assert_int_equal(plan.slots[9].event, 109);
}

/****************************************************************************
 * Name: test_calalert_snooze
 *
 * Description:
 *   A reminder that went off, snoozed 10 minutes from C9: its slot holds
 *   it again, pending, so that the sync sets it; then it stays, and a
 *   later plan keeps it until it went off.  Its occurrence deleted, it
 *   goes.  calalert_touch() sets an event's again.
 ****************************************************************************/

static void test_calalert_snooze(void **state)
{
  struct calalert_plan_s old;
  struct calalert_plan_s plan;
  struct calalert_s want[CALALERT_SLOTS];
  uint8_t ops[CALALERT_SLOTS];
  int64_t later = at(20260922, 14, 51);
  size_t n;

  timed(0, 1, 20260922, 15, PNUT_CALENDAR_EVENT_REPEAT_NEVER, -600);
  memset(&old, 0, sizeof(old));
  n = calalert_want(&old, g_events, 1, &g_warsaw, NOW, want);
  calalert_assign(&old, want, n, NOW, &plan, ops);

  /* It went off at 14:50; snoozed at 14:51 */

  assert_int_equal(calalert_snooze(&plan, &plan.slots[0], later + 600,
                                   later), 0);
  assert_true((plan.slots[0].flags & CALALERT_SNOOZED) != 0);
  assert_true((plan.slots[0].flags & CALALERT_PENDING) != 0);

  old = plan;
  n = calalert_want(&old, g_events, 1, &g_warsaw, later, want);
  assert_int_equal(n, 1);
  assert_int_equal(want[0].at, later + 600);
  calalert_assign(&old, want, n, later, &plan, ops);
  assert_int_equal(ops[0], CALALERT_SET);
  assert_int_equal(plan.slots[0].flags & CALALERT_PENDING, 0);

  old = plan;
  n = calalert_want(&old, g_events, 1, &g_warsaw, later, want);
  calalert_assign(&old, want, n, later, &plan, ops);
  assert_int_equal(ops[0], CALALERT_KEEP);

  /* Every slot holding a reminder still to go off: the last gives way,
   * unless all go off before the snooze ends
   */

  memset(&old, 0, sizeof(old));
  for (n = 0; n < CALALERT_SLOTS; n++)
    {
      old.slots[n].event = 100 + n;
      old.slots[n].date  = 20261001;
      old.slots[n].flags = CALALERT_USED;
      old.slots[n].at    = later + 3600 + (n == 7 ? 86400 : (int64_t)n);
    }

  assert_int_equal(calalert_snooze(&old, &plan.slots[0], later + 600,
                                   later), 0);
  assert_int_equal(old.slots[7].event, plan.slots[0].event);
  assert_int_equal(old.slots[7].at, later + 600);
  assert_int_equal(calalert_snooze(&old, &plan.slots[0], later + 7200,
                                   later), 0);
  assert_int_equal(old.slots[7].at, later + 7200);  /* Its own again */
  old.slots[7].event = 99;
  assert_int_equal(calalert_snooze(&old, &plan.slots[0], later + 86400,
                                   later), -ENOSPC);

  /* Touched: set again */

  calalert_touch(&plan, 1);
  old = plan;
  n = calalert_want(&old, g_events, 1, &g_warsaw, later, want);
  calalert_assign(&old, want, n, later, &plan, ops);
  assert_int_equal(ops[0], CALALERT_SET);

  /* Its event gone: removed */

  old = plan;
  n = calalert_want(&old, g_events, 0, &g_warsaw, later, want);
  assert_int_equal(n, 0);
  calalert_assign(&old, want, n, later, &plan, ops);
  assert_int_equal(ops[0], CALALERT_CANCEL);
}

/****************************************************************************
 * Name: test_calalert_find
 *
 * Description:
 *   A notification's alarm id names the slot that went off; a slot still
 *   to go off, or no id, gives the latest that went off; none: NULL.
 ****************************************************************************/

static void test_calalert_find(void **state)
{
  struct calalert_plan_s plan;
  FAR const struct calalert_s *a;

  memset(&plan, 0, sizeof(plan));
  assert_null(calalert_find(&plan, 1, NOW));

  plan.slots[0].event = 1;
  plan.slots[0].at = NOW - 60;
  plan.slots[0].flags = CALALERT_USED;
  plan.slots[1].event = 2;
  plan.slots[1].at = NOW - 30;
  plan.slots[1].flags = CALALERT_USED;
  plan.slots[2].event = 3;
  plan.slots[2].at = NOW + 60;
  plan.slots[2].flags = CALALERT_USED;

  a = calalert_find(&plan, 1, NOW);
  assert_non_null(a);
  assert_int_equal(a->event, 1);
  a = calalert_find(&plan, 3, NOW);
  assert_int_equal(a->event, 2);
  a = calalert_find(&plan, 0, NOW);
  assert_int_equal(a->event, 2);
  a = calalert_find(&plan, 99, NOW);
  assert_int_equal(a->event, 2);
}

/****************************************************************************
 * Name: test_calalert_file
 *
 * Description:
 *   The plan written and read back whole; no file, or one that is not a
 *   plan, an empty plan.
 ****************************************************************************/

static void test_calalert_file(void **state)
{
  char dir[] = "/tmp/pnut-calalert-XXXXXX";
  char path[64];
  char cmd[64];
  struct calalert_plan_s plan;
  struct calalert_plan_s back;
  FILE *f;

  assert_non_null(mkdtemp(dir));
  snprintf(path, sizeof(path), "%s/data/alerts", dir);
  assert_int_equal(calalert_load(path, &back), -ENOENT);

  memset(&plan, 0, sizeof(plan));
  plan.slots[3].event = 0x123456789abull;
  plan.slots[3].date  = 20260922;
  plan.slots[3].at    = NOW + 600;
  plan.slots[3].start = NOW + 1200;
  plan.slots[3].flags = CALALERT_USED | CALALERT_SNOOZED |
                        CALALERT_ALL_DAY;
  assert_int_equal(calalert_save(path, &plan), 0);
  assert_int_equal(calalert_load(path, &back), 0);
  assert_memory_equal(&back.slots[3], &plan.slots[3],
                      sizeof(plan.slots[3]));
  assert_int_equal(back.slots[0].flags, 0);
  assert_false(back.unsynced);

  plan.unsynced = true;
  assert_int_equal(calalert_save(path, &plan), 0);
  assert_int_equal(calalert_load(path, &back), 0);
  assert_true(back.unsynced);

  f = fopen(path, "w");
  assert_non_null(f);
  fputs("not a plan", f);
  fclose(f);
  assert_int_equal(calalert_load(path, &back), -ENOENT);
  assert_int_equal(back.slots[3].flags, 0);

  snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
  assert_int_equal(system(cmd), 0);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup(test_calalert_next, setup),
    cmocka_unit_test_setup(test_calalert_all_day, setup),
    cmocka_unit_test_setup(test_calalert_assign, setup),
    cmocka_unit_test_setup(test_calalert_full, setup),
    cmocka_unit_test_setup(test_calalert_sooner, setup),
    cmocka_unit_test_setup(test_calalert_all_gone, setup),
    cmocka_unit_test_setup(test_calalert_snooze, setup),
    cmocka_unit_test_setup(test_calalert_find, setup),
    cmocka_unit_test_setup(test_calalert_file, setup),
  };

  return cmocka_run_group_tests_name("calalert", tests, NULL, NULL);
}

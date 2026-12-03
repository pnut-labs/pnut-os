/****************************************************************************
 * pnut-os/tests/unit/test_alarms_store.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Time's alarms' records (alarms_store.c), without a loop: when each goes
 * off, the timer's waits, a step of the clock and a change of the zone,
 * a clock put back, the late window, the ring's end, what List tells of
 * one missed, an app's limit, and the file.  The apps and labels are
 * made up.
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
#include <unistd.h>
#include <sys/stat.h>

#include <cmocka.h>

#include <pnut/tz.h>

#include "alarms_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Friday 23 October 2026, 12:00 UTC: 14:00 in Warsaw, summer time, which
 * ends on Sunday the 25th
 */

#define T0       1792756800

#define CLOCK    "org.pnut.clock"
#define CAL      "org.pnut.calendar"

#define MON_FRI  0x1f

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The events the store told of */

struct seen_s
{
  int count;
  uint8_t what[16];
  uint32_t id[16];
  int64_t due[16];
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void zone(FAR const char *name, FAR struct pnut_tz_s *tz)
{
  FAR const char *rule = pnut_tz_find(name);

  assert_non_null(rule);
  assert_int_equal(pnut_tz_parse(rule, tz), 0);
}

static void seen(FAR void *arg, FAR const pnut_alarm_t *alarm,
                 uint8_t what, int64_t due)
{
  FAR struct seen_s *s = arg;

  assert_true(s->count < 16);
  s->what[s->count] = what;
  s->id[s->count]   = alarm->id;
  s->due[s->count]  = due;
  s->count++;
}

static void store_new(FAR struct alarms_store_s *store,
                      FAR struct seen_s *s, uint16_t max)
{
  memset(s, 0, sizeof(*s));
  assert_int_equal(alarms_store_init(store, max, seen, s), 0);
}

/* A wall-time alarm, on */

static pnut_alarm_t wall_alarm(FAR const char *app, uint32_t id,
                               uint32_t minute, uint32_t days)
{
  pnut_alarm_t a;

  memset(&a, 0, sizeof(a));
  strlcpy(a.app, app, sizeof(a.app));
  strlcpy(a.label, "Gym", sizeof(a.label));
  a.id     = id;
  a.on     = true;
  a.minute = minute;
  a.days   = days;
  return a;
}

/* A timer: an instant counted down */

static pnut_alarm_t timer_alarm(FAR const char *app, uint32_t id,
                                int64_t at)
{
  pnut_alarm_t a;

  memset(&a, 0, sizeof(a));
  strlcpy(a.app, app, sizeof(a.app));
  strlcpy(a.label, "Eggs", sizeof(a.label));
  a.id        = id;
  a.on        = true;
  a.at        = at;
  a.countdown = true;
  return a;
}

/****************************************************************************
 * Tests
 ****************************************************************************/

/* When a wall time comes: on weekdays, once, on a date, across the end
 * of summer time and in the hour skipped at its start
 */

static void test_alarms_next(FAR void **state)
{
  struct pnut_tz_s warsaw;
  pnut_alarm_t a;

  zone("Europe/Warsaw", &warsaw);

  /* 07:00 Monday to Friday, after Friday 14:00: Monday 07:00 CET */

  a = wall_alarm(CLOCK, 1, 7 * 60, MON_FRI);
  assert_int_equal(alarms_next(&a, &warsaw, T0), T0 + 237600);

  /* Once: Saturday 07:00 CEST */

  a.days = 0;
  assert_int_equal(alarms_next(&a, &warsaw, T0), T0 + 61200);

  /* Sundays: the 25th, 07:00 CET, summer time just over */

  a.days = 1 << 6;
  assert_int_equal(alarms_next(&a, &warsaw, T0), T0 + 151200);

  /* On 25 December at 09:00 CET, whenever asked */

  a.days = 0;
  a.date = 20261225;
  a.minute = 9 * 60;
  assert_int_equal(alarms_next(&a, &warsaw, T0), 1798185600);
  assert_int_equal(alarms_next(&a, &warsaw, 1798185600 + 1), 1798185600);

  /* 02:30 on 29 March 2026 does not happen: moved on by the hour */

  a.date   = 0;
  a.minute = 2 * 60 + 30;
  assert_int_equal(alarms_next(&a, &warsaw, 1774699200), 1774747800);

  /* An instant is its own */

  a = timer_alarm(CLOCK, 2, T0 + 360);
  assert_int_equal(alarms_next(&a, &warsaw, T0), T0 + 360);
}

/* The timer: two minutes early, then to the second; never past, capped */

static void test_alarms_arming(FAR void **state)
{
  struct alarms_store_s store;
  struct pnut_tz_s utc;
  struct seen_s s;
  pnut_alarm_t a;

  assert_int_equal(alarms_delay(T0 + 600, T0, 0), 480000);
  assert_int_equal(alarms_delay(T0 + 100, T0, 0), 100000);
  assert_int_equal(alarms_delay(T0 + 100, T0, 250000000), 99750);
  assert_int_equal(alarms_delay(T0 + 120, T0 - 1, 0), 121000);
  assert_int_equal(alarms_delay(T0 - 5, T0, 0), 0);
  assert_int_equal(alarms_delay(T0 + 30 * 86400, T0, 0), ALARMS_ARM_MAX);

  /* The store's next look: the nearest alarm that is on */

  zone("UTC", &utc);
  store_new(&store, &s, 0);
  assert_int_equal(alarms_wake(&store), 0);

  a = wall_alarm(CLOCK, 1, 13 * 60, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  a = timer_alarm(CLOCK, 2, T0 + 600);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  assert_int_equal(alarms_wake(&store), T0 + 600);

  a = wall_alarm(CLOCK, 3, 12 * 60 + 5, 0);
  a.on = false;
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  assert_int_equal(alarms_wake(&store), T0 + 600);
  assert_true(store.changed);

  /* Due: it rings, and the next look is the ring's end */

  alarms_due(&store, &utc, T0 + 600);
  assert_int_equal(s.count, 1);
  assert_int_equal(s.what[0], PNUT_ALARM_EVENT_WHAT_DUE);
  assert_int_equal(s.id[0], 2);
  assert_true(alarms_ringing(&store));
  assert_int_equal(alarms_wake(&store), T0 + 600 + ALARMS_RING);

  /* Stopped, a timer is gone; then the wall time is next */

  assert_int_equal(alarms_stop(&store, CLOCK, 2), 1);
  assert_int_equal(s.what[1], PNUT_ALARM_EVENT_WHAT_STOPPED);
  assert_null(alarms_find(&store, CLOCK, 2));
  assert_false(alarms_ringing(&store));
  assert_int_equal(alarms_wake(&store), T0 + 3600);

  alarms_store_deinit(&store);
}

/* A step of the clock: a timer moves with it, a wall time does not; one
 * the step passed over still goes off; one that rang does not again when
 * the clock steps back.  A change of the zone moves wall times.
 */

static void test_alarms_step(FAR void **state)
{
  struct alarms_store_s store;
  struct pnut_tz_s warsaw;
  struct pnut_tz_s london;
  struct seen_s s;
  pnut_alarm_t a;
  FAR pnut_alarm_t *p;

  zone("Europe/Warsaw", &warsaw);
  zone("Europe/London", &london);
  store_new(&store, &s, 0);

  /* 15:00 CEST is 13:00 UTC */

  a = wall_alarm(CLOCK, 1, 15 * 60, 0);
  assert_int_equal(alarms_put(&store, &a, &warsaw, T0), 0);
  a = timer_alarm(CLOCK, 2, T0 + 360);
  assert_int_equal(alarms_put(&store, &a, &warsaw, T0), 0);

  /* The clock was 30 minutes slow */

  alarms_clock(&store, 1800, &warsaw, T0 + 1800);
  alarms_due(&store, &warsaw, T0 + 1800);
  assert_int_equal(s.count, 0);
  assert_int_equal(alarms_find(&store, CLOCK, 1)->next, T0 + 3600);
  assert_int_equal(alarms_find(&store, CLOCK, 2)->next, T0 + 2160);
  assert_int_equal(alarms_wake(&store), T0 + 2160);

  alarms_due(&store, &warsaw, T0 + 2160);
  assert_int_equal(s.count, 1);
  assert_int_equal(s.what[0], PNUT_ALARM_EVENT_WHAT_DUE);
  assert_int_equal(s.id[0], 2);
  assert_int_equal(alarms_stop(&store, NULL, 0), 1);

  /* Five seconds before 15:00 the clock steps 10 s on: it goes off */

  alarms_clock(&store, 10, &warsaw, T0 + 3605);
  alarms_due(&store, &warsaw, T0 + 3605);
  assert_int_equal(s.count, 3);
  assert_int_equal(s.what[2], PNUT_ALARM_EVENT_WHAT_DUE);
  assert_int_equal(s.id[2], 1);
  assert_int_equal(s.due[2], T0 + 3600);
  assert_int_equal(alarms_stop(&store, NULL, 0), 1);

  /* Daily at 15:00: rang today; the clock steps back 5 s: not again */

  a = wall_alarm(CLOCK, 3, 15 * 60, 0x7f);
  assert_int_equal(alarms_put(&store, &a, &warsaw, T0 + 3500), 0);
  alarms_due(&store, &warsaw, T0 + 3600);
  assert_int_equal(s.count, 5);
  assert_int_equal(s.what[4], PNUT_ALARM_EVENT_WHAT_DUE);
  assert_int_equal(alarms_stop(&store, CLOCK, 3), 1);
  alarms_clock(&store, -5, &warsaw, T0 + 3597);
  alarms_due(&store, &warsaw, T0 + 3597);
  assert_int_equal(s.count, 6);
  p = alarms_find(&store, CLOCK, 3);
  assert_int_equal(p->next, T0 + 3600 + 86400);

  /* To London: 15:00 BST is 14:00 UTC, still today */

  alarms_clock(&store, 0, &london, T0 + 3700);
  assert_int_equal(p->next, T0 + 7200);

  alarms_store_deinit(&store);
}

/* After a restart, or a step: up to 15 minutes late goes off, older is
 * missed; a repeating alarm then waits for its next day
 */

static void test_alarms_late(FAR void **state)
{
  struct alarms_store_s store;
  struct pnut_tz_s utc;
  struct seen_s s;
  pnut_alarm_t a;

  zone("UTC", &utc);
  store_new(&store, &s, 0);

  a = wall_alarm(CLOCK, 1, 13 * 60, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  a = wall_alarm(CLOCK, 2, 13 * 60, 0x7f);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);

  alarms_due(&store, &utc, T0 + 3600 + 14 * 60);
  assert_int_equal(s.count, 2);
  assert_int_equal(s.what[0], PNUT_ALARM_EVENT_WHAT_DUE);
  assert_int_equal(s.what[1], PNUT_ALARM_EVENT_WHAT_DUE);
  assert_int_equal(alarms_stop(&store, CLOCK, 0), 2);

  /* Once: rang, now off; daily: tomorrow */

  assert_false(alarms_find(&store, CLOCK, 1)->on);
  assert_int_equal(alarms_find(&store, CLOCK, 2)->next, T0 + 3600 + 86400);

  /* 16 minutes late: missed, never rings */

  alarms_due(&store, &utc, T0 + 3600 + 86400 + 16 * 60);
  assert_int_equal(s.count, 5);
  assert_int_equal(s.what[4], PNUT_ALARM_EVENT_WHAT_MISSED);
  assert_int_equal(s.due[4], T0 + 3600 + 86400);
  assert_false(alarms_ringing(&store));
  assert_int_equal(alarms_find(&store, CLOCK, 2)->next,
                   T0 + 3600 + 2 * 86400);

  /* A notify alarm 10 minutes late is announced, and then gone */

  a = timer_alarm(CAL, 7, T0 + 2 * 86400 + 1200);
  a.countdown = false;
  a.kind = PNUT_ALARM_KIND_NOTIFY;
  assert_int_equal(alarms_put(&store, &a, &utc, T0 + 2 * 86400), 0);
  alarms_due(&store, &utc, T0 + 2 * 86400 + 1800);
  assert_int_equal(s.count, 6);
  assert_int_equal(s.what[5], PNUT_ALARM_EVENT_WHAT_DUE);
  assert_null(alarms_find(&store, CAL, 7));
  assert_false(alarms_ringing(&store));

  /* Set when 15 minutes or more past: refused; less: goes off now */

  a = timer_alarm(CAL, 8, T0 - ALARMS_LATE - 1);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -ERANGE);
  a = timer_alarm(CAL, 8, T0 - 60);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  alarms_due(&store, &utc, T0);
  assert_int_equal(s.count, 7);
  assert_int_equal(s.what[6], PNUT_ALARM_EVENT_WHAT_DUE);

  alarms_store_deinit(&store);
}

/* Nobody answers: 10 minutes ringing, then a snooze, three times; then it
 * ends as missed.  Snoozed by hand, and with no snooze.
 */

static void test_alarms_unanswered(FAR void **state)
{
  struct alarms_store_s store;
  struct pnut_tz_s utc;
  struct seen_s s;
  pnut_alarm_t a;
  FAR pnut_alarm_t *p;
  int64_t now = T0 + 3600;
  int i;

  zone("UTC", &utc);
  store_new(&store, &s, 0);

  a = wall_alarm(CLOCK, 1, 13 * 60, 0);
  a.snooze = 5;
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  alarms_due(&store, &utc, now);
  p = alarms_find(&store, CLOCK, 1);
  assert_true(p->ringing);

  for (i = 0; i < ALARMS_SNOOZES; i++)
    {
      now += ALARMS_RING;
      assert_int_equal(alarms_wake(&store), now);
      alarms_due(&store, &utc, now);
      assert_int_equal(s.what[s.count - 1], PNUT_ALARM_EVENT_WHAT_SNOOZED);
      assert_false(p->ringing);
      assert_int_equal(p->until, now + 300);
      now += 300;
      alarms_due(&store, &utc, now);
      assert_int_equal(s.what[s.count - 1], PNUT_ALARM_EVENT_WHAT_DUE);
      assert_true(p->ringing);
    }

  now += ALARMS_RING;
  alarms_due(&store, &utc, now);
  assert_int_equal(s.what[s.count - 1], PNUT_ALARM_EVENT_WHAT_MISSED);
  assert_false(p->ringing);
  assert_false(p->on);
  assert_int_equal(alarms_wake(&store), 0);

  /* By hand: 10 minutes; no snooze left after three */

  a = wall_alarm(CLOCK, 2, 14 * 60, 0);
  a.snooze = 5;
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  now = T0 + 7200;
  alarms_due(&store, &utc, now);
  assert_int_equal(alarms_snooze(&store, CLOCK, 2, 10, now), 0);
  p = alarms_find(&store, CLOCK, 2);
  assert_int_equal(p->until, now + 600);
  assert_int_equal(alarms_snooze(&store, CLOCK, 2, 0, now), 0);
  assert_int_equal(p->until, now + 300);
  assert_int_equal(alarms_snooze(&store, CLOCK, 2, 0, now), 0);
  assert_int_equal(alarms_snooze(&store, CLOCK, 2, 0, now), -EPERM);
  assert_int_equal(alarms_stop(&store, CLOCK, 2), 1);
  assert_int_equal(alarms_snooze(&store, CLOCK, 2, 0, now), -EALREADY);
  assert_int_equal(alarms_snooze(&store, CLOCK, 9, 0, now), -ENOENT);

  /* No snooze: ten minutes, then missed */

  a = wall_alarm(CLOCK, 3, 15 * 60, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  now = T0 + 3 * 3600;
  alarms_due(&store, &utc, now);
  assert_int_equal(alarms_snooze(&store, CLOCK, 3, 0, now), -EPERM);
  alarms_due(&store, &utc, now + ALARMS_RING);
  assert_int_equal(s.what[s.count - 1], PNUT_ALARM_EVENT_WHAT_MISSED);

  alarms_store_deinit(&store);
}

/* 32 per app, replacing one of them too; then the store's own limit.
 * Alarms that make no sense are refused.
 */

static void test_alarms_limit(FAR void **state)
{
  struct alarms_store_s store;
  struct pnut_tz_s utc;
  struct seen_s s;
  pnut_alarm_t a;
  uint32_t i;

  zone("UTC", &utc);
  store_new(&store, &s, 40);

  for (i = 1; i <= ALARMS_PER_APP; i++)
    {
      a = wall_alarm(CLOCK, i, i, 0);
      assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
    }

  assert_int_equal(alarms_app_count(&store, CLOCK), ALARMS_PER_APP);
  a = wall_alarm(CLOCK, 100, 60, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -ENOSPC);
  a = wall_alarm(CLOCK, 5, 61, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  assert_int_equal(alarms_find(&store, CLOCK, 5)->minute, 61);
  assert_int_equal(alarms_app_count(&store, CLOCK), ALARMS_PER_APP);

  for (i = 1; i <= 8; i++)
    {
      a = wall_alarm(CAL, i, i, 0);
      assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
    }

  a = wall_alarm(CAL, 9, 9, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -ENOMEM);

  /* Removed, there is room again; by app and id, in order */

  assert_int_equal(alarms_remove(&store, CLOCK, 0), 0);
  assert_int_equal(alarms_app_count(&store, CLOCK), 0);
  assert_int_equal(alarms_remove(&store, CLOCK, 1), -ENOENT);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  assert_string_equal(store.alarms[0].app, CAL);
  assert_int_equal(store.alarms[8].id, 9);

  /* What makes no sense */

  a = wall_alarm(CLOCK, 0, 60, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -EINVAL);
  a = wall_alarm(CLOCK, 1, 1440, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -EINVAL);
  a = wall_alarm(CLOCK, 1, 60, 0x80);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -EINVAL);
  a = wall_alarm(CLOCK, 1, 60, 1);
  a.date = 20261225;
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -EINVAL);
  a = wall_alarm(CLOCK, 1, 60, 0);
  a.date = 20260230;
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -EINVAL);
  a = timer_alarm(CLOCK, 1, T0 + 60);
  a.minute = 1;
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -EINVAL);
  a = wall_alarm(CLOCK, 1, 60, 0);
  a.snooze = 61;
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -EINVAL);
  a = wall_alarm("../etc", 1, 60, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -EINVAL);
  a = wall_alarm("", 1, 60, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -EINVAL);

  alarms_store_deinit(&store);
}

/* The file: written beside and renamed, read back whole, Time's fields
 * too; a crash's ".new" read; a file that is not one refused
 */

static void test_alarms_file(FAR void **state)
{
  struct alarms_store_s store;
  struct alarms_store_s back;
  struct pnut_tz_s utc;
  struct seen_s s;
  struct seen_s s2;
  pnut_alarm_t a;
  FAR uint8_t *buf;
  char dir[64];
  char path[80];
  char temp[96];
  size_t size;
  int len;
  int n;

  zone("UTC", &utc);
  store_new(&store, &s, 0);
  store_new(&back, &s2, 0);
  snprintf(dir, sizeof(dir), "/tmp/pnut-alarms-%d", (int)getpid());
  snprintf(path, sizeof(path), "%s/alarms", dir);
  snprintf(temp, sizeof(temp), "%s.new", path);
  assert_int_equal(mkdir(dir, 0700), 0);

  a = wall_alarm(CLOCK, 1, 13 * 60, MON_FRI);
  a.snooze = 10;
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  a = timer_alarm(CLOCK, 2, T0 + 60);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  a = wall_alarm(CAL, 3, 9 * 60, 0);
  a.kind = PNUT_ALARM_KIND_NOTIFY;
  a.date = 20261225;
  strlcpy(a.channel, "reminders", sizeof(a.channel));
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  alarms_due(&store, &utc, T0 + 60);
  assert_true(alarms_find(&store, CLOCK, 2)->ringing);

  size = alarms_file_max(&store);
  assert_true(size >= ALARMS_HEADER + ALARMS_MAX * PNUT_ALARM_SIZE);
  buf = malloc(size);
  assert_non_null(buf);

  len = alarms_encode(&store, buf, size);
  assert_true(len > ALARMS_HEADER);
  assert_int_equal(alarms_encode(&store, buf, ALARMS_HEADER + 4), -ENOSPC);
  len = alarms_encode(&store, buf, size);
  assert_int_equal(alarms_read(path, buf, size), -ENOENT);
  len = alarms_encode(&store, buf, size);
  assert_int_equal(alarms_write(path, buf, len), 0);
  assert_int_equal(access(temp, F_OK), -1);

  memset(buf, 0, size);
  n = alarms_read(path, buf, size);
  assert_int_equal(n, len);
  assert_int_equal(alarms_decode(&back, buf, n), 3);
  assert_int_equal(back.count, 3);
  assert_memory_equal(back.alarms, store.alarms,
                      3 * sizeof(pnut_alarm_t));

  /* A crash between the remove and the rename */

  assert_int_equal(rename(path, temp), 0);
  memset(buf, 0, size);
  assert_int_equal(alarms_read(path, buf, size), len);
  alarms_store_deinit(&back);
  store_new(&back, &s2, 0);
  assert_int_equal(alarms_decode(&back, buf, len), 3);
  assert_string_equal(alarms_find(&back, CAL, 3)->channel, "reminders");
  unlink(temp);

  /* Not a file of alarms; one cut short keeps what came whole */

  memcpy(buf, "nope", 4);
  assert_int_equal(alarms_decode(&back, buf, len), -EINVAL);
  len = alarms_encode(&store, buf, size);
  alarms_store_deinit(&back);
  store_new(&back, &s2, 0);
  assert_int_equal(alarms_decode(&back, buf, len - 10), 2);

  /* Into a smaller store: what fits */

  alarms_store_deinit(&back);
  store_new(&back, &s2, 2);
  assert_int_equal(alarms_decode(&back, buf, len), 2);

  free(buf);
  rmdir(dir);
  alarms_store_deinit(&back);
  alarms_store_deinit(&store);
}

/* Off for two hours, after a power loss: the clock starts at the time
 * kept, and the first reading steps it on.  What was counted down, or
 * snoozed, or rang, before the restart does not move with that step: it
 * came due while the phone was off, and is missed; a ring whose 10
 * minutes ended long ago too.  A restart soon after keeps a ring ringing.
 */

static void test_alarms_off(FAR void **state)
{
  struct alarms_store_s store;
  struct alarms_store_s back;
  struct pnut_tz_s utc;
  struct seen_s s;
  struct seen_s s2;
  pnut_alarm_t a;
  FAR uint8_t *buf;
  size_t size;
  int len;

  zone("UTC", &utc);
  store_new(&store, &s, 0);

  a = timer_alarm(CLOCK, 1, T0 + 5000);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  a = wall_alarm(CLOCK, 2, 13 * 60, 0);
  a.snooze = 5;
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  a = wall_alarm(CLOCK, 3, 13 * 60 + 1, 0);
  a.snooze = 5;
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  alarms_due(&store, &utc, T0 + 3600);
  assert_int_equal(alarms_snooze(&store, CLOCK, 2, 0, T0 + 3600), 0);
  alarms_due(&store, &utc, T0 + 3660);
  assert_true(alarms_find(&store, CLOCK, 3)->ringing);

  size = alarms_file_max(&store);
  buf  = malloc(size);
  assert_non_null(buf);
  len = alarms_encode(&store, buf, size);
  assert_true(len > 0);

  /* Restarted at once: the ring goes on */

  store_new(&back, &s2, 0);
  assert_int_equal(alarms_decode(&back, buf, len), 3);
  alarms_due(&back, &utc, T0 + 3700);
  assert_int_equal(s2.count, 0);
  assert_true(alarms_ringing(&back));

  /* The first reading: two hours on */

  alarms_clock(&back, 7200, &utc, T0 + 10900);
  alarms_due(&back, &utc, T0 + 10900);
  assert_int_equal(s2.count, 3);
  assert_int_equal(s2.what[0], PNUT_ALARM_EVENT_WHAT_MISSED);
  assert_int_equal(s2.id[0], 1);
  assert_int_equal(s2.due[0], T0 + 5000);
  assert_int_equal(s2.what[1], PNUT_ALARM_EVENT_WHAT_MISSED);
  assert_int_equal(s2.id[1], 2);
  assert_int_equal(s2.what[2], PNUT_ALARM_EVENT_WHAT_MISSED);
  assert_int_equal(s2.id[2], 3);
  assert_false(alarms_ringing(&back));
  assert_int_equal(alarms_wake(&back), 0);

  /* Not restarted: the same step moves them, as counted in this run */

  alarms_clock(&store, 7200, &utc, T0 + 10900);
  alarms_due(&store, &utc, T0 + 10900);
  assert_true(alarms_find(&store, CLOCK, 3)->ringing);
  assert_int_equal(alarms_find(&store, CLOCK, 1)->next, T0 + 12200);
  assert_int_equal(alarms_find(&store, CLOCK, 2)->until, T0 + 11100);

  free(buf);
  alarms_store_deinit(&back);
  alarms_store_deinit(&store);
}

/* An instant up to the last second of 2099, a date's last year: one past
 * it is refused, and dropped from the file
 */

static void test_alarms_bound(FAR void **state)
{
  struct alarms_store_s store;
  struct alarms_store_s back;
  struct pnut_tz_s utc;
  struct seen_s s;
  struct seen_s s2;
  pnut_alarm_t a;
  FAR uint8_t *buf;
  size_t size;
  int len;

  zone("UTC", &utc);
  store_new(&store, &s, 0);

  /* The bound: the last second of 31 December 2099 */

  a = wall_alarm(CLOCK, 1, 23 * 60 + 59, 0);
  a.date = 20991231;
  assert_int_equal(alarms_next(&a, &utc, T0) + 59, ALARMS_AT_MAX);

  a = timer_alarm(CLOCK, 1, ALARMS_AT_MAX);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  a = timer_alarm(CLOCK, 2, ALARMS_AT_MAX + 1);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -EINVAL);
  a = timer_alarm(CLOCK, 2, T0 + INT64_C(9300000000000000));
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -EINVAL);
  a = timer_alarm(CLOCK, 2, INT64_MAX);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), -EINVAL);
  assert_int_equal(store.count, 1);

  /* One past it in the file */

  a = timer_alarm(CLOCK, 2, T0 + 60);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  alarms_find(&store, CLOCK, 2)->at   = INT64_MAX;
  alarms_find(&store, CLOCK, 2)->next = INT64_MAX;

  size = alarms_file_max(&store);
  buf  = malloc(size);
  assert_non_null(buf);
  len = alarms_encode(&store, buf, size);
  assert_true(len > ALARMS_HEADER);

  store_new(&back, &s2, 0);
  assert_int_equal(alarms_decode(&back, buf, len), 1);
  assert_non_null(alarms_find(&back, CLOCK, 1));
  assert_null(alarms_find(&back, CLOCK, 2));

  free(buf);
  alarms_store_deinit(&back);
  alarms_store_deinit(&store);
}

/* The timer's wait for a wake far off, or before the clock's start: the
 * longest, never none; a wake past is at once
 */

static void test_alarms_delay_far(FAR void **state)
{
  assert_int_equal(alarms_delay(T0 + INT64_C(9300000000000000), T0, 0),
                   ALARMS_ARM_MAX);
  assert_int_equal(alarms_delay(INT64_MAX, T0, 0), ALARMS_ARM_MAX);
  assert_int_equal(alarms_delay(INT64_MAX, -1, 999999999),
                   ALARMS_ARM_MAX);
  assert_int_equal(alarms_delay(ALARMS_AT_MAX, T0, 0), ALARMS_ARM_MAX);
  assert_int_equal(alarms_delay(INT64_MIN, T0, 0), 0);
  assert_int_equal(alarms_delay(INT64_MIN, INT64_MAX, 0), 0);

  /* Either side of the longest wait, as before */

  assert_int_equal(alarms_delay(T0 + 43319, T0, 0), 43199000);
  assert_int_equal(alarms_delay(T0 + 43320, T0, 0), ALARMS_ARM_MAX);
  assert_int_equal(alarms_delay(T0 + 43321, T0, 999999999),
                   ALARMS_ARM_MAX);
  assert_int_equal(alarms_delay(T0 + 43322, T0, 999999999),
                   ALARMS_ARM_MAX);
}

/* A step of the clock as far as it goes, either way: a timer's, a
 * snooze's and a ring's times stay within 1 and the bound, so they are
 * still a timer, a snooze and a ring, and read back
 */

static void test_alarms_step_far(FAR void **state)
{
  struct alarms_store_s store;
  struct alarms_store_s back;
  struct pnut_tz_s utc;
  struct seen_s s;
  struct seen_s s2;
  pnut_alarm_t a;
  FAR pnut_alarm_t *timer;
  FAR pnut_alarm_t *snoozed;
  FAR pnut_alarm_t *ringing;
  FAR uint8_t *buf;
  int64_t now = T0 + 3700;
  size_t size;
  int len;

  zone("UTC", &utc);
  store_new(&store, &s, 0);

  a = timer_alarm(CLOCK, 1, ALARMS_AT_MAX - 10);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  a = wall_alarm(CLOCK, 2, 13 * 60, 0);
  a.snooze = 5;
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  a = wall_alarm(CLOCK, 3, 13 * 60 + 1, 0);
  a.snooze = 5;
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  alarms_due(&store, &utc, T0 + 3600);
  assert_int_equal(alarms_snooze(&store, CLOCK, 2, 0, T0 + 3600), 0);
  alarms_due(&store, &utc, T0 + 3660);

  timer   = alarms_find(&store, CLOCK, 1);
  snoozed = alarms_find(&store, CLOCK, 2);
  ringing = alarms_find(&store, CLOCK, 3);
  assert_true(ringing->ringing);

  alarms_clock(&store, INT64_MAX, &utc, now);
  assert_int_equal(timer->at, ALARMS_AT_MAX);
  assert_int_equal(timer->next, ALARMS_AT_MAX);
  assert_int_equal(snoozed->until, ALARMS_AT_MAX);
  assert_int_equal(ringing->rang, ALARMS_AT_MAX);
  assert_int_equal(alarms_wake(&store), ALARMS_AT_MAX);
  assert_int_equal(alarms_delay(alarms_wake(&store), now, 0),
                   ALARMS_ARM_MAX);

  alarms_clock(&store, INT64_MIN, &utc, now);
  assert_int_equal(timer->at, 1);
  assert_int_equal(timer->next, 1);
  assert_int_equal(snoozed->until, 1);
  assert_int_equal(ringing->rang, 1);
  assert_true(ringing->ringing);

  size = alarms_file_max(&store);
  buf  = malloc(size);
  assert_non_null(buf);
  len = alarms_encode(&store, buf, size);
  assert_true(len > ALARMS_HEADER);
  store_new(&back, &s2, 0);
  assert_int_equal(alarms_decode(&back, buf, len), 3);

  free(buf);
  alarms_store_deinit(&back);
  alarms_store_deinit(&store);
}

/* The clock stepped two days on by mistake, and put back a minute later:
 * what went off by the wrong clock comes again at its time, a repeating
 * alarm, a once one and one on a date, which are on again; one that rings
 * as the clock is put back rings on, and comes again too
 */

static void test_alarms_put_back(FAR void **state)
{
  struct alarms_store_s store;
  struct pnut_tz_s utc;
  struct seen_s s;
  pnut_alarm_t a;
  int64_t now  = T0 + 10 * 3600;            /* Friday 22:00 */
  int64_t sat7 = T0 + 19 * 3600;            /* Saturday 07:00 */
  int64_t sun  = T0 + 2 * 86400 + 9 * 3600 + 55 * 60;
  int i;

  zone("UTC", &utc);
  store_new(&store, &s, 0);

  a = wall_alarm(CLOCK, 1, 7 * 60, 0x7f);
  assert_int_equal(alarms_put(&store, &a, &utc, now), 0);
  a = wall_alarm(CLOCK, 2, 7 * 60, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, now), 0);
  a = wall_alarm(CLOCK, 3, 9 * 60, 0);
  a.date = 20261024;
  assert_int_equal(alarms_put(&store, &a, &utc, now), 0);

  /* Sunday 21:55: five minutes late by the wrong clock, it rings */

  a = wall_alarm(CLOCK, 4, 21 * 60 + 55, 0);
  a.date = 20261025;
  assert_int_equal(alarms_put(&store, &a, &utc, now), 0);

  /* Two days on: the first three are missed, the fourth rings */

  now += 2 * 86400;
  alarms_clock(&store, 2 * 86400, &utc, now);
  alarms_due(&store, &utc, now);
  assert_int_equal(s.count, 4);
  for (i = 0; i < 3; i++)
    {
      assert_int_equal(s.what[i], PNUT_ALARM_EVENT_WHAT_MISSED);
      assert_int_equal(s.id[i], i + 1);
    }

  assert_int_equal(s.what[3], PNUT_ALARM_EVENT_WHAT_DUE);
  assert_int_equal(s.due[3], sun);
  assert_int_equal(alarms_find(&store, CLOCK, 1)->next,
                   sat7 + 2 * 86400);
  assert_false(alarms_find(&store, CLOCK, 2)->on);
  assert_true(alarms_find(&store, CLOCK, 2)->missed);
  assert_false(alarms_find(&store, CLOCK, 3)->on);
  assert_true(alarms_find(&store, CLOCK, 4)->ringing);

  /* Put back a minute later: each comes again at its time */

  now += 60 - 2 * 86400;
  alarms_clock(&store, -2 * 86400, &utc, now);
  alarms_due(&store, &utc, now);
  assert_int_equal(s.count, 4);
  assert_int_equal(alarms_find(&store, CLOCK, 1)->next, sat7);
  assert_true(alarms_find(&store, CLOCK, 2)->on);
  assert_false(alarms_find(&store, CLOCK, 2)->missed);
  assert_int_equal(alarms_find(&store, CLOCK, 2)->next, sat7);
  assert_true(alarms_find(&store, CLOCK, 3)->on);
  assert_int_equal(alarms_find(&store, CLOCK, 3)->next, sat7 + 7200);
  assert_true(alarms_find(&store, CLOCK, 4)->ringing);
  assert_int_equal(alarms_find(&store, CLOCK, 4)->next, sun);

  /* Stopped, the fourth stays on; it rang its 10 minutes from when it
   * started, as the clock now has it
   */

  assert_int_equal(alarms_wake(&store), now - 60 + ALARMS_RING);
  assert_int_equal(alarms_stop(&store, CLOCK, 4), 1);
  assert_true(alarms_find(&store, CLOCK, 4)->on);
  assert_int_equal(alarms_wake(&store), sat7);

  alarms_due(&store, &utc, sat7);
  assert_int_equal(s.count, 7);
  assert_int_equal(s.what[5], PNUT_ALARM_EVENT_WHAT_DUE);
  assert_int_equal(s.id[5], 1);
  assert_int_equal(s.what[6], PNUT_ALARM_EVENT_WHAT_DUE);
  assert_int_equal(s.id[6], 2);
  assert_int_equal(s.due[6], sat7);
  assert_int_equal(alarms_stop(&store, CLOCK, 0), 2);
  assert_int_equal(alarms_find(&store, CLOCK, 1)->next, sat7 + 86400);
  assert_false(alarms_find(&store, CLOCK, 2)->on);

  alarms_due(&store, &utc, sat7 + 7200);
  assert_int_equal(s.what[s.count - 1], PNUT_ALARM_EVENT_WHAT_DUE);
  assert_int_equal(s.id[s.count - 1], 3);
  alarms_due(&store, &utc, sun);
  assert_int_equal(s.what[s.count - 1], PNUT_ALARM_EVENT_WHAT_DUE);
  assert_int_equal(s.id[s.count - 1], 4);

  alarms_store_deinit(&store);
}

/* Set while the clock was two days ahead: by it, a once alarm went off on
 * Monday at 07:00, which was Saturday's 07:00 in fact.  Put back, it does
 * not come again, and the daily one comes on Sunday.  One missed for real
 * stays missed when the clock is put back a few seconds.
 */

static void test_alarms_set_ahead(FAR void **state)
{
  struct alarms_store_s store;
  struct pnut_tz_s utc;
  struct seen_s s;
  pnut_alarm_t a;
  int64_t sat7 = T0 + 19 * 3600;            /* Saturday 07:00 */
  int64_t now  = T0 + 10 * 3600 + 2 * 86400;

  zone("UTC", &utc);
  store_new(&store, &s, 0);

  a = wall_alarm(CLOCK, 1, 7 * 60, 0x7f);
  assert_int_equal(alarms_put(&store, &a, &utc, now), 0);
  a = wall_alarm(CLOCK, 2, 7 * 60, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, now), 0);
  assert_int_equal(alarms_wake(&store), sat7 + 2 * 86400);

  alarms_due(&store, &utc, sat7 + 2 * 86400);
  assert_int_equal(s.count, 2);
  assert_int_equal(alarms_stop(&store, CLOCK, 0), 2);

  now = sat7 + 30 * 60;
  alarms_clock(&store, -2 * 86400, &utc, now);
  alarms_due(&store, &utc, now);
  assert_int_equal(s.count, 4);
  assert_false(alarms_find(&store, CLOCK, 2)->on);
  assert_int_equal(alarms_find(&store, CLOCK, 1)->next, sat7 + 86400);

  /* 08:00, missed by 20 minutes; the clock put back 5 s */

  a = wall_alarm(CLOCK, 3, 8 * 60, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, now), 0);
  now = sat7 + 3600 + 20 * 60;
  alarms_due(&store, &utc, now);
  assert_int_equal(s.what[4], PNUT_ALARM_EVENT_WHAT_MISSED);
  alarms_clock(&store, -5, &utc, now - 5);
  alarms_due(&store, &utc, now - 5);
  assert_int_equal(s.count, 5);
  assert_false(alarms_find(&store, CLOCK, 3)->on);

  alarms_store_deinit(&store);
}

/* Rung on time and stopped; two hours later the clock is put back 20
 * minutes.  By it, each went off early, but that time has long passed:
 * nothing comes again, and nothing is missed.
 */

static void test_alarms_back_later(FAR void **state)
{
  struct alarms_store_s store;
  struct pnut_tz_s utc;
  struct seen_s s;
  pnut_alarm_t a;
  int64_t now = T0 + 3 * 3600 - 1200;

  zone("UTC", &utc);
  store_new(&store, &s, 0);

  a = wall_alarm(CLOCK, 1, 13 * 60, 0x7f);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  a = wall_alarm(CLOCK, 2, 13 * 60, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  alarms_due(&store, &utc, T0 + 3600);
  assert_int_equal(alarms_stop(&store, CLOCK, 0), 2);
  assert_int_equal(s.count, 4);

  alarms_clock(&store, -1200, &utc, now);
  alarms_due(&store, &utc, now);
  assert_int_equal(s.count, 4);
  assert_false(alarms_find(&store, CLOCK, 1)->missed);
  assert_int_equal(alarms_find(&store, CLOCK, 1)->next,
                   T0 + 3600 + 86400);
  assert_false(alarms_find(&store, CLOCK, 2)->on);
  assert_false(alarms_find(&store, CLOCK, 2)->missed);
  assert_int_equal(alarms_wake(&store), T0 + 3600 + 86400);

  alarms_store_deinit(&store);
}

/* What List tells of an alarm after it went off: the time it went off
 * for, and whether it was missed, late or unanswered, or stopped.  Going
 * off on time again, or set again, it is not missed any more.
 */

static void test_alarms_missed(FAR void **state)
{
  struct alarms_store_s store;
  struct pnut_tz_s utc;
  struct seen_s s;
  pnut_alarm_t a;
  FAR pnut_alarm_t *p;

  zone("UTC", &utc);
  store_new(&store, &s, 0);

  /* 13:00 rings and is stopped; 12:40 daily goes off 20 minutes late;
   * 13:05 rings 10 minutes unanswered, with no snooze
   */

  a = wall_alarm(CLOCK, 1, 13 * 60, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  a = wall_alarm(CLOCK, 2, 12 * 60 + 40, 0x7f);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);
  a = wall_alarm(CLOCK, 3, 13 * 60 + 5, 0);
  assert_int_equal(alarms_put(&store, &a, &utc, T0), 0);

  alarms_due(&store, &utc, T0 + 3600);
  assert_int_equal(alarms_stop(&store, CLOCK, 1), 1);
  p = alarms_find(&store, CLOCK, 1);
  assert_false(p->on);
  assert_false(p->missed);
  assert_int_equal(p->due, T0 + 3600);

  p = alarms_find(&store, CLOCK, 2);
  assert_true(p->missed);
  assert_int_equal(p->due, T0 + 2400);
  assert_int_equal(p->next, T0 + 2400 + 86400);

  alarms_due(&store, &utc, T0 + 3900);
  assert_true(alarms_find(&store, CLOCK, 3)->ringing);
  assert_false(alarms_find(&store, CLOCK, 3)->missed);
  alarms_due(&store, &utc, T0 + 3900 + ALARMS_RING);
  p = alarms_find(&store, CLOCK, 3);
  assert_int_equal(s.what[s.count - 1], PNUT_ALARM_EVENT_WHAT_MISSED);
  assert_false(p->on);
  assert_true(p->missed);
  assert_int_equal(p->due, T0 + 3900);

  /* The daily one, on time the next day */

  alarms_due(&store, &utc, T0 + 2400 + 86400);
  p = alarms_find(&store, CLOCK, 2);
  assert_true(p->ringing);
  assert_false(p->missed);
  assert_int_equal(p->due, T0 + 2400 + 86400);

  /* Set again, whatever the caller says of it */

  a = *alarms_find(&store, CLOCK, 3);
  a.on = true;
  assert_int_equal(alarms_put(&store, &a, &utc, T0 + 4500), 0);
  p = alarms_find(&store, CLOCK, 3);
  assert_false(p->missed);
  assert_int_equal(p->due, 0);
  assert_int_equal(p->next, T0 + 3900 + 86400);

  alarms_store_deinit(&store);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_alarms_next),
    cmocka_unit_test(test_alarms_arming),
    cmocka_unit_test(test_alarms_step),
    cmocka_unit_test(test_alarms_late),
    cmocka_unit_test(test_alarms_unanswered),
    cmocka_unit_test(test_alarms_limit),
    cmocka_unit_test(test_alarms_file),
    cmocka_unit_test(test_alarms_off),
    cmocka_unit_test(test_alarms_bound),
    cmocka_unit_test(test_alarms_delay_far),
    cmocka_unit_test(test_alarms_step_far),
    cmocka_unit_test(test_alarms_put_back),
    cmocka_unit_test(test_alarms_set_ahead),
    cmocka_unit_test(test_alarms_back_later),
    cmocka_unit_test(test_alarms_missed),
  };

  return cmocka_run_group_tests_name("alarms_store", tests, NULL, NULL);
}

/****************************************************************************
 * pnut-os/tests/unit/test_calstore.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Calendar's events on flash (calendar.md, Data): saved, changed and
 * deleted, and the same after a restart; the cap of 300; the checks; the
 * "which ones" of C14 written; no event kept with no occurrence;
 * compaction after a change.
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
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cmocka.h>

#include "calrepeat.h"
#include "calstore.h"
#include "dates.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define C_NEVER     PNUT_CALENDAR_EVENT_REPEAT_NEVER
#define C_DAILY     PNUT_CALENDAR_EVENT_REPEAT_DAILY
#define C_WEEKDAYS  PNUT_CALENDAR_EVENT_REPEAT_WEEKDAYS
#define C_WEEKLY    PNUT_CALENDAR_EVENT_REPEAT_WEEKLY

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct ct_s
{
  struct calstore_s s;
  char dir[64];
  char path[96];
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct pnut_tz_s g_tz;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int ct_setup(void **state)
{
  assert_int_equal(pnut_tz_parse(pnut_tz_find("Europe/Warsaw"), &g_tz), 0);
  return 0;
}

static void ct_clean(FAR struct ct_s *t)
{
  char path[160];

  unlink(t->path);
  snprintf(path, sizeof(path), "%s%s", t->path, JOURNAL_TEMP);
  unlink(path);
  snprintf(path, sizeof(path), "%s/data", t->dir);
  rmdir(path);
  rmdir(t->dir);
}

static FAR struct ct_s *ct_new(void)
{
  FAR struct ct_s *t = calloc(1, sizeof(*t));

  assert_non_null(t);
  snprintf(t->dir, sizeof(t->dir), "/tmp/pnut-calstore-%d", getpid());
  snprintf(t->path, sizeof(t->path), "%s/data/events", t->dir);
  ct_clean(t);
  assert_int_equal(calstore_init(&t->s, t->path), 0);
  assert_int_equal(calstore_load(&t->s), 0);
  return t;
}

static void ct_free(FAR struct ct_s *t)
{
  calstore_free(&t->s);
  ct_clean(t);
  free(t);
}

static void ct_reload(FAR struct ct_s *t)
{
  calstore_free(&t->s);
  assert_int_equal(calstore_init(&t->s, t->path), 0);
  assert_int_equal(calstore_load(&t->s), 0);
}

static int64_t ct_at(uint32_t date, int hour, int min)
{
  struct tm tm;

  memset(&tm, 0, sizeof(tm));
  tm.tm_year = DATES_YEAR(date) - 1900;
  tm.tm_mon  = DATES_MONTH(date) - 1;
  tm.tm_mday = DATES_DAY(date);
  tm.tm_hour = hour;
  tm.tm_min  = min;
  return pnut_tz_utc(&g_tz, &tm);
}

/* A weekly event on Tuesdays at 18:00 from 1 Sep, or one that does not
 * repeat
 */

static void ct_event(FAR pnut_calendar_event_t *ev, FAR const char *title,
                     int repeat)
{
  memset(ev, 0, sizeof(*ev));
  strlcpy(ev->title, title, sizeof(ev->title));
  strlcpy(ev->place, "Room 2", sizeof(ev->place));
  strlcpy(ev->zone, "Europe/Warsaw", sizeof(ev->zone));
  ev->start        = ct_at(20260901, 18, 0);
  ev->end          = ev->start + 3600;
  ev->repeat       = repeat;
  ev->has_reminder = true;
  ev->reminder     = -600;
}

static uint64_t ct_add(FAR struct ct_s *t, FAR const char *title,
                       int repeat)
{
  pnut_calendar_event_t ev;

  ct_event(&ev, title, repeat);
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), 0);
  assert_true(ev.id != 0);
  return ev.id;
}

static off_t ct_size(FAR const char *path)
{
  struct stat st;

  return stat(path, &st) == 0 ? st.st_size : -1;
}

/****************************************************************************
 * Name: test_calstore_events
 *
 * Description:
 *   Events saved, changed and deleted, the same after a restart; one
 *   that does not check refused.
 *
 ****************************************************************************/

static void test_calstore_events(void **state)
{
  FAR struct ct_s *t = ct_new();
  FAR const pnut_calendar_event_t *found;
  pnut_calendar_event_t ev;
  uint64_t a;
  uint64_t b;
  int pass;

  a = ct_add(t, "Standup", C_WEEKLY);
  b = ct_add(t, "Dentist", 0);
  assert_int_equal(calstore_count(&t->s), 2);

  memcpy(&ev, calstore_find(&t->s, b), sizeof(ev));
  ev.all_day    = true;
  ev.start_date = 20260924;
  ev.end_date   = 20260925;
  strlcpy(ev.place, "", sizeof(ev.place));
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), 0);

  for (pass = 0; pass < 2; pass++)
    {
      assert_int_equal(calstore_count(&t->s), 2);
      found = calstore_find(&t->s, a);
      assert_non_null(found);
      assert_string_equal(found->title, "Standup");
      assert_string_equal(found->place, "Room 2");
      assert_string_equal(found->zone, "Europe/Warsaw");
      assert_int_equal(found->start, ct_at(20260901, 18, 0));
      assert_int_equal(found->repeat, C_WEEKLY);
      assert_true(found->has_reminder);
      assert_int_equal(found->reminder, -600);
      found = calstore_find(&t->s, b);
      assert_true(found->all_day);
      assert_int_equal(found->start_date, 20260924);
      assert_string_equal(found->place, "");
      assert_int_equal(calstore_at(&t->s, 0)->id, a);
      ct_reload(t);
    }

  assert_int_equal(calstore_delete(&t->s, a), 0);
  assert_int_equal(calstore_delete(&t->s, a), -ENOENT);
  ct_reload(t);
  assert_int_equal(calstore_count(&t->s), 1);
  assert_null(calstore_find(&t->s, a));

  /* What does not check */

  ct_event(&ev, "Backwards", 0);
  ev.end = ev.start - 1;
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), -EINVAL);
  ct_event(&ev, "No such day", 0);
  ev.all_day    = true;
  ev.start_date = 20260931;
  ev.end_date   = 20261001;
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), -EINVAL);
  ev.start_date = 20260930;
  ev.end_date   = 20260930;
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), -EINVAL);
  ct_event(&ev, "Fortnightly", 9);
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), -EINVAL);
  ct_event(&ev, "Bad end", C_WEEKLY);
  ev.until = 20260231;
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), -EINVAL);
  ct_event(&ev, "Bad skip", C_WEEKLY);
  ev.skipped[0]    = 1;
  ev.skipped_count = 1;
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), -EINVAL);
  assert_int_equal(ev.id, 0);
  assert_int_equal(calstore_count(&t->s), 1);

  ct_free(t);
}

/****************************************************************************
 * Name: test_calstore_full
 *
 * Description:
 *   300 events: the 301st is refused, the calendar is full; a change
 *   still saves; a deletion makes room.
 *
 ****************************************************************************/

static void test_calstore_full(void **state)
{
  FAR struct ct_s *t = ct_new();
  pnut_calendar_event_t ev;
  int i;

  for (i = 0; i < CALSTORE_MAX; i++)
    {
      ct_add(t, "Event", 0);
    }

  ct_event(&ev, "One too many", 0);
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), -ENOSPC);

  memcpy(&ev, calstore_find(&t->s, 7), sizeof(ev));
  strlcpy(ev.title, "Changed", sizeof(ev.title));
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), 0);

  /* This and following needs a new event: full */

  ev.repeat = C_WEEKLY;
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), 0);
  ev.start += 3 * 7 * 86400;
  ev.end   += 3 * 7 * 86400;
  assert_int_equal(calstore_change_following(&t->s, 7, 20260922, &ev,
                                             &g_tz), -ENOSPC);
  assert_int_equal(calstore_find(&t->s, 7)->until, 0);

  assert_int_equal(calstore_delete(&t->s, 1), 0);
  ct_add(t, "Room again", 0);
  ct_reload(t);
  assert_int_equal(calstore_count(&t->s), CALSTORE_MAX);
  assert_string_equal(calstore_find(&t->s, 7)->title, "Changed");

  ct_free(t);
}

/****************************************************************************
 * Name: test_calstore_delete_which
 *
 * Description:
 *   Delete only this one: skipped, after a restart too; the last one left
 *   deletes the event; the ninth refused.  Delete this and following: the
 *   event ends before it, or goes from its first.  An event that does not
 *   repeat is deleted either way.
 *
 ****************************************************************************/

static void test_calstore_delete_which(void **state)
{
  FAR struct ct_s *t = ct_new();
  FAR const pnut_calendar_event_t *found;
  pnut_calendar_event_t ev;
  struct calrepeat_occ_s occ;
  uint64_t a;
  int i;

  a = ct_add(t, "Standup", C_WEEKLY);
  assert_int_equal(calstore_delete_one(&t->s, a, 20260915, &g_tz), 0);
  ct_reload(t);
  found = calstore_find(&t->s, a);
  assert_false(calrepeat_on(found, &g_tz, 20260915, &occ));
  assert_true(calrepeat_on(found, &g_tz, 20260922, &occ));

  for (i = 1; i < 8; i++)
    {
      assert_int_equal(calstore_delete_one(&t->s, a,
                                           dates_add(20260915, 7 * i),
                                           &g_tz), 0);
    }

  assert_int_equal(calstore_delete_one(&t->s, a, 20260908, &g_tz),
                   -ENOSPC);

  /* This and following */

  assert_int_equal(calstore_delete_following(&t->s, a, 20261013, &g_tz),
                   0);
  ct_reload(t);
  found = calstore_find(&t->s, a);
  assert_int_equal(found->until, 20261012);
  assert_false(calrepeat_on(found, &g_tz, 20261103, &occ));
  assert_int_equal(calstore_delete_following(&t->s, a, 20260901, &g_tz),
                   0);
  assert_null(calstore_find(&t->s, a));

  /* The last one left */

  ct_event(&ev, "Twice", C_WEEKLY);
  ev.until = 20260908;
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), 0);
  assert_int_equal(calstore_delete_one(&t->s, ev.id, 20260901, &g_tz), 0);
  assert_non_null(calstore_find(&t->s, ev.id));
  assert_int_equal(calstore_delete_one(&t->s, ev.id, 20260908, &g_tz), 0);
  assert_null(calstore_find(&t->s, ev.id));

  /* Not repeating */

  a = ct_add(t, "Once", 0);
  assert_int_equal(calstore_delete_one(&t->s, a, 20260901, &g_tz), 0);
  assert_null(calstore_find(&t->s, a));
  a = ct_add(t, "Once more", 0);
  assert_int_equal(calstore_delete_following(&t->s, a, 20260901, &g_tz),
                   0);
  assert_null(calstore_find(&t->s, a));
  assert_int_equal(calstore_delete_one(&t->s, a, 20260901, &g_tz),
                   -ENOENT);

  ct_free(t);
}

/****************************************************************************
 * Name: test_calstore_change_which
 *
 * Description:
 *   Change this and following: two events, written together, the old
 *   ending before the occurrence and the new from it; from the first, all
 *   of them.  Change all of them: the series moved as the occurrence was.
 *
 ****************************************************************************/

static void test_calstore_change_which(void **state)
{
  FAR struct ct_s *t = ct_new();
  FAR const pnut_calendar_event_t *found;
  pnut_calendar_event_t ev;
  struct calrepeat_occ_s occ[4];
  uint64_t a;

  a = ct_add(t, "Standup", C_WEEKLY);
  memcpy(&ev, calstore_find(&t->s, a), sizeof(ev));
  ev.start = ct_at(20260922, 19, 0);
  ev.end   = ev.start + 1800;
  strlcpy(ev.title, "Standup, later", sizeof(ev.title));
  assert_int_equal(calstore_change_following(&t->s, a, 20260922, &ev,
                                             &g_tz), 0);
  assert_true(ev.id != a && ev.id != 0);

  ct_reload(t);
  assert_int_equal(calstore_count(&t->s), 2);
  assert_int_equal(calstore_find(&t->s, a)->until, 20260921);
  found = calstore_find(&t->s, ev.id);
  assert_string_equal(found->title, "Standup, later");
  assert_int_equal(found->start, ct_at(20260922, 19, 0));

  assert_int_equal(calrepeat_day(calstore_at(&t->s, 0),
                                 calstore_count(&t->s), &g_tz, 20260915,
                                 occ, 4), 1);
  assert_int_equal(occ[0].id, a);
  assert_int_equal(calrepeat_day(calstore_at(&t->s, 0),
                                 calstore_count(&t->s), &g_tz, 20260929,
                                 occ, 4), 1);
  assert_int_equal(occ[0].id, ev.id);
  assert_int_equal(occ[0].start, ct_at(20260929, 19, 0));

  /* From its first: all of them */

  memcpy(&ev, calstore_find(&t->s, a), sizeof(ev));
  strlcpy(ev.title, "Standup, renamed", sizeof(ev.title));
  assert_int_equal(calstore_change_following(&t->s, a, 20260901, &ev,
                                             &g_tz), 0);
  assert_int_equal(ev.id, a);
  assert_int_equal(calstore_count(&t->s), 2);
  assert_string_equal(calstore_find(&t->s, a)->title, "Standup, renamed");

  /* All of them: the occurrence of 8 Sep to Wednesday at 08:30 */

  memcpy(&ev, calstore_find(&t->s, a), sizeof(ev));
  ev.start = ct_at(20260909, 8, 30);
  ev.end   = ev.start + 3600;
  assert_int_equal(calstore_change_all(&t->s, a, 20260908, &ev, &g_tz),
                   0);
  assert_int_equal(ev.id, a);
  ct_reload(t);
  found = calstore_find(&t->s, a);
  assert_int_equal(found->start, ct_at(20260902, 8, 30));
  assert_int_equal(found->until, 20260922);

  assert_int_equal(calstore_change_all(&t->s, 99, 20260908, &ev, &g_tz),
                   -ENOENT);

  /* Nothing left of the old one before the change: it goes */

  ct_event(&ev, "Skipped twice", C_WEEKLY);
  ev.skipped[0]    = 20260901;
  ev.skipped[1]    = 20260908;
  ev.skipped_count = 2;
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), 0);
  a = ev.id;
  ev.start = ct_at(20260915, 9, 0);
  ev.end   = ev.start + 3600;
  assert_int_equal(calstore_change_following(&t->s, a, 20260915, &ev,
                                             &g_tz), 0);
  assert_null(calstore_find(&t->s, a));
  assert_int_equal(calstore_find(&t->s, ev.id)->start,
                   ct_at(20260915, 9, 0));
  assert_int_equal(calstore_find(&t->s, ev.id)->skipped_count, 0);

  ct_free(t);
}

/* Every event kept has an occurrence */

static void ct_all_occur(FAR struct ct_s *t)
{
  uint32_t i;

  for (i = 0; i < calstore_count(&t->s); i++)
    {
      assert_true(calrepeat_any(calstore_at(&t->s, i), &g_tz));
    }
}

/* The event with an id, given a new start at 18:00 for its form */

static void ct_form(FAR struct ct_s *t, uint64_t id, uint32_t date,
                    int repeat, FAR pnut_calendar_event_t *ev)
{
  memcpy(ev, calstore_find(&t->s, id), sizeof(*ev));
  ev->repeat = repeat;
  ev->start  = ct_at(date, 18, 0);
  ev->end    = ev->start + 3600;
}

/****************************************************************************
 * Name: test_calstore_none_left
 *
 * Description:
 *   No event is kept with no occurrence.  One changed to Never keeps no
 *   end date or skipped dates, so it moves to any day, after a restart
 *   too, and repeats from there with no end when changed back.  A series
 *   or its tail moved past its end date moves the end date as well.  A
 *   change that would leave none is refused and writes nothing.
 *
 ****************************************************************************/

static void test_calstore_none_left(void **state)
{
  FAR struct ct_s *t = ct_new();
  FAR const pnut_calendar_event_t *found;
  pnut_calendar_event_t ev;
  struct calrepeat_occ_s occ;
  uint64_t a;
  uint64_t b;

  /* Daily from 1 Sep, deleted from 10 Sep; all of them to Never */

  a = ct_add(t, "Standup", C_DAILY);
  assert_int_equal(calstore_delete_following(&t->s, a, 20260910, &g_tz),
                   0);
  ct_form(t, a, 20260905, C_NEVER, &ev);
  assert_int_equal(calstore_change_all(&t->s, a, 20260905, &ev, &g_tz),
                   0);
  ct_reload(t);
  found = calstore_find(&t->s, a);
  assert_int_equal(found->repeat, C_NEVER);
  assert_int_equal(found->until, 0);

  /* Moved past the old end date */

  ct_form(t, a, 20260920, C_NEVER, &ev);
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), 0);
  ct_reload(t);
  assert_true(calrepeat_on(calstore_find(&t->s, a), &g_tz, 20260920,
                           &occ));
  ct_all_occur(t);
  assert_int_equal(calstore_delete(&t->s, a), 0);

  /* Daily from 1 Sep, 7 Sep deleted; all of them to Never, moved there */

  a = ct_add(t, "Standup", C_DAILY);
  assert_int_equal(calstore_delete_one(&t->s, a, 20260907, &g_tz), 0);
  ct_form(t, a, 20260905, C_NEVER, &ev);
  assert_int_equal(calstore_change_all(&t->s, a, 20260905, &ev, &g_tz),
                   0);
  assert_int_equal(calstore_find(&t->s, a)->skipped_count, 0);
  ct_form(t, a, 20260907, C_NEVER, &ev);
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), 0);
  assert_true(calrepeat_on(calstore_find(&t->s, a), &g_tz, 20260907,
                           &occ));
  ct_all_occur(t);
  assert_int_equal(calstore_delete(&t->s, a), 0);

  /* A form saved straight to Never drops them too: back to daily, it has
   * no end
   */

  a = ct_add(t, "Standup", C_DAILY);
  assert_int_equal(calstore_delete_following(&t->s, a, 20260910, &g_tz),
                   0);
  assert_int_equal(calstore_delete_one(&t->s, a, 20260903, &g_tz), 0);
  ct_form(t, a, 20260901, C_NEVER, &ev);
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), 0);
  assert_int_equal(ev.until, 0);
  assert_int_equal(ev.skipped_count, 0);
  ct_reload(t);
  found = calstore_find(&t->s, a);
  assert_int_equal(found->until, 0);
  assert_int_equal(found->skipped_count, 0);
  ct_form(t, a, 20260920, C_DAILY, &ev);
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), 0);
  assert_true(calrepeat_on(calstore_find(&t->s, a), &g_tz, 20261020,
                           &occ));
  assert_int_equal(calstore_delete(&t->s, a), 0);

  /* Daily to 9 Sep; all of them to weekly, 5 Sep moved to 15 Sep: from
   * 11 Sep to 19 Sep
   */

  a = ct_add(t, "Standup", C_DAILY);
  assert_int_equal(calstore_delete_following(&t->s, a, 20260910, &g_tz),
                   0);
  ct_form(t, a, 20260915, C_WEEKLY, &ev);
  assert_int_equal(calstore_change_all(&t->s, a, 20260905, &ev, &g_tz),
                   0);
  ct_reload(t);
  found = calstore_find(&t->s, a);
  assert_int_equal(found->start, ct_at(20260911, 18, 0));
  assert_int_equal(found->until, 20260919);
  assert_true(calrepeat_on(found, &g_tz, 20260918, &occ));
  ct_all_occur(t);
  assert_int_equal(calstore_delete(&t->s, a), 0);

  /* Daily to 19 Sep; this and following from 10 Sep moved to 25 Sep:
   * the new one to 4 Oct
   */

  a = ct_add(t, "Standup", C_DAILY);
  assert_int_equal(calstore_delete_following(&t->s, a, 20260920, &g_tz),
                   0);
  ct_form(t, a, 20260925, C_DAILY, &ev);
  assert_int_equal(calstore_change_following(&t->s, a, 20260910, &ev,
                                             &g_tz), 0);
  b = ev.id;
  ct_reload(t);
  assert_int_equal(calstore_find(&t->s, a)->until, 20260909);
  found = calstore_find(&t->s, b);
  assert_int_equal(found->until, 20261004);
  assert_true(calrepeat_on(found, &g_tz, 20260925, &occ));
  assert_true(calrepeat_on(found, &g_tz, 20261004, &occ));
  assert_false(calrepeat_on(found, &g_tz, 20261005, &occ));

  /* ... and from 5 Sep, to Never */

  ct_form(t, a, 20260906, C_NEVER, &ev);
  assert_int_equal(calstore_change_following(&t->s, a, 20260905, &ev,
                                             &g_tz), 0);
  found = calstore_find(&t->s, ev.id);
  assert_int_equal(found->until, 0);
  assert_true(calrepeat_on(found, &g_tz, 20260906, &occ));
  ct_all_occur(t);
  assert_int_equal(calstore_count(&t->s), 3);

  /* What would leave none: refused, nothing written */

  ct_event(&ev, "Ended before", C_WEEKLY);
  ev.until = 20260831;
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), -EINVAL);
  ct_event(&ev, "All skipped", C_WEEKLY);
  ev.until         = 20260908;
  ev.skipped[0]    = 20260901;
  ev.skipped[1]    = 20260908;
  ev.skipped_count = 2;
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), -EINVAL);
  assert_int_equal(calstore_count(&t->s), 3);

  /* Weekdays from Fri 4 Sep to 4 Sep, moved to Saturday */

  ct_event(&ev, "Fridays", C_WEEKDAYS);
  ev.start = ct_at(20260904, 18, 0);
  ev.end   = ev.start + 3600;
  ev.until = 20260904;
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), 0);
  a = ev.id;
  ct_form(t, a, 20260905, C_WEEKDAYS, &ev);
  assert_int_equal(calstore_change_all(&t->s, a, 20260904, &ev, &g_tz),
                   -EINVAL);
  assert_int_equal(calstore_find(&t->s, a)->start, ct_at(20260904, 18, 0));

  /* Weekdays from Tue 1 Sep to Fri 4 Sep, from 4 Sep moved to Saturday */

  ct_event(&ev, "Weekdays", C_WEEKDAYS);
  ev.until = 20260904;
  assert_int_equal(calstore_save(&t->s, &ev, &g_tz), 0);
  a = ev.id;
  ct_form(t, a, 20260905, C_WEEKDAYS, &ev);
  assert_int_equal(calstore_change_following(&t->s, a, 20260904, &ev,
                                             &g_tz), -EINVAL);
  assert_int_equal(calstore_find(&t->s, a)->until, 20260904);
  assert_int_equal(calstore_count(&t->s), 5);
  ct_reload(t);
  assert_int_equal(calstore_count(&t->s), 5);
  ct_all_occur(t);

  ct_free(t);
}

/****************************************************************************
 * Name: test_calstore_compact
 *
 * Description:
 *   An event changed again and again: the file is compacted after a
 *   change once half of it is stale, and stays small.
 *
 ****************************************************************************/

static void test_calstore_compact(void **state)
{
  FAR struct ct_s *t = ct_new();
  pnut_calendar_event_t ev;
  uint64_t a;
  int i;

  a = ct_add(t, "Standup", C_WEEKLY);
  ct_add(t, "Dentist", 0);
  for (i = 0; i < 200; i++)
    {
      memcpy(&ev, calstore_find(&t->s, a), sizeof(ev));
      snprintf(ev.title, sizeof(ev.title), "Standup %d", i);
      assert_int_equal(calstore_save(&t->s, &ev, &g_tz), 0);
      assert_true(ct_size(t->path) < 2 * JOURNAL_COMPACT_MIN + 512);
    }

  assert_int_equal(t->s.compacted, 0);
  ct_reload(t);
  assert_int_equal(calstore_count(&t->s), 2);
  assert_string_equal(calstore_find(&t->s, a)->title, "Standup 199");

  ct_free(t);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_calstore_events),
    cmocka_unit_test(test_calstore_full),
    cmocka_unit_test(test_calstore_delete_which),
    cmocka_unit_test(test_calstore_change_which),
    cmocka_unit_test(test_calstore_none_left),
    cmocka_unit_test(test_calstore_compact),
  };

  return cmocka_run_group_tests_name("calstore", tests, ct_setup, NULL);
}

/****************************************************************************
 * pnut-os/tests/unit/test_remalert.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Reminders' due alerts (remalert.c): when each goes off, the alarm Time
 * is handed, and the nearest 32 planned.  Made-up reminders; the phone in
 * Warsaw, Tue 22 Sep 2026, 14:07.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cmocka.h>

#include "dates.h"
#include "remalert.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOW    1790078820         /* 2026-09-22 14:07 in Warsaw */
#define SEP22  1790028000         /* 2026-09-22 00:00 in Warsaw */
#define RULE   "CET-1CEST,M3.5.0,M10.5.0/3"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_path[] = "/tmp/pnut-remalert-XXXXXX";
static struct pnut_tz_s g_tz;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void reminder(FAR pnut_reminder_t *r, uint32_t date, int minute)
{
  memset(r, 0, sizeof(*r));
  strcpy(r->title, "Water the plants");
  r->id = 7;
  r->list = 1;
  r->due_date = date;
  r->has_due_time = minute >= 0;
  r->due_time = minute >= 0 ? minute : 0;
}

static int setup(void **state)
{
  int fd;

  strcpy(g_path, "/tmp/pnut-remalert-XXXXXX");
  fd = mkstemp(g_path);
  assert_true(fd >= 0);
  close(fd);
  unlink(g_path);
  assert_int_equal(pnut_tz_parse(RULE, &g_tz), 0);
  return 0;
}

static int teardown(void **state)
{
  unlink(g_path);
  return 0;
}

/****************************************************************************
 * Name: test_remalert_fires
 *
 * Description:
 *   A due time in the zone; a day's at 09:00; a snooze to come first;
 *   none done, nor with no due date.
 ****************************************************************************/

static void test_remalert_fires(void **state)
{
  pnut_reminder_t r;

  reminder(&r, 20260922, 16 * 60);
  assert_int_equal(remalert_fires(&r, &g_tz, NOW), SEP22 + 16 * 3600);
  reminder(&r, 20260923, -1);
  assert_int_equal(remalert_fires(&r, &g_tz, NOW),
                   SEP22 + 86400 + 9 * 3600);
  r.snoozed = NOW + 600;
  assert_int_equal(remalert_fires(&r, &g_tz, NOW), NOW + 600);
  r.snoozed = NOW - 600;              /* Over: its due time again */
  assert_int_equal(remalert_fires(&r, &g_tz, NOW),
                   SEP22 + 86400 + 9 * 3600);
  r.completed = NOW;
  assert_int_equal(remalert_fires(&r, &g_tz, NOW), 0);
  reminder(&r, 0, -1);
  assert_int_equal(remalert_fires(&r, &g_tz, NOW), 0);

  /* Winter's: 26 Oct after the clocks went back, an hour more east */

  reminder(&r, 20261026, 9 * 60);
  assert_int_equal(remalert_fires(&r, &g_tz, NOW),
                   SEP22 + 34 * 86400 + 3600 + 9 * 3600);
}

/****************************************************************************
 * Name: test_remalert_alarm
 *
 * Description:
 *   A reminder's alarm: a notify alarm of its id, its title the label, on
 *   the "due" channel, a wall time on its day (09:00 without a time), or
 *   once snoozed the instant; and one the same as Time holds it.
 ****************************************************************************/

static void test_remalert_alarm(void **state)
{
  pnut_reminder_t r;
  pnut_alarm_t a;
  pnut_alarm_t b;

  reminder(&r, 20260923, -1);
  remalert_alarm(&r, NOW, &a);
  assert_int_equal(a.id, 7);
  assert_true(a.on);
  assert_int_equal(a.kind, PNUT_ALARM_KIND_NOTIFY);
  assert_string_equal(a.label, "Water the plants");
  assert_string_equal(a.channel, "due");
  assert_int_equal(a.at, 0);
  assert_int_equal(a.date, 20260923);
  assert_int_equal(a.minute, 9 * 60);
  assert_int_equal(a.days, 0);

  b = a;
  b.next = SEP22 + 86400 + 9 * 3600;    /* Time's own fields */
  b.rang = 1;
  assert_true(remalert_same(&b, &a));
  strcpy(b.label, "Water the cactus");
  assert_false(remalert_same(&b, &a));

  r.snoozed = NOW + 3600;
  remalert_alarm(&r, NOW, &b);
  assert_int_equal(b.at, NOW + 3600);
  assert_int_equal(b.date, 0);
  assert_int_equal(b.minute, 0);
  assert_false(remalert_same(&b, &a));
}

/****************************************************************************
 * Name: test_remalert_plan
 *
 * Description:
 *   Of 40 due reminders, a done one, a past one and one with no due date,
 *   the 32 still to go off soonest, earliest first, two at the same time
 *   by id.
 ****************************************************************************/

static void test_remalert_plan(void **state)
{
  pnut_alarm_t out[REMALERT_SLOTS];
  struct remstore_s s;
  pnut_reminder_t r;
  size_t n;
  int i;

  assert_int_equal(remstore_init(&s, g_path), 0);
  assert_int_equal(remstore_load(&s), 0);
  for (i = 0; i < 40; i++)
    {
      reminder(&r, dates_add(20260923, 40 - i), 10 * 60);
      r.id = 0;
      assert_int_equal(remstore_save(&s, &r), 0);   /* Ids 1 to 40 */
    }

  reminder(&r, 20260922, 13 * 60);                  /* Past: 41 */
  r.id = 0;
  assert_int_equal(remstore_save(&s, &r), 0);
  reminder(&r, 20260923, 8 * 60);                   /* Done: 42 */
  r.id = 0;
  r.completed = NOW;
  assert_int_equal(remstore_save(&s, &r), 0);
  reminder(&r, 0, -1);                              /* None: 43 */
  r.id = 0;
  assert_int_equal(remstore_save(&s, &r), 0);
  reminder(&r, 20260924, 10 * 60);                  /* With 40: 44 */
  r.id = 0;
  assert_int_equal(remstore_save(&s, &r), 0);

  n = remalert_plan(&s, &g_tz, NOW, out, REMALERT_SLOTS);
  assert_int_equal(n, 32);
  assert_int_equal(out[0].id, 40);
  assert_int_equal(out[0].date, 20260924);
  assert_int_equal(out[1].id, 44);
  assert_int_equal(out[2].id, 39);
  assert_int_equal(out[31].id, 10);

  n = remalert_plan(&s, &g_tz, NOW, out, 3);
  assert_int_equal(n, 3);
  assert_int_equal(out[2].id, 39);
  remstore_free(&s);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_remalert_fires, setup, teardown),
    cmocka_unit_test_setup_teardown(test_remalert_alarm, setup, teardown),
    cmocka_unit_test_setup_teardown(test_remalert_plan, setup, teardown),
  };

  return cmocka_run_group_tests_name("remalert", tests, NULL, NULL);
}

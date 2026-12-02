/****************************************************************************
 * pnut-os/tests/unit/test_remparse.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Reminders' quick add (reminders.md, R5, choice 2a): English words,
 * numbers and dates read from one line, the rest its title.  Read on
 * Monday 21 Sep 2026 at 10:00.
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

#include <cmocka.h>

#include "remparse.h"
#include "remstore.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define P_DATE  REMPARSE_DATE
#define P_TIME  REMPARSE_TIME
#define P_PRIO  REMPARSE_PRIORITY
#define P_NONE  (-1)              /* No time */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A line read: what was read, the title, the date and the time */

static void p_check(FAR const char *line, int read, FAR const char *title,
                    uint32_t date, int minute)
{
  struct remparse_now_s now;
  pnut_reminder_t r;

  now.today       = 20260921;
  now.minute      = 10 * 60;
  now.month_first = false;

  memset(&r, 0, sizeof(r));
  r.list = 7;
  assert_int_equal(remparse(line, &now, &r), read);
  assert_string_equal(r.title, title);
  assert_int_equal(r.due_date, date);
  assert_int_equal(r.has_due_time, minute != P_NONE);
  assert_int_equal(r.due_time, minute != P_NONE ? minute : 0);
  assert_int_equal(r.priority, read >= 0 && (read & P_PRIO) ?
                   REMSTORE_HIGH : 0);
  assert_int_equal(r.list, 7);
}

/****************************************************************************
 * Name: test_remparse_words
 *
 * Description:
 *   today, tomorrow, next week, weekdays (the next after today, a
 *   Monday read on a Monday a week on), with at, on, by.
 *
 ****************************************************************************/

static void test_remparse_words(void **state)
{
  p_check("Buy milk tomorrow 6pm !", P_DATE | P_TIME | P_PRIO, "Buy milk",
          20260922, 18 * 60);
  p_check("Call Ada today", P_DATE, "Call Ada", 20260921, P_NONE);
  p_check("TOMORROW Call Ada", P_DATE, "Call Ada", 20260922, P_NONE);
  p_check("Plan the trip next week", P_DATE, "Plan the trip", 20260928,
          P_NONE);
  p_check("Gym monday", P_DATE, "Gym", 20260928, P_NONE);
  p_check("Gym Tue", P_DATE, "Gym", 20260922, P_NONE);
  p_check("Gym next Friday", P_DATE, "Gym", 20260925, P_NONE);
  p_check("Call bank on thursday", P_DATE, "Call bank", 20260924, P_NONE);
  p_check("Taxes by fri", P_DATE, "Taxes", 20260925, P_NONE);
  p_check("Meet Ada at the cafe tomorrow", P_DATE,
          "Meet Ada at the cafe", 20260922, P_NONE);
  p_check("Call mum, tomorrow", P_DATE, "Call mum", 20260922, P_NONE);
}

/****************************************************************************
 * Name: test_remparse_dates
 *
 * Description:
 *   Dates in any form; one without a year the next to come, today
 *   included; 29 Feb in the next leap year; the month first where the
 *   region writes it so.
 *
 ****************************************************************************/

static void test_remparse_dates(void **state)
{
  struct remparse_now_s now;
  pnut_reminder_t r;

  p_check("Dentist 23.9", P_DATE, "Dentist", 20260923, P_NONE);
  p_check("Dentist 23.9.", P_DATE, "Dentist", 20260923, P_NONE);
  p_check("Dentist 23.09.2027", P_DATE, "Dentist", 20270923, P_NONE);
  p_check("Dentist 23/9", P_DATE, "Dentist", 20260923, P_NONE);
  p_check("Dentist 23/9/27", P_DATE, "Dentist", 20270923, P_NONE);
  p_check("Dentist 2027-09-23", P_DATE, "Dentist", 20270923, P_NONE);
  p_check("Dentist 23 Sep", P_DATE, "Dentist", 20260923, P_NONE);
  p_check("Dentist on 23rd September", P_DATE, "Dentist", 20260923,
          P_NONE);
  p_check("Dentist Sep 23", P_DATE, "Dentist", 20260923, P_NONE);
  p_check("Dentist Sept. 23, 2027", P_DATE, "Dentist", 20270923, P_NONE);
  p_check("Dentist 23 Sep 2027", P_DATE, "Dentist", 20270923, P_NONE);
  p_check("Party 1.3", P_DATE, "Party", 20270301, P_NONE);
  p_check("Party 21.9", P_DATE, "Party", 20260921, P_NONE);
  p_check("Leap day 29.2", P_DATE, "Leap day", 20280229, P_NONE);

  now.today       = 20260921;
  now.minute      = 600;
  now.month_first = true;
  memset(&r, 0, sizeof(r));
  assert_int_equal(remparse("Dentist 9/23", &now, &r), P_DATE);
  assert_int_equal(r.due_date, 20260923);
  assert_string_equal(r.title, "Dentist");
}

/****************************************************************************
 * Name: test_remparse_times
 *
 * Description:
 *   Times in 24 and 12 hours; 12am midnight and 12pm noon; one with no
 *   date today, or tomorrow once past; with a date, that date.
 *
 ****************************************************************************/

static void test_remparse_times(void **state)
{
  p_check("Standup 18:00", P_TIME, "Standup", 20260921, 18 * 60);
  p_check("Standup at 6:30", P_TIME, "Standup", 20260922, 6 * 60 + 30);
  p_check("Lunch 12pm", P_TIME, "Lunch", 20260921, 12 * 60);
  p_check("Feed the cat 12am", P_TIME, "Feed the cat", 20260922, 0);
  p_check("Call 9am", P_TIME, "Call", 20260922, 9 * 60);
  p_check("Call 9:30 am", P_TIME, "Call", 20260922, 9 * 60 + 30);
  p_check("Call 6 PM", P_TIME, "Call", 20260921, 18 * 60);
  p_check("Call 6.30pm", P_TIME, "Call", 20260921, 18 * 60 + 30);
  p_check("Call at 10:00", P_TIME, "Call", 20260922, 10 * 60);
  p_check("Dentist 23.9 at 18:00", P_DATE | P_TIME, "Dentist", 20260923,
          18 * 60);
  p_check("Dentist today 9am", P_DATE | P_TIME, "Dentist", 20260921,
          9 * 60);
}

/****************************************************************************
 * Name: test_remparse_title
 *
 * Description:
 *   What is not read stays in the title: words that hold a weekday or a
 *   month, a month without a day, a number with a unit, dates and times
 *   that are none, a second date, "!" on a word.  The title cut at a
 *   whole character.  A line with no title left.
 *
 ****************************************************************************/

static void test_remparse_title(void **state)
{
  struct remparse_now_s now;
  pnut_reminder_t r;

  p_check("Get money", 0, "Get money", 0, P_NONE);
  p_check("Buy sunscreen", 0, "Buy sunscreen", 0, P_NONE);
  p_check("Buy sun cream", 0, "Buy sun cream", 0, P_NONE);
  p_check("Call May", 0, "Call May", 0, P_NONE);
  p_check("Buy 2.5 kg flour", 0, "Buy 2.5 kg flour", 0, P_NONE);
  p_check("Notes 31.2", 0, "Notes 31.2", 0, P_NONE);
  p_check("Alarm 25:00", 0, "Alarm 25:00", 0, P_NONE);
  p_check("Next steps", 0, "Next steps", 0, P_NONE);
  p_check("Pay rent!", 0, "Pay rent!", 0, P_NONE);
  p_check("Pay rent !!", P_PRIO, "Pay rent", 0, P_NONE);
  p_check("Pay rent tomorrow 23.9", P_DATE, "Pay rent 23.9", 20260922,
          P_NONE);
  p_check("  Spaces   between  ", 0, "Spaces between", 0, P_NONE);

  /* 68 bytes, a letter of two across the 64th: cut before it */

  p_check("Return the books to the library on Kr\xc3\xb3lewska street "
          "and see \xc5\x81\xc3\xb3" "d\xc5\xba", 0,
          "Return the books to the library on Kr\xc3\xb3lewska street "
          "and see \xc5\x81", 0, P_NONE);

  p_check("tomorrow 6pm", -ENODATA, "", 20260922, 18 * 60);
  p_check("", -ENODATA, "", 0, P_NONE);

  now.today       = 20260921;
  now.minute      = 600;
  now.month_first = false;
  memset(&r, 0, sizeof(r));
  assert_int_equal(remparse("!", &now, &r), -ENODATA);
  assert_int_equal(r.priority, REMSTORE_HIGH);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_remparse_words),
    cmocka_unit_test(test_remparse_dates),
    cmocka_unit_test(test_remparse_times),
    cmocka_unit_test(test_remparse_title),
  };

  return cmocka_run_group_tests_name("remparse", tests, NULL, NULL);
}

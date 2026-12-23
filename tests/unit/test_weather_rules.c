/****************************************************************************
 * pnut-os/tests/unit/test_weather_rules.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What a forecast says (weather_rules.c): every code's icon and kind; how
 * old it is and when it is due; now, the next change, tonight, windows of
 * hours and days, from the made-up forecast (weather_fixture.h), whose
 * Friday starts at FIX_DAY there; the sun near the poles; the clocks'
 * change.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <cmocka.h>

#include <pnut/tz.h>

#include "weather_fixture.h"
#include "weather_rules.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* An hour of Friday there, and of the days after */

#define HOUR(h)  (FIX_DAY + (int64_t)(h) * 3600)
#define SAT(h)   HOUR(24 + (h))

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct icon_s
{
  uint8_t code;
  uint8_t kind;
  FAR const char *day;
  FAR const char *night;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct weather_s g_w;

/* The design's table, and 97, which the service documents too */

static const struct icon_s g_icons[] =
{
  { 0, WEATHER_DRY, "wx-clear-day", "wx-clear-night" },
  { 1, WEATHER_DRY, "wx-clear-day", "wx-clear-night" },
  { 2, WEATHER_DRY, "wx-partly-day", "wx-partly-night" },
  { 3, WEATHER_DRY, "wx-cloudy", "wx-cloudy" },
  { 45, WEATHER_DRY, "wx-fog", "wx-fog" },
  { 48, WEATHER_DRY, "wx-fog", "wx-fog" },
  { 51, WEATHER_DRIZZLE, "wx-drizzle", "wx-drizzle" },
  { 53, WEATHER_DRIZZLE, "wx-drizzle", "wx-drizzle" },
  { 55, WEATHER_DRIZZLE, "wx-drizzle", "wx-drizzle" },
  { 56, WEATHER_FREEZING, "wx-freezing", "wx-freezing" },
  { 57, WEATHER_FREEZING, "wx-freezing", "wx-freezing" },
  { 61, WEATHER_RAIN, "wx-rain", "wx-rain" },
  { 63, WEATHER_RAIN, "wx-rain", "wx-rain" },
  { 65, WEATHER_RAIN, "wx-rain", "wx-rain" },
  { 66, WEATHER_FREEZING, "wx-freezing", "wx-freezing" },
  { 67, WEATHER_FREEZING, "wx-freezing", "wx-freezing" },
  { 71, WEATHER_SNOW, "wx-snow", "wx-snow" },
  { 73, WEATHER_SNOW, "wx-snow", "wx-snow" },
  { 75, WEATHER_SNOW, "wx-snow", "wx-snow" },
  { 77, WEATHER_SNOW, "wx-snow", "wx-snow" },
  { 80, WEATHER_SHOWERS, "wx-showers-day", "wx-showers-night" },
  { 81, WEATHER_SHOWERS, "wx-showers-day", "wx-showers-night" },
  { 82, WEATHER_SHOWERS, "wx-showers-day", "wx-showers-night" },
  { 85, WEATHER_SNOW, "wx-snow", "wx-snow" },
  { 86, WEATHER_SNOW, "wx-snow", "wx-snow" },
  { 95, WEATHER_THUNDER, "wx-thunder", "wx-thunder" },
  { 96, WEATHER_THUNDER, "wx-thunder", "wx-thunder" },
  { 97, WEATHER_THUNDER, "wx-thunder", "wx-thunder" },
  { 99, WEATHER_THUNDER, "wx-thunder", "wx-thunder" }
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int setup(void **state)
{
  fix_weather(&g_w);
  return 0;
}

/* Hours from to to of code, each with rain */

static void hours(int from, int to, uint8_t code, uint16_t rain)
{
  for (; from < to; from++)
    {
      g_w.hours[from].code = code;
      g_w.hours[from].rain = rain;
    }
}

static void check_change(int64_t now, int change, int kind, int64_t at)
{
  struct weather_change_s c;

  weather_change(&g_w, now, &c);
  assert_int_equal(c.change, change);
  assert_int_equal(c.kind, kind);
  assert_int_equal(c.at, at);
}

/****************************************************************************
 * Name: test_rules_icons
 *
 * Description:
 *   Every code there can be: those of the table by day and by night, any
 *   other unknown, and dry.
 ****************************************************************************/

static void test_rules_icons(void **state)
{
  FAR const struct icon_s *want;
  size_t i;
  int code;

  for (code = 0; code < 256; code++)
    {
      want = NULL;
      for (i = 0; i < sizeof(g_icons) / sizeof(g_icons[0]); i++)
        {
          if (g_icons[i].code == code)
            {
              want = &g_icons[i];
            }
        }

      assert_string_equal(weather_icon(code, true),
                          want != NULL ? want->day : "wx-unknown");
      assert_string_equal(weather_icon(code, false),
                          want != NULL ? want->night : "wx-unknown");
      assert_int_equal(weather_kind(code),
                       want != NULL ? want->kind : WEATHER_DRY);
      assert_in_range(weather_strength(code), 0, 2);
    }

  assert_true(weather_strength(65) > weather_strength(63));
  assert_true(weather_strength(63) > weather_strength(61));
  assert_true(weather_strength(67) > weather_strength(66));
  assert_true(weather_strength(86) > weather_strength(85));
}

/****************************************************************************
 * Name: test_rules_age
 *
 * Description:
 *   As it is up to 12 h, old up to 48 h, its days alone after that, none
 *   once the last of them has passed, or with no forecast.
 ****************************************************************************/

static void test_rules_age(void **state)
{
  assert_int_equal(weather_age(NULL, FIX_NOW), WEATHER_AGE_NONE);
  assert_int_equal(weather_age(&g_w, FIX_NOW), WEATHER_AGE_NEW);
  assert_int_equal(weather_age(&g_w, FIX_NOW + 12 * 3600),
                   WEATHER_AGE_NEW);
  assert_int_equal(weather_age(&g_w, FIX_NOW + 12 * 3600 + 1),
                   WEATHER_AGE_OLD);
  assert_int_equal(weather_age(&g_w, FIX_START + 48 * 3600 - 1),
                   WEATHER_AGE_OLD);
  assert_int_equal(weather_age(&g_w, FIX_START + 48 * 3600),
                   WEATHER_AGE_DAYS);
  assert_int_equal(weather_age(&g_w, FIX_NOW + 48 * 3600 + 1),
                   WEATHER_AGE_DAYS);
  assert_int_equal(weather_age(&g_w, HOUR(240) - 1), WEATHER_AGE_DAYS);
  assert_int_equal(weather_age(&g_w, HOUR(240)), WEATHER_AGE_NONE);

  /* The hours' own end does not wait for the fetch's 48 h */

  g_w.fetched = FIX_START + 3599;
  assert_int_equal(weather_age(&g_w, FIX_START + 48 * 3600),
                   WEATHER_AGE_DAYS);
  g_w.fetched = FIX_START - 7200;
  assert_int_equal(weather_age(&g_w, FIX_START + 46 * 3600 + 1),
                   WEATHER_AGE_DAYS);
}

/****************************************************************************
 * Name: test_rules_due
 *
 * Description:
 *   Due with none, past an hour, or from the clock's future; not within
 *   the hour, nor ever while the clock is not set.
 ****************************************************************************/

static void test_rules_due(void **state)
{
  assert_true(weather_due(NULL, FIX_NOW));
  assert_false(weather_due(&g_w, FIX_NOW));
  assert_false(weather_due(&g_w, FIX_NOW + 3600));
  assert_true(weather_due(&g_w, FIX_NOW + 3601));
  assert_false(weather_due(&g_w, FIX_NOW - 7200));
  assert_true(weather_due(&g_w, FIX_NOW - 7201));
  assert_false(weather_due(NULL, 0));
  assert_false(weather_due(&g_w, 0));
}

/****************************************************************************
 * Name: test_rules_today
 *
 * Description:
 *   The place's date, not UTC's, and its day of the forecast; a clock a
 *   little behind at midnight is the first day still, one far behind has
 *   none.
 ****************************************************************************/

static void test_rules_today(void **state)
{
  assert_int_equal(weather_date(&g_w, FIX_NOW), 20261218);
  assert_int_equal(weather_date(&g_w, SAT(0) - 1), 20261218);
  assert_int_equal(weather_date(&g_w, SAT(0)), 20261219);
  assert_int_equal(weather_today(&g_w, FIX_NOW), 0);
  assert_int_equal(weather_today(&g_w, SAT(0)), 1);
  assert_int_equal(weather_today(&g_w, HOUR(240) - 1), 9);
  assert_int_equal(weather_today(&g_w, HOUR(240)), -1);
  assert_int_equal(weather_today(&g_w, HOUR(0) - 1), -1);

  g_w.now.at = HOUR(0) + 60;
  assert_int_equal(weather_today(&g_w, HOUR(0) - 1), 0);
  assert_int_equal(weather_today(&g_w, HOUR(-2)), -1);
}

/****************************************************************************
 * Name: test_rules_now
 *
 * Description:
 *   The service's own now for an hour, then the kept hour, by night with
 *   the night's icon; none once they have passed.
 ****************************************************************************/

static void test_rules_now(void **state)
{
  struct weather_now_s now;

  assert_true(weather_now(&g_w, FIX_NOW, &now));
  assert_int_equal(now.temp, 41);
  assert_int_equal(now.feels, 9);
  assert_true(now.day);
  assert_true(weather_now(&g_w, FIX_START + 3599, &now));
  assert_int_equal(now.temp, 41);
  assert_true(weather_now(&g_w, FIX_START - 600, &now));
  assert_int_equal(now.temp, 41);

  assert_true(weather_now(&g_w, FIX_START + 3600, &now));
  assert_int_equal(now.temp, 40);
  assert_int_equal(now.feels, 8);
  assert_int_equal(now.at, HOUR(15));
  assert_int_equal(now.wind, 53);
  assert_int_equal(now.dir, 268);
  assert_true(now.day);

  assert_true(weather_now(&g_w, HOUR(19) + 1800, &now));
  assert_int_equal(now.temp, 22);
  assert_int_equal(now.code, 63);
  assert_false(now.day);

  assert_true(weather_now(&g_w, HOUR(62) - 1, &now));
  assert_int_equal(now.temp, 43);
  assert_false(weather_now(&g_w, HOUR(62), &now));
  assert_false(weather_now(&g_w, FIX_START - 7201, &now));
  assert_false(weather_now(NULL, FIX_NOW, &now));
}

/****************************************************************************
 * Name: test_rules_change
 *
 * Description:
 *   The next change: rain from a time, until a time, turning to snow; the
 *   same through drizzle, rain and showers; none past 24 hours, so that
 *   its time is of one day only; rain with no end in sight.
 ****************************************************************************/

static void test_rules_change(void **state)
{
  check_change(FIX_NOW, WEATHER_CHANGE_STARTS, WEATHER_RAIN, HOUR(16));
  check_change(HOUR(15) + 3599, WEATHER_CHANGE_STARTS, WEATHER_RAIN,
               HOUR(16));
  check_change(HOUR(16), WEATHER_CHANGE_STOPS, WEATHER_RAIN, HOUR(22));
  check_change(HOUR(21) + 1, WEATHER_CHANGE_STOPS, WEATHER_RAIN, HOUR(22));
  check_change(HOUR(22), WEATHER_CHANGE_STARTS, WEATHER_SHOWERS, SAT(11));

  /* Drizzle into rain into showers is one spell; snow is another */

  hours(3, 4, 51, 1);
  hours(4, 5, 80, 5);
  check_change(HOUR(17), WEATHER_CHANGE_STOPS, WEATHER_DRIZZLE, HOUR(22));
  hours(6, 8, 71, 5);
  check_change(HOUR(16), WEATHER_CHANGE_TURNS, WEATHER_SNOW, HOUR(20));
  check_change(HOUR(20), WEATHER_CHANGE_STOPS, WEATHER_SNOW, HOUR(22));

  /* Dry now, the rain 24 hours on or later: not said yet */

  hours(0, WEATHER_HOURS, 3, 0);
  check_change(FIX_NOW, WEATHER_CHANGE_NONE, WEATHER_DRY, 0);
  hours(24, 25, 61, 5);
  check_change(FIX_NOW, WEATHER_CHANGE_NONE, WEATHER_DRY, 0);
  check_change(HOUR(15), WEATHER_CHANGE_STARTS, WEATHER_RAIN, SAT(14));

  /* ... with the forecast's last hour just 24 on */

  hours(24, 25, 3, 0);
  hours(47, 48, 61, 5);
  check_change(SAT(13), WEATHER_CHANGE_NONE, WEATHER_DRY, 0);
  check_change(SAT(14), WEATHER_CHANGE_STARTS, WEATHER_RAIN, HOUR(61));

  /* All the while: to 24 hours on, or to the forecast's end */

  hours(0, WEATHER_HOURS, 61, 5);
  check_change(FIX_NOW, WEATHER_CHANGE_STAYS, WEATHER_RAIN, SAT(14));
  check_change(HOUR(60), WEATHER_CHANGE_STAYS, WEATHER_RAIN, HOUR(62));
  check_change(HOUR(62), WEATHER_CHANGE_NONE, WEATHER_DRY, 0);
}

/****************************************************************************
 * Name: test_rules_window
 *
 * Description:
 *   Twelve hours, one spell of rain in them; twenty-four, the showers
 *   after it too: what falls, how much, from when to when, the most, the
 *   wind, the sun.
 ****************************************************************************/

static void test_rules_window(void **state)
{
  struct weather_window_s win;

  weather_window(&g_w, FIX_NOW, 12, &win);
  assert_int_equal(win.first, 0);
  assert_int_equal(win.count, 12);
  assert_int_equal(win.high, 42);
  assert_int_equal(win.low, 6);
  assert_int_equal(win.kind, WEATHER_RAIN);
  assert_int_equal(win.code, 63);
  assert_int_equal(win.from, HOUR(16));
  assert_int_equal(win.until, HOUR(22));
  assert_int_equal(win.amount, 40);
  assert_int_equal(win.most, HOUR(19));
  assert_int_equal(win.chance, 90);
  assert_false(win.already);
  assert_false(win.still);
  assert_false(win.broken);
  assert_int_equal(win.wind, 68);
  assert_int_equal(win.dir, 258);
  assert_int_equal(win.gust, 121);
  assert_int_equal(win.gust_at, HOUR(19));
  assert_true(win.day);
  assert_true(win.sun);
  assert_int_equal(win.sunset, HOUR(15) + 54 * 60);
  assert_int_equal(win.sunrise, 0);

  weather_window(&g_w, FIX_NOW, 24, &win);
  assert_int_equal(win.kind, WEATHER_RAIN);
  assert_int_equal(win.amount, 60);
  assert_int_equal(win.until, SAT(13));
  assert_true(win.broken);
  assert_int_equal(win.wind, 72);
  assert_int_equal(win.gust, 142);
  assert_int_equal(win.gust_at, SAT(12));
  assert_int_equal(win.sunrise, SAT(8) + 8 * 60 + 50);

  /* The second day: the forecast's last 24 hours, and no more */

  weather_window(&g_w, SAT(14), 24, &win);
  assert_int_equal(win.first, 24);
  assert_int_equal(win.count, 24);
  assert_int_equal(win.kind, WEATHER_DRY);
  assert_int_equal(win.amount, 0);
  weather_window(&g_w, SAT(20), 24, &win);
  assert_int_equal(win.count, 18);

  /* Wet at both ends */

  weather_window(&g_w, HOUR(18), 3, &win);
  assert_true(win.already);
  assert_true(win.still);
  assert_int_equal(win.amount, 28);

  /* None of it: before, after, and none asked for */

  weather_window(&g_w, HOUR(62), 24, &win);
  assert_int_equal(win.count, 0);
  assert_int_equal(win.high, WEATHER_NO_TEMP);
  weather_window(&g_w, HOUR(10), 4, &win);
  assert_int_equal(win.count, 0);
  weather_window(&g_w, HOUR(12), 4, &win);
  assert_int_equal(win.first, 0);
  assert_int_equal(win.count, 2);
  weather_window(&g_w, FIX_START - 1800, 4, &win);
  assert_int_equal(win.first, 0);
  assert_int_equal(win.count, 3);
  weather_window(&g_w, FIX_NOW, 0, &win);
  assert_int_equal(win.count, 0);
  weather_window(&g_w, 0, 24, &win);
  assert_int_equal(win.count, 0);
}

/****************************************************************************
 * Name: test_rules_window_says
 *
 * Description:
 *   Several kinds in a window: the first said is the one that matters
 *   most, by its strongest code; snow by its depth, its own hours' alone;
 *   a dry one by the sky of most of its hours; values not given left out.
 ****************************************************************************/

static void test_rules_window_says(void **state)
{
  struct weather_window_s win;
  int i;

  hours(0, WEATHER_HOURS, 3, 0);
  hours(1, 5, 65, 30);
  hours(5, 6, 71, 10);
  hours(6, 7, 75, 20);
  hours(7, 8, 73, 10);
  weather_window(&g_w, FIX_NOW, 24, &win);
  assert_int_equal(win.kind, WEATHER_SNOW);
  assert_int_equal(win.code, 75);
  assert_int_equal(win.amount, 28);   /* 4 mm of water, 2.8 cm */
  assert_int_equal(win.from, HOUR(15));
  assert_int_equal(win.until, HOUR(22));

  hours(9, 10, 56, 1);
  weather_window(&g_w, FIX_NOW, 24, &win);
  assert_int_equal(win.kind, WEATHER_FREEZING);
  assert_int_equal(win.code, 56);
  assert_int_equal(win.amount, 120 + 40 + 1);
  hours(11, 12, 95, 0);
  weather_window(&g_w, FIX_NOW, 24, &win);
  assert_int_equal(win.kind, WEATHER_THUNDER);

  hours(0, WEATHER_HOURS, 0, 0);
  hours(3, 10, 2, 0);
  hours(10, 23, 45, 0);
  hours(23, 24, 1, 0);
  weather_window(&g_w, FIX_NOW, 24, &win);
  assert_int_equal(win.kind, WEATHER_DRY);
  assert_int_equal(win.code, 45);
  assert_int_equal(win.from, 0);

  for (i = 0; i < WEATHER_HOURS; i++)
    {
      g_w.hours[i].chance = WEATHER_NO_CHANCE;
      g_w.hours[i].wind   = WEATHER_NO_WIND;
      g_w.hours[i].gust   = WEATHER_NO_WIND;
    }

  weather_window(&g_w, FIX_NOW, 24, &win);
  assert_int_equal(win.chance, WEATHER_NO_CHANCE);
  assert_int_equal(win.wind, WEATHER_NO_WIND);
  assert_int_equal(win.gust, WEATHER_NO_WIND);
  g_w.hours[9].gust = 77;
  weather_window(&g_w, FIX_NOW, 24, &win);
  assert_int_equal(win.gust, 77);

  /* A dry hour in a spell of six does not break it; two of them do */

  hours(0, WEATHER_HOURS, 3, 0);
  hours(2, 8, 61, 5);
  hours(5, 6, 3, 0);
  weather_window(&g_w, FIX_NOW, 24, &win);
  assert_false(win.broken);
  hours(4, 6, 3, 0);
  weather_window(&g_w, FIX_NOW, 24, &win);
  assert_true(win.broken);

  /* More rain than the record's amounts go to is held, not wrapped */

  hours(0, 24, 65, 30000);
  weather_window(&g_w, FIX_NOW, 24, &win);
  assert_int_equal(win.amount, WEATHER_NO_AMOUNT - 1);
}

/****************************************************************************
 * Name: test_rules_tonight
 *
 * Description:
 *   From 18:00 to 06:00 there; from now, once the evening has begun; in
 *   the small hours, the night under way.
 ****************************************************************************/

static void test_rules_tonight(void **state)
{
  struct weather_window_s win;

  weather_tonight(&g_w, FIX_NOW, &win);
  assert_int_equal(win.first, 4);
  assert_int_equal(win.count, 12);
  assert_int_equal(win.low, 0);
  assert_int_equal(win.kind, WEATHER_RAIN);
  assert_int_equal(win.amount, 32);
  assert_int_equal(win.until, HOUR(22));
  assert_true(win.already);

  weather_tonight(&g_w, HOUR(20) + 1800, &win);
  assert_int_equal(win.first, 6);
  assert_int_equal(win.count, 10);

  weather_tonight(&g_w, SAT(3) + 1800, &win);
  assert_int_equal(win.first, 13);
  assert_int_equal(win.count, 3);
  weather_tonight(&g_w, SAT(5) + 3599, &win);
  assert_int_equal(win.count, 1);
  weather_tonight(&g_w, SAT(6), &win);
  assert_int_equal(win.first, 28);
  assert_int_equal(win.count, 12);

  /* Its end past the forecast's: what there is of it */

  weather_tonight(&g_w, HOUR(61), &win);
  assert_int_equal(win.count, 0);
}

/****************************************************************************
 * Name: test_rules_tomorrow
 *
 * Description:
 *   Midnight there, from any time of the day before it.
 ****************************************************************************/

static void test_rules_tomorrow(void **state)
{
  struct weather_window_s win;

  assert_int_equal(weather_tomorrow(&g_w, FIX_NOW), SAT(0));
  assert_int_equal(weather_tomorrow(&g_w, SAT(0) - 1), SAT(0));
  assert_int_equal(weather_tomorrow(&g_w, SAT(0)), SAT(24));
  weather_window(&g_w, weather_tomorrow(&g_w, FIX_NOW), 24, &win);
  assert_int_equal(win.first, 10);
  assert_int_equal(win.count, 24);
}

/****************************************************************************
 * Name: test_rules_half_hour
 *
 * Description:
 *   A place half an hour off the hour: tonight from the hour 18:00 is in.
 ****************************************************************************/

static void test_rules_half_hour(void **state)
{
  struct weather_window_s win;

  g_w.offset += 1800;
  weather_tonight(&g_w, FIX_NOW, &win);
  assert_int_equal(win.first, 3);
  assert_int_equal(win.count, 13);
}

/****************************************************************************
 * Name: test_rules_days
 *
 * Description:
 *   A day: its date, what falls, snow by its depth or, not given, by its
 *   water, gusts from a near gale on, the last five less sure; the day
 *   that speaks for the rest, among the sure ones first.
 ****************************************************************************/

static void test_rules_days(void **state)
{
  struct weather_day_facts_s day;

  weather_day_facts(&g_w, 0, &day);
  assert_int_equal(day.date, 20261218);
  assert_int_equal(day.kind, WEATHER_RAIN);
  assert_int_equal(day.amount, 40);
  assert_false(day.gusty);
  assert_false(day.less_sure);
  weather_day_facts(&g_w, 1, &day);
  assert_int_equal(day.kind, WEATHER_SHOWERS);
  assert_true(day.gusty);
  g_w.days[1].gust = 139;
  weather_day_facts(&g_w, 1, &day);
  assert_true(day.gusty);
  g_w.days[1].gust = 138;
  weather_day_facts(&g_w, 1, &day);
  assert_false(day.gusty);
  g_w.days[1].gust = WEATHER_NO_WIND;
  weather_day_facts(&g_w, 1, &day);
  assert_false(day.gusty);

  weather_day_facts(&g_w, 2, &day);
  assert_int_equal(day.kind, WEATHER_DRY);
  assert_int_equal(day.amount, 0);
  weather_day_facts(&g_w, 3, &day);
  assert_int_equal(day.kind, WEATHER_SNOW);
  assert_int_equal(day.amount, 20);
  g_w.days[3].snow = 35;
  weather_day_facts(&g_w, 3, &day);
  assert_int_equal(day.amount, 35);
  g_w.days[3].snow = WEATHER_NO_AMOUNT;
  weather_day_facts(&g_w, 3, &day);
  assert_int_equal(day.amount, 20);   /* 2.9 mm of water */

  weather_day_facts(&g_w, 4, &day);
  assert_false(day.less_sure);
  weather_day_facts(&g_w, 5, &day);
  assert_true(day.less_sure);
  weather_day_facts(&g_w, 9, &day);
  assert_int_equal(day.date, 20261227);

  assert_int_equal(weather_days_worst(&g_w, 2), 3);
  g_w.days[2].code = 71;
  assert_int_equal(weather_days_worst(&g_w, 2), 2);
  g_w.days[2].code = 61;
  assert_int_equal(weather_days_worst(&g_w, 2), 3);
  g_w.days[2].code = 3;
  g_w.days[3].code = 3;
  assert_int_equal(weather_days_worst(&g_w, 2), 8);
  assert_int_equal(weather_days_worst(&g_w, 9), -1);
  assert_int_equal(weather_days_worst(&g_w, 6), 8);
}

/****************************************************************************
 * Name: test_rules_sun
 *
 * Description:
 *   Day and night by the days' times, past midnight too; with no sun, or
 *   no night, for days, as the service gives them; by the clock without
 *   them.
 ****************************************************************************/

static void test_rules_sun(void **state)
{
  struct weather_window_s win;
  int i;

  assert_true(weather_is_day(&g_w, HOUR(8) + 8 * 60));
  assert_false(weather_is_day(&g_w, HOUR(8) + 8 * 60 - 1));
  assert_true(weather_is_day(&g_w, HOUR(15) + 54 * 60 - 1));
  assert_false(weather_is_day(&g_w, HOUR(15) + 54 * 60));

  /* The sun down at half past midnight */

  g_w.days[0].sunset = SAT(0) + 1800;
  assert_true(weather_is_day(&g_w, SAT(0) + 1799));
  assert_false(weather_is_day(&g_w, SAT(0) + 1800));

  for (i = 0; i < WEATHER_DAYS; i++)
    {
      g_w.days[i].sunrise = HOUR(24 * i);
      g_w.days[i].sunset  = HOUR(24 * i);
    }

  assert_false(weather_is_day(&g_w, FIX_NOW));
  weather_window(&g_w, FIX_NOW, 24, &win);
  assert_true(win.sun);
  assert_false(win.day);
  assert_int_equal(win.sunrise, 0);
  assert_int_equal(win.sunset, 0);

  for (i = 0; i < WEATHER_DAYS; i++)
    {
      g_w.days[i].sunset = HOUR(24 * i + 24);
    }

  assert_true(weather_is_day(&g_w, FIX_NOW));
  assert_true(weather_is_day(&g_w, SAT(0)));
  weather_window(&g_w, FIX_NOW, 24, &win);
  assert_true(win.sun);
  assert_true(win.day);
  assert_int_equal(win.sunrise, 0);
  assert_int_equal(win.sunset, 0);

  for (i = 0; i < WEATHER_DAYS; i++)
    {
      g_w.days[i].sunrise = 0;
      g_w.days[i].sunset  = 0;
    }

  assert_true(weather_is_day(&g_w, FIX_NOW));
  assert_false(weather_is_day(&g_w, HOUR(18)));
  assert_false(weather_is_day(&g_w, SAT(5)));
  assert_true(weather_is_day(&g_w, SAT(6)));
  weather_window(&g_w, FIX_NOW, 24, &win);
  assert_false(win.sun);
}

/****************************************************************************
 * Name: test_rules_clocks_change
 *
 * Description:
 *   A forecast over the night its place's clocks change: the hours after
 *   it by the new time, tonight to 06:00 of it, the dates right.  The
 *   zone is any the library has, an hour east with a summer time; one
 *   that does not agree with the service's offset is not used, nor one the
 *   library does not know: the offset stays.
 ****************************************************************************/

static void test_rules_clocks_change(void **state)
{
  struct weather_window_s win;
  struct pnut_tz_s tz;
  FAR const char *zone = NULL;
  struct tm tm;
  int64_t change;
  int32_t offset;
  size_t i;

  for (i = 0; (zone = pnut_tz_zone(i)) != NULL; i++)
    {
      if (pnut_tz_parse(pnut_tz_find(zone), &tz) == 0 && tz.has_dst &&
          tz.std_off == 3600 && tz.dst_off == 7200)
        {
          break;
        }
    }

  assert_non_null(zone);
  for (change = FIX_START; ; change += 3600)
    {
      pnut_tz_local(&tz, change, &tm, &offset);
      if (offset != 3600)
        {
          break;
        }
    }

  /* The forecast from 14:00 the day before the clocks go on */

  strcpy(g_w.zone, zone);
  g_w.start   = change - 12 * 3600;
  g_w.now.at  = g_w.start;
  g_w.fetched = g_w.start;
  assert_int_equal(weather_local(&g_w, change - 1, &tm), 3600);
  assert_int_equal(tm.tm_hour, 1);
  assert_int_equal(weather_local(&g_w, change, &tm), 7200);
  assert_int_equal(tm.tm_hour, 3);
  g_w.date = weather_date(&g_w, g_w.start);
  assert_int_equal(weather_today(&g_w, change), 1);

  weather_tonight(&g_w, g_w.start, &win);
  weather_local(&g_w, g_w.start + win.first * 3600, &tm);
  assert_int_equal(tm.tm_hour, 18);
  assert_int_equal(win.count, 11);
  weather_local(&g_w, g_w.start + (win.first + win.count) * 3600, &tm);
  assert_int_equal(tm.tm_hour, 6);

  /* The day of the change has 23 hours */

  assert_int_equal(weather_tomorrow(&g_w, change - 3 * 3600),
                   change - 2 * 3600);
  assert_int_equal(weather_tomorrow(&g_w, change), change + 21 * 3600);

  assert_true(weather_zone(&g_w, &tz));
  g_w.offset = -3600;
  assert_false(weather_zone(&g_w, &tz));
  assert_int_equal(weather_local(&g_w, change, &tm), -3600);
  g_w.offset = 3600;
  strcpy(g_w.zone, "Made/Up");
  assert_false(weather_zone(&g_w, &tz));
  assert_int_equal(weather_local(&g_w, change, &tm), 3600);
  assert_int_equal(tm.tm_hour, 2);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_rules_icons),
    cmocka_unit_test_setup(test_rules_age, setup),
    cmocka_unit_test_setup(test_rules_due, setup),
    cmocka_unit_test_setup(test_rules_today, setup),
    cmocka_unit_test_setup(test_rules_now, setup),
    cmocka_unit_test_setup(test_rules_change, setup),
    cmocka_unit_test_setup(test_rules_window, setup),
    cmocka_unit_test_setup(test_rules_window_says, setup),
    cmocka_unit_test_setup(test_rules_tonight, setup),
    cmocka_unit_test_setup(test_rules_tomorrow, setup),
    cmocka_unit_test_setup(test_rules_half_hour, setup),
    cmocka_unit_test_setup(test_rules_days, setup),
    cmocka_unit_test_setup(test_rules_sun, setup),
    cmocka_unit_test_setup(test_rules_clocks_change, setup)
  };

  return cmocka_run_group_tests_name("weather_rules", tests, NULL, NULL);
}

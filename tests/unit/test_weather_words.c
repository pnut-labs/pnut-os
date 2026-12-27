/****************************************************************************
 * pnut-os/tests/unit/test_weather_words.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Weather's texts (weather_words.c), from the made-up forecast
 * (weather_fixture.h): each screen's lines in English; in Polish and
 * French, their plurals among them, from the packs; in the owner's units;
 * and every one of them, at its longest, within the bytes its place on
 * screen has.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cmocka.h>
#include <libintl.h>

#include "weather_fixture.h"
#include "weather_words.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define HOUR(h)     (FIX_DAY + (int64_t)(h) * 3600)
#define SAT(h)      HOUR(24 + (h))

#define DOT         " \xc2\xb7 "
#define DASH        "\xe2\x80\x93"
#define MINUS       "\xe2\x88\x92"
#define DEG         "\xc2\xb0"

/* A row's detail and value (pnut/ui.proto), with their NULs */

#define DETAIL_MAX  49
#define VALUE_MAX   17

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct weather_s g_w;
static struct pnut_units_s g_units;
static char g_buf[256];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The slot holding the pack of lang, LANG set to it; English for NULL */

static void slot(FAR const char *lang)
{
  char path[256];
  char pack[256];

  mkdir(CONFIG_LIBC_LOCALE_PATH, 0755);
  snprintf(path, sizeof(path), "%s/pl", CONFIG_LIBC_LOCALE_PATH);
  unlink(path);
  snprintf(path, sizeof(path), "%s/fr", CONFIG_LIBC_LOCALE_PATH);
  unlink(path);
  textdomain(WEATHER_APP_ID);
  if (lang == NULL)
    {
      unsetenv("LANG");
      return;
    }

  snprintf(path, sizeof(path), "%s/%s", CONFIG_LIBC_LOCALE_PATH, lang);
  snprintf(pack, sizeof(pack), "%s/%s", PACKS_DIR, lang);
  assert_int_equal(symlink(pack, path), 0);
  setenv("LANG", lang, 1);
}

static int setup(void **state)
{
  slot(NULL);
  fix_weather(&g_w);
  pnut_units_metric(&g_units);
  return 0;
}

static int teardown(void **state)
{
  slot(NULL);
  return 0;
}

static void hours(int from, int to, uint8_t code, uint16_t rain)
{
  for (; from < to; from++)
    {
      g_w.hours[from].code = code;
      g_w.hours[from].rain = rain;
    }
}

/* A text's shorthands, in a buffer longer than any */

static FAR const char *change(int64_t now)
{
  return weather_change_text(&g_w, now, g_buf, sizeof(g_buf));
}

static FAR const char *tonight(int64_t now)
{
  return weather_tonight_text(&g_w, now, &g_units, g_buf, sizeof(g_buf));
}

static FAR const char *line(int i)
{
  return weather_day_line(&g_w, i, &g_units, g_buf, sizeof(g_buf));
}

static FAR const char *detail(int i)
{
  return weather_day_detail(&g_w, i, &g_units, g_buf, sizeof(g_buf));
}

static FAR const char *temps(int i)
{
  return weather_day_temps(&g_w, i, &g_units, g_buf, sizeof(g_buf));
}

static FAR const char *days(int from)
{
  return weather_days_text(&g_w, from, g_buf, sizeof(g_buf));
}

static FAR const char *note(int which, int64_t from, int count)
{
  struct weather_window_s win;

  weather_window(&g_w, from, count, &win);
  return which == 0 ? weather_window_rain(&g_w, &win, &g_units, g_buf,
                                          sizeof(g_buf)) :
         which == 1 ? weather_window_wind(&g_w, &win, &g_units, g_buf,
                                          sizeof(g_buf)) :
                      weather_window_sun(&g_w, &win, g_buf, sizeof(g_buf));
}

static FAR const char *feels(int64_t at)
{
  struct weather_now_s now;

  assert_true(weather_now(&g_w, at, &now));
  return weather_feels_text(&now, &g_units, g_buf, sizeof(g_buf));
}

static FAR const char *state_text(int64_t now, bool online, int fail)
{
  return weather_state_text(&g_w, now, online, fail, 1000 * 86400LL +
                            14 * 3600 + 7 * 60 + 59, g_buf, sizeof(g_buf));
}

/****************************************************************************
 * Name: test_words_now
 *
 * Description:
 *   Now's screen: the next change of each kind, feels-like and wind, the
 *   items.
 ****************************************************************************/

static void test_words_now(void **state)
{
  assert_string_equal(change(FIX_NOW), "Rain from 16:00");
  assert_string_equal(change(HOUR(17)), "Rain until 22:00");
  assert_string_equal(change(HOUR(22)), "Showers from 11:00");
  assert_string_equal(change(HOUR(62)), "");
  assert_string_equal(feels(FIX_NOW), "Feels 1" DEG DOT "wind 5 m/s W");
  assert_string_equal(feels(HOUR(19)),
                      "Feels " MINUS "2" DEG DOT "wind 7 m/s W");

  assert_string_equal(tonight(FIX_NOW),
                      "0" DEG DOT "Rain 3 mm, stops 22:00");
  assert_string_equal(line(1), "6" DEG " 0" DEG DOT "Showers, gusts 14 m/s");
  assert_string_equal(line(2), "5" DEG " " MINUS "1" DEG DOT "Cloudy");
  assert_string_equal(line(3),
                      "2" DEG " " MINUS "2" DEG DOT "Snow 2 cm");
  assert_string_equal(days(2),
                      "Sun 20 " DASH " Sun 27" DOT "snow on Mon");
  assert_string_equal(days(9), "Sun 27" DOT "dry");

  /* A weekday that comes twice in them: by its date, the first and the last
   * of the eight; no longer twice once the first has passed
   */

  g_w.days[2].code = 75;
  assert_string_equal(days(2), "Sun 20 " DASH " Sun 27" DOT "snow on 20");
  g_w.days[2].code = 0;
  g_w.days[3].code = 0;
  g_w.days[6].code = 0;
  g_w.days[8].code = 0;
  g_w.days[9].code = 71;
  assert_string_equal(days(2), "Sun 20 " DASH " Sun 27" DOT "snow on 27");
  assert_string_equal(days(3), "Mon 21 " DASH " Sun 27" DOT "snow on Sun");
  g_w.days[9].code = 66;
  assert_string_equal(days(3), "Mon 21 " DASH " Sun 27" DOT "ice on Sun");
  setup(state);
  assert_string_equal(days(10), "");

  /* The other nights, and a change of kind */

  hours(0, 8, 3, 0);
  assert_string_equal(tonight(FIX_NOW), "0" DEG DOT "Cloudy");
  hours(12, 14, 75, 10);
  assert_string_equal(tonight(FIX_NOW),
                      "0" DEG DOT "Snow 1 cm from 02:00");
  hours(4, 16, 61, 1);
  assert_string_equal(tonight(FIX_NOW),
                      "0" DEG DOT "Rain 1 mm, all night");

  /* Freezing rain and thunder say no amounts; a dry day's gusts, alone */

  hours(4, 16, 66, 50);
  assert_string_equal(tonight(FIX_NOW),
                      "0" DEG DOT "Freezing rain, all night");
  g_w.days[1].code = 66;
  assert_string_equal(line(1), "6" DEG " 0" DEG DOT "Freezing rain");
  g_w.days[1].code = 95;
  assert_string_equal(line(1), "6" DEG " 0" DEG DOT "Thunder, gusts 14 m/s");
  g_w.days[1].code = 2;
  assert_string_equal(line(1), "6" DEG " 0" DEG DOT "Gusts 14 m/s");

  hours(0, 6, 65, 5);
  hours(6, 9, 71, 5);
  assert_string_equal(change(FIX_NOW), "Snow from 20:00");
  hours(0, WEATHER_HOURS, 0, 0);
  assert_string_equal(tonight(FIX_NOW), "0" DEG DOT "Clear");
  assert_string_equal(change(FIX_NOW), "Cloudy");
  assert_string_equal(change(FIX_START + 3600), "Sunny");
  assert_string_equal(change(HOUR(18)), "Clear");

  /* Rain with no end, to a day on and to the forecast's end */

  hours(0, WEATHER_HOURS, 61, 1);
  assert_string_equal(change(FIX_NOW), "Rain, 24 h or more");
  assert_string_equal(change(HOUR(61)), "Rain, 1 h or more");

  /* What was not given, and a calm */

  g_w.now.feels = WEATHER_NO_TEMP;
  assert_string_equal(feels(FIX_NOW), "Wind 5 m/s W");
  g_w.now.dir = WEATHER_NO_DIR;
  assert_string_equal(feels(FIX_NOW), "Wind 5 m/s");
  g_w.now.dir  = 90;
  g_w.now.wind = 4;
  assert_string_equal(feels(FIX_NOW), "Wind 0 m/s");
  g_w.now.wind = WEATHER_NO_WIND;
  assert_string_equal(feels(FIX_NOW), "");
}

/****************************************************************************
 * Name: test_words_window
 *
 * Description:
 *   The chart's notes: a spell with its most, one of an hour, one on and
 *   off, none, with its chance when there is one; wind; the sun in the
 *   order it comes, near a pole, and not at all in a few hours without it.
 ****************************************************************************/

static void test_words_window(void **state)
{
  int i;

  assert_string_equal(note(0, FIX_NOW, 12),
                      "16:00" DASH "22:00" DOT "4 mm, most at 19:00");
  assert_string_equal(note(0, FIX_NOW, 24),
                      "16:00" DASH "13:00, on and off" DOT "6 mm");
  assert_string_equal(note(0, HOUR(21), 3), "21:00" DASH "22:00" DOT
                      "0.4 mm");
  assert_string_equal(note(0, SAT(13), 24), "None" DOT "chance 30%");
  assert_string_equal(note(0, SAT(16), 22), "None");
  assert_string_equal(note(0, HOUR(62), 24), "");
  assert_string_equal(note(1, FIX_NOW, 12),
                      "W 7 m/s" DOT "gusts 12 m/s at 19:00");
  assert_string_equal(note(2, FIX_NOW, 24), "Sets 15:54" DOT "rises 08:08");
  assert_string_equal(note(2, HOUR(16), 24),
                      "Rises 08:08" DOT "sets 15:54");
  assert_string_equal(note(2, HOUR(20), 4), "");

  g_w.hours[3].code = 71;
  hours(6, 8, 3, 0);
  hours(4, 6, 3, 0);
  assert_string_equal(note(0, HOUR(17), 3), "17:00" DASH "18:00" DOT
                      "0.4 cm");
  g_w.hours[3].rain = 0;
  assert_string_equal(note(0, HOUR(17), 3), "17:00" DASH "18:00");

  for (i = 0; i < WEATHER_DAYS; i++)
    {
      g_w.days[i].sunset = g_w.days[i].sunrise;
    }

  assert_string_equal(note(2, FIX_NOW, 24), "Does not rise");
  assert_string_equal(weather_day_sun(&g_w, 0, g_buf, sizeof(g_buf)),
                      "Does not rise");
  for (i = 0; i < WEATHER_DAYS; i++)
    {
      g_w.days[i].sunrise = HOUR(24 * i);
      g_w.days[i].sunset  = HOUR(24 * i + 24);
    }

  assert_string_equal(note(2, FIX_NOW, 24), "Does not set");
  assert_string_equal(weather_day_sun(&g_w, 0, g_buf, sizeof(g_buf)),
                      "Does not set");
  for (i = 0; i < WEATHER_DAYS; i++)
    {
      g_w.days[i].sunrise = 0;
      g_w.days[i].sunset  = 0;
    }

  assert_string_equal(note(2, FIX_NOW, 24), "");
  assert_string_equal(weather_day_sun(&g_w, 0, g_buf, sizeof(g_buf)), "");
}

/****************************************************************************
 * Name: test_words_steps
 *
 * Description:
 *   A window three hours at a time: the time alone today, the weekday too
 *   on another day; the temperature as the step starts, what falls in it
 *   or the sky, by day and by night; nothing past the forecast.
 ****************************************************************************/

static FAR const char *step(int64_t at)
{
  struct weather_window_s win;

  weather_window(&g_w, at, 3, &win);
  return weather_step_text(&g_w, &win, &g_units, g_buf, sizeof(g_buf));
}

static FAR const char *step_name(int64_t at)
{
  return weather_step_name(&g_w, at, FIX_NOW, g_buf, sizeof(g_buf));
}

static void test_words_steps(void **state)
{
  assert_string_equal(step_name(HOUR(14)), "14:00");
  assert_string_equal(step_name(HOUR(23)), "23:00");
  assert_string_equal(step_name(SAT(2)), "Sat 02:00");

  hours(0, WEATHER_HOURS, 0, 0);
  hours(3, 4, 61, 10);
  g_w.hours[0].temp = 40;
  g_w.hours[3].temp = -20;
  g_w.hours[9].temp = 5;
  assert_string_equal(step(HOUR(14)), "4" DEG DOT "Sunny");
  assert_string_equal(step(HOUR(17)), MINUS "2" DEG DOT "Rain 1 mm");
  assert_string_equal(step(HOUR(23)), "1" DEG DOT "Clear");
  assert_string_equal(step(HOUR(62)), "");

  slot("pl");
  assert_string_equal(step_name(SAT(2)), "sob. 02:00");
}

/****************************************************************************
 * Name: test_words_days
 *
 * Description:
 *   A day's row and its own screen, sure and less sure; its name; the
 *   place's own time, a height.
 ****************************************************************************/

static void test_words_days(void **state)
{
  assert_string_equal(detail(0), "Rain 4 mm");
  assert_string_equal(detail(1), "Showers 2 mm");
  assert_string_equal(detail(2), "Cloudy");
  assert_string_equal(detail(4), "Sunny");
  assert_string_equal(temps(0), "5" DEG " 1" DEG);
  assert_string_equal(temps(4), "1" DEG " " MINUS "5" DEG);
  assert_string_equal(temps(5), "~3" DEG " " MINUS "2" DEG);
  g_w.days[0].low = WEATHER_NO_TEMP;
  assert_string_equal(temps(0), "5" DEG " " DASH);

  assert_string_equal(weather_day_name(&g_w, 0, FIX_NOW, g_buf,
                                       sizeof(g_buf)), "Today");
  assert_string_equal(weather_day_name(&g_w, 1, FIX_NOW, g_buf,
                                       sizeof(g_buf)), "Sat 19");
  assert_string_equal(weather_day_name(&g_w, 1, SAT(9), g_buf,
                                       sizeof(g_buf)), "Today");

  assert_string_equal(weather_day_rain(&g_w, 1, &g_units, g_buf,
                                       sizeof(g_buf)),
                      "2 mm" DOT "chance 65%");
  assert_string_equal(weather_day_rain(&g_w, 2, &g_units, g_buf,
                                       sizeof(g_buf)), "None");
  g_w.days[2].chance = 20;
  assert_string_equal(weather_day_rain(&g_w, 2, &g_units, g_buf,
                                       sizeof(g_buf)),
                      "None" DOT "chance 20%");
  assert_string_equal(weather_day_wind(&g_w, 1, &g_units, g_buf,
                                       sizeof(g_buf)),
                      "W 8 m/s" DOT "gusts 14 m/s");
  assert_string_equal(weather_day_sun(&g_w, 0, g_buf, sizeof(g_buf)),
                      "Rises 08:08" DOT "sets 15:54");

  assert_string_equal(weather_zone_text(&g_w, FIX_NOW, 3600, false,
                                        g_buf, sizeof(g_buf)), "");
  assert_string_equal(weather_zone_text(&g_w, FIX_NOW, 3600, true, g_buf,
                                        sizeof(g_buf)), "");
  assert_string_equal(weather_zone_text(&g_w, FIX_NOW, 0, false, g_buf,
                                        sizeof(g_buf)), "Times in UTC+1");
  assert_string_equal(weather_zone_text(&g_w, FIX_NOW, 0, true, g_buf,
                                        sizeof(g_buf)), "UTC+1");
  g_w.offset = 0;
  assert_string_equal(weather_zone_text(&g_w, FIX_NOW, 3600, false,
                                        g_buf, sizeof(g_buf)),
                      "Times in UTC");
  g_w.offset = -(3 * 3600 + 1800);
  assert_string_equal(weather_zone_text(&g_w, FIX_NOW, 3600, false,
                                        g_buf, sizeof(g_buf)),
                      "Times in UTC" MINUS "3:30");
  assert_string_equal(weather_zone_text(&g_w, FIX_NOW, 3600, true, g_buf,
                                        sizeof(g_buf)),
                      "UTC" MINUS "3:30");

  assert_string_equal(weather_height_text(&g_units, 1650, g_buf,
                                          sizeof(g_buf)), "1650 m");
  assert_string_equal(weather_height_text(&g_units, WEATHER_NO_HEIGHT,
                                          g_buf, sizeof(g_buf)), "");
}

/****************************************************************************
 * Name: test_words_state
 *
 * Description:
 *   How the forecast stands: nothing to say, an update that failed, old,
 *   its days alone, each with what is wrong now; why, for every failure.
 ****************************************************************************/

static void test_words_state(void **state)
{
  int fail;

  assert_string_equal(state_text(FIX_NOW, true, WEATHER_OK), "");
  assert_string_equal(state_text(FIX_NOW, false, WEATHER_OK), "");
  assert_string_equal(state_text(FIX_NOW, false, WEATHER_FAIL_NETWORK),
                      "Couldn\xe2\x80\x99t update at 14:07");
  assert_string_equal(state_text(SAT(14), true, WEATHER_OK),
                      "Old forecast");
  assert_string_equal(state_text(SAT(14), false, WEATHER_FAIL_NETWORK),
                      "Old forecast" DOT "offline");
  assert_string_equal(state_text(SAT(14), true, WEATHER_FAIL_SERVICE),
                      "Old forecast" DOT "no answer");
  assert_string_equal(state_text(HOUR(24 * 3 + 15), false, WEATHER_OK),
                      "3 days old" DOT "offline");
  assert_string_equal(state_text(HOUR(24 * 11), false, WEATHER_OK), "");
  g_w.fetched = FIX_START - 7200;
  assert_string_equal(state_text(HOUR(36), true, WEATHER_OK),
                      "Old forecast");

  assert_string_equal(weather_fail_text(WEATHER_OK), "");
  for (fail = WEATHER_OK + 1; fail <= WEATHER_FAIL_PHONE; fail++)
    {
      assert_true(strlen(weather_fail_text(fail)) > 20);
      assert_true(fail == WEATHER_FAIL_PHONE ||
                  strcmp(weather_fail_text(fail),
                         weather_fail_text(WEATHER_FAIL_PHONE)) != 0);
    }

  assert_string_equal(weather_full_text(g_buf, sizeof(g_buf)),
                      "5 places at most. Remove one first.");
}

/****************************************************************************
 * Name: test_words_codes
 *
 * Description:
 *   A word for every code there is a rule for, its strength in it; by
 *   night a clear sky, not a sunny one; none for a code not known.
 ****************************************************************************/

static void test_words_codes(void **state)
{
  FAR const char *unknown = weather_word(200, true);
  int code;

  assert_string_equal(unknown, "Unknown weather");
  for (code = 0; code < 256; code++)
    {
      assert_int_equal(strcmp(weather_word(code, true), unknown) == 0,
                       strcmp(weather_icon(code, true), "wx-unknown") == 0);
      assert_int_equal(strcmp(weather_word(code, false), unknown) == 0,
                       strcmp(weather_icon(code, true), "wx-unknown") == 0);
    }

  assert_string_equal(weather_word(0, true), "Sunny");
  assert_string_equal(weather_word(0, false), "Clear");
  assert_string_equal(weather_word(1, false), "Mostly clear");
  assert_string_equal(weather_word(2, false), "Partly cloudy");
  assert_string_equal(weather_word(61, true), "Light rain");
  assert_string_equal(weather_word(65, true), "Heavy rain");
  assert_string_equal(weather_word(67, true), "Heavy freezing rain");
  assert_string_equal(weather_word(86, true), "Snow squalls");
  assert_string_equal(weather_word(97, true), "Heavy storm");
  assert_string_equal(weather_kind_word(WEATHER_SNOW, false), "Snow");
  assert_string_equal(weather_kind_word(WEATHER_SNOW, true), "snow");
  assert_string_equal(weather_kind_word(WEATHER_DRY, true), "");
  assert_string_equal(weather_kind_word(WEATHER_KINDS, true), "");
}

/****************************************************************************
 * Name: test_words_units
 *
 * Description:
 *   In another owner's units: Fahrenheit, miles an hour, inches with the
 *   decimals that keep a little rain from being none, feet; a comma.
 ****************************************************************************/

static void test_words_units(void **state)
{
  g_units.temperature = PNUT_UNIT_F;
  g_units.speed       = PNUT_UNIT_MPH;
  g_units.length      = PNUT_UNIT_IN;
  assert_string_equal(feels(FIX_NOW), "Feels 34" DEG DOT "wind 11 mph W");
  assert_string_equal(tonight(FIX_NOW),
                      "32" DEG DOT "Rain 0.13 in, stops 22:00");
  assert_string_equal(detail(3), "Light snow 0.8 in");
  assert_string_equal(line(1),
                      "43" DEG " 31" DEG DOT "Showers, gusts 32 mph");
  g_w.days[0].rain = 1;
  assert_string_equal(detail(0), "Rain 0.01 in");
  g_w.days[0].rain = 400;
  assert_string_equal(detail(0), "Rain 1.6 in");
  assert_string_equal(weather_height_text(&g_units, 1650, g_buf,
                                          sizeof(g_buf)), "5413 ft");

  pnut_units_metric(&g_units);
  g_units.decimal = ',';
  g_w.days[0].rain = 3;
  assert_string_equal(detail(0), "Rain 0,3 mm");
  g_w.days[0].rain = 9;
  assert_string_equal(detail(0), "Rain 0,9 mm");
  g_w.days[0].rain = 10;
  assert_string_equal(detail(0), "Rain 1 mm");
  g_w.days[0].rain = 15;
  assert_string_equal(detail(0), "Rain 2 mm");
  g_w.days[0].rain = 0;
  assert_string_equal(detail(0), "Rain");
}

/****************************************************************************
 * Name: test_words_numbers
 *
 * Description:
 *   The values the system UI writes: a temperature in whole degrees, below
 *   zero too, an hour's rain with the decimals and the unit it goes with,
 *   the least there is not none; each in the owner's units.
 ****************************************************************************/

static void test_words_numbers(void **state)
{
  uint32_t decimals;
  char unit[9];

  assert_int_equal(weather_temp_in(&g_units, 41), 4);
  assert_int_equal(weather_temp_in(&g_units, -456), -46);
  assert_int_equal(weather_temp_in(&g_units, -4), 0);
  assert_int_equal(weather_rain_in(&g_units, 12), 12);
  assert_int_equal(weather_rain_in(&g_units, 0), 0);
  weather_rain_unit(&g_units, &decimals, unit, sizeof(unit));
  assert_int_equal(decimals, 1);
  assert_string_equal(unit, " mm");

  g_units.temperature = PNUT_UNIT_F;
  g_units.length      = PNUT_UNIT_IN;
  assert_int_equal(weather_temp_in(&g_units, 41), 39);
  assert_int_equal(weather_temp_in(&g_units, -456), -50);
  assert_int_equal(weather_rain_in(&g_units, 254), 100);
  assert_int_equal(weather_rain_in(&g_units, 1), 1);
  assert_int_equal(weather_rain_in(&g_units, 0), 0);
  weather_rain_unit(&g_units, &decimals, unit, sizeof(unit));
  assert_int_equal(decimals, 2);
  assert_string_equal(unit, " in");
}

/****************************************************************************
 * Name: test_words_winds
 *
 * Description:
 *   Where the wind comes from, by eighths, each its own 45 degrees.
 ****************************************************************************/

static void test_words_winds(void **state)
{
  static FAR const char * const want[8] =
  {
    "N", "NE", "E", "SE", "S", "SW", "W", "NW"
  };

  char text[32];
  int dir;

  for (dir = 0; dir < 360; dir++)
    {
      g_w.now.dir = dir;
      snprintf(text, sizeof(text), "Feels 1" DEG DOT "wind 5 m/s %s",
               want[(dir * 2 + 44) / 90 % 8]);
      assert_string_equal(feels(FIX_NOW), text);
    }
}

/****************************************************************************
 * Name: test_words_polish
 *
 * Description:
 *   In Polish: the lines, and its three plurals.
 ****************************************************************************/

static void test_words_polish(void **state)
{
  slot("pl");
  g_units.decimal = ',';
  assert_string_equal(change(FIX_NOW), "Deszcz od 16:00");
  assert_string_equal(tonight(FIX_NOW),
                      "0" DEG DOT "Deszcz 3 mm, do 22:00");
  assert_string_equal(note(0, FIX_NOW, 12), "16:00" DASH "22:00" DOT
                      "4 mm, najwi\xc4\x99" "cej o 19:00");
  assert_string_equal(note(2, FIX_NOW, 24),
                      "Zach\xc3\xb3" "d 15:54" DOT "wsch\xc3\xb3" "d 08:08");
  assert_string_equal(days(2), "niedz. 20 " DASH " niedz. 27" DOT
                      "\xc5\x9bnieg: pon.");
  assert_string_equal(feels(FIX_NOW), "Odcz. 1" DEG DOT "wiatr 5 m/s W");

  assert_string_equal(state_text(HOUR(24 * 3 + 15), true, WEATHER_OK),
                      "Sprzed 3 dni");
  g_w.fetched = FIX_START - 2 * 86400;
  assert_string_equal(state_text(FIX_START + 86400 * 20 / 24, true,
                                 WEATHER_OK), "Sprzed 2 dni");
  g_w.fetched = FIX_START + 86400;
  assert_string_equal(state_text(HOUR(62), true, WEATHER_OK),
                      "Sprzed 1 dnia");
  assert_string_equal(weather_full_text(g_buf, sizeof(g_buf)),
                      "Najwy\xc5\xbc" "ej 5 miejsc. Najpierw usu\xc5\x84 "
                      "jedno.");
}

/****************************************************************************
 * Name: test_words_french
 *
 * Description:
 *   In French: the lines, its wind's letters (O for W), its two plurals.
 ****************************************************************************/

static void test_words_french(void **state)
{
  slot("fr");
  assert_string_equal(change(FIX_NOW), "Pluie d\xc3\xa8s 16:00");
  assert_string_equal(feels(FIX_NOW), "Ress. 1" DEG DOT "vent 5 m/s O");
  assert_string_equal(tonight(FIX_NOW), "0" DEG DOT
                      "Pluie 3 mm, jusqu\xe2\x80\x99\xc3\xa0 22:00");
  assert_string_equal(line(1), "6" DEG " 0" DEG DOT
                      "Averses, rafales 14 m/s");
  assert_string_equal(days(2),
                      "dim. 20 " DASH " dim. 27" DOT "neige lun.");
  g_w.days[2].code = 75;
  assert_string_equal(days(2),
                      "dim. 20 " DASH " dim. 27" DOT "neige le 20");
  assert_string_equal(state_text(HOUR(24 * 3 + 15), true, WEATHER_OK),
                      "Date de 3 jours");
  g_w.fetched = FIX_START + 86400;
  assert_string_equal(state_text(HOUR(62), true, WEATHER_OK),
                      "Date de 1 jour");
}

/****************************************************************************
 * Name: test_words_fit
 *
 * Description:
 *   Every text in every language, for every code and with the longest
 *   values there are, within its place's bytes: none is ever cut.
 ****************************************************************************/

static void test_words_fit(void **state)
{
  static FAR const char * const langs[] =
  {
    NULL, "pl", "fr"
  };

  size_t l;
  int code;
  int i;

  g_units.speed  = PNUT_UNIT_KMH;
  g_units.length = PNUT_UNIT_IN;
  for (i = 0; i < WEATHER_HOURS; i++)
    {
      g_w.hours[i].gust = 990;
      g_w.hours[i].wind = 888;
      g_w.hours[i].dir  = 225;
      g_w.hours[i].temp = -555;
    }

  g_w.now.feels = -555;
  g_w.now.wind  = 888;
  g_w.now.dir   = 225;
  g_w.days[1].high = -555;
  g_w.days[1].low  = -888;
  g_w.days[6].high = -555;
  g_w.days[6].low  = -888;
  for (l = 0; l < sizeof(langs) / sizeof(langs[0]); l++)
    {
      slot(langs[l]);
      for (code = 0; code < 100; code++)
        {
          hours(2, 8, code, 2500);
          hours(8, 28, 3, 0);
          g_w.days[1].code = code;
          g_w.days[1].rain = 12345;
          g_w.days[1].snow = 12345;
          g_w.days[1].gust = 990;
          g_w.days[3].code = code;
          assert_true(strlen(change(FIX_NOW)) < DETAIL_MAX);
          assert_true(strlen(tonight(FIX_NOW)) < WEATHER_TEXT_MAX);
          assert_true(strlen(tonight(HOUR(15))) < WEATHER_TEXT_MAX);
          assert_true(strlen(line(1)) < WEATHER_TEXT_MAX);
          assert_true(strlen(detail(1)) < DETAIL_MAX);
          assert_true(strlen(days(2)) < WEATHER_TEXT_MAX);
          assert_true(strlen(note(0, FIX_NOW, 24)) < WEATHER_TEXT_MAX);
          hours(8, 28, code, 2500);
          assert_true(strlen(change(FIX_NOW)) < DETAIL_MAX);
          assert_true(strlen(tonight(FIX_NOW)) < WEATHER_TEXT_MAX);
          g_w.days[1].gust = 0;
          assert_true(strlen(line(1)) < WEATHER_TEXT_MAX);
        }

      hours(0, WEATHER_HOURS, 3, 0);
      hours(2, 3, 61, 2500);
      hours(20, 21, 61, 2500);
      assert_true(strlen(note(0, FIX_NOW, 24)) < WEATHER_TEXT_MAX);
      assert_true(strlen(note(1, FIX_NOW, 24)) < WEATHER_TEXT_MAX);
      assert_true(strlen(note(2, FIX_NOW, 24)) < WEATHER_TEXT_MAX);
      assert_true(strlen(feels(FIX_NOW)) < WEATHER_TEXT_MAX);
      assert_true(strlen(temps(1)) < VALUE_MAX);
      assert_true(strlen(temps(6)) < VALUE_MAX);

      /* A pole's winter in the longest digits: the mark of a less sure day
       * takes the high's degree sign's place
       */

      g_units.temperature = PNUT_UNIT_F;
      assert_string_equal(temps(1), MINUS "68" DEG " " MINUS "128" DEG);
      g_w.days[6].high = -750;
      assert_string_equal(temps(6), "~" MINUS "103 " MINUS "128" DEG);
      assert_true(strlen(temps(6)) < VALUE_MAX);
      g_w.days[6].high = -555;
      g_units.temperature = PNUT_UNIT_C;
      assert_true(strlen(state_text(FIX_NOW, true, 1)) < WEATHER_TEXT_MAX);
      assert_true(strlen(state_text(SAT(14), true, 1)) < WEATHER_TEXT_MAX);
      assert_true(strlen(state_text(HOUR(24 * 9), true, 1)) <
                  WEATHER_TEXT_MAX);
      for (i = 0; i <= WEATHER_FAIL_PHONE; i++)
        {
          assert_true(strlen(weather_fail_text(i)) < 129);
        }
    }

  /* A buffer too small is filled to its end, no further */

  slot("pl");
  memset(g_buf, 'x', sizeof(g_buf));
  weather_tonight_text(&g_w, FIX_NOW, &g_units, g_buf, 8);
  assert_int_equal(strlen(g_buf), 7);
  assert_int_equal(g_buf[8], 'x');
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_words_now, setup, teardown),
    cmocka_unit_test_setup_teardown(test_words_window, setup, teardown),
    cmocka_unit_test_setup_teardown(test_words_steps, setup, teardown),
    cmocka_unit_test_setup_teardown(test_words_days, setup, teardown),
    cmocka_unit_test_setup_teardown(test_words_state, setup, teardown),
    cmocka_unit_test_setup_teardown(test_words_codes, setup, teardown),
    cmocka_unit_test_setup_teardown(test_words_units, setup, teardown),
    cmocka_unit_test_setup_teardown(test_words_numbers, setup, teardown),
    cmocka_unit_test_setup_teardown(test_words_winds, setup, teardown),
    cmocka_unit_test_setup_teardown(test_words_polish, setup, teardown),
    cmocka_unit_test_setup_teardown(test_words_french, setup, teardown),
    cmocka_unit_test_setup_teardown(test_words_fit, setup, teardown)
  };

  return cmocka_run_group_tests_name("weather_words", tests, NULL, NULL);
}

/****************************************************************************
 * pnut-os/tests/unit/weather_fixture.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The made-up forecast of Weather's tests (weather_fixture.h) */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cmocka.h>

#include "weather_fixture.h"
#include "weather_source.h"

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The arrays, an element each time.  An hour's rain and its code are of
 * the hour before their time, as the service gives them: the 0.2 at 17:00
 * fell from 16:00.
 */

static FAR const char * const g_hour_temp =
  "4.2 4.0 3.6 3.1 2.8 2.2 1.9 1.4 1.0 0.8 0.6 0.6 0.4 0.2 0.1 0.0 "
  "-0.2 -0.3 0.1 0.8 1.9 3.2 4.6 5.7 6.1 5.8 5.0 4.1 3.3 2.6 2.0 1.6 "
  "1.1 0.7 0.3 0.0 -0.4 -0.8 -1.1 -1.3 -1.6 -1.7 -1.2 -0.3 0.9 2.2 3.4 "
  "4.3 4.8";
static FAR const char * const g_hour_feels =
  "1.0 0.8 0.2 -0.6 -1.0 -1.8 -2.2 -2.6 -2.9 -3.0 -3.1 -3.2 -3.4 -3.6 "
  "-3.7 -3.9 -4.1 -4.2 -3.7 -2.8 -1.6 0.1 1.8 3.0 3.3 2.9 2.0 0.9 0.0 "
  "-0.8 -1.5 -2.0 -2.5 -3.0 -3.4 -3.7 -4.2 -4.6 -5.0 -5.2 -5.5 -5.6 "
  "-5.0 -4.0 -2.7 -1.2 0.2 1.2 1.7";
static FAR const char * const g_hour_rain =
  "0.70 0.00 0.00 0.20 0.60 0.80 1.20 0.80 0.40 0.00 0.00 0.00 0.00 "
  "0.00 0.00 0.00 0.00 0.00 0.00 0.00 0.00 0.00 0.90 1.10 0.00 0.00 "
  "0.00 0.00 0.00 0.00 0.00 0.00 0.00 0.00 0.00 0.00 0.00 0.00 0.00 "
  "0.00 0.00 0.00 0.00 0.00 0.00 0.00 0.00 0.00 0.00";
static FAR const char * const g_hour_chance =
  "88 5 10 45 70 85 90 80 55 20 10 5 5 5 5 5 5 5 5 10 20 35 60 65 30 15 "
  "10 5 5 5 5 5 5 5 5 5 5 5 5 5 5 5 5 5 5 5 5 5 5";
static FAR const char * const g_hour_code =
  "61 3 3 61 61 63 63 63 61 3 3 3 2 2 1 1 0 0 1 2 2 3 80 81 2 2 3 3 3 "
  "3 3 2 2 1 1 0 0 0 0 0 45 45 45 3 2 2 1 1 2";
static FAR const char * const g_hour_wind =
  "5.12 5.30 5.60 6.10 6.40 6.80 6.20 5.70 5.10 4.60 4.10 3.90 3.60 "
  "3.40 3.30 3.10 3.00 2.90 3.20 3.80 4.60 5.50 6.60 7.20 7.90 7.10 "
  "6.00 5.20 4.50 4.00 3.60 3.20 2.90 2.60 2.40 2.20 2.00 1.90 1.80 "
  "1.70 1.60 1.60 1.90 2.40 3.00 3.70 4.20 4.60 4.90";
static FAR const char * const g_hour_gust =
  "9.90 9.10 9.60 10.20 10.90 11.40 12.10 11.20 10.00 8.90 8.00 7.40 "
  "7.00 6.60 6.30 6.00 5.80 5.70 6.10 7.20 8.80 10.40 12.90 14.20 13.60 "
  "12.00 10.10 8.80 7.60 6.90 6.20 5.60 5.10 4.70 4.30 4.00 3.70 3.50 "
  "3.30 3.10 3.00 3.00 3.60 4.50 5.60 6.80 7.70 8.40 8.80";
static FAR const char * const g_hour_dir =
  "270 268 265 262 260 258 255 255 257 260 264 268 272 275 278 280 282 "
  "284 280 275 268 260 252 248 245 250 256 262 268 274 280 286 292 298 "
  "304 310 316 322 328 334 340 346 352 358 0 360 6 12 18";

static FAR const char * const g_day_code =
  "63 81 3 71 0 2 61 3 95 1";
static FAR const char * const g_day_high =
  "5.1 6.1 4.9 1.8 0.6 2.9 4.4 5.2 6.0 5.5";
static FAR const char * const g_day_low =
  "0.6 -0.3 -1.2 -2.1 -5.2 -1.8 0.2 1.1 1.9 0.4";
static FAR const char * const g_day_rain =
  "4.00 2.00 0.00 2.90 0.00 0.00 1.30 0.00 11.60 0.00";
static FAR const char * const g_day_snow =
  "0.00 0.00 0.00 2.03 0.00 0.00 0.00 0.00 0.00 0.00";
static FAR const char * const g_day_chance =
  "90 65 12 71 3 8 55 14 48 9";
static FAR const char * const g_day_wind =
  "6.80 7.90 4.10 5.00 2.20 3.10 5.90 4.40 9.60 3.70";
static FAR const char * const g_day_gust =
  "12.10 14.20 7.70 9.40 4.10 6.00 10.80 8.30 19.40 7.10";
static FAR const char * const g_day_dir =
  "258 250 300 350 20 90 180 210 225 270";

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR const struct fix_patch_s *
patch(FAR const struct fix_patch_s *patches, int n, FAR const char *at)
{
  int i;

  for (i = 0; i < n; i++)
    {
      if (strcmp(patches[i].at, at) == 0)
        {
          return &patches[i];
        }
    }

  return NULL;
}

/* What stands between a member or an element and what is before it */

static FAR const char *comma(FAR const char *buf)
{
  char c = *(buf - 1);

  return c == '{' || c == '[' ? "" : ",";
}

/* An array of a section: its elements words apart, or, words NULL, times
 * from t, each step on
 */

static size_t put(FAR char *buf, FAR const struct fix_patch_s *patches,
                  int n, FAR const char *section, FAR const char *key,
                  FAR const char *words, int64_t t, int64_t step,
                  int count)
{
  FAR const struct fix_patch_s *p;
  FAR char *out = buf;
  char at[96];
  char word[32];
  int len;
  int i;

  snprintf(at, sizeof(at), "%s/%s", section, key);
  p = patch(patches, n, at);
  if (p != NULL && p->with == NULL)
    {
      return 0;
    }

  out += sprintf(out, "%s\"%s\":", comma(buf), key);
  if (p != NULL)
    {
      return out - buf + sprintf(out, "%s", p->with);
    }

  *out++ = '[';
  for (i = 0; i < count; i++)
    {
      if (words != NULL)
        {
          assert_int_equal(sscanf(words, "%31s%n", word, &len), 1);
          words += len;
        }
      else
        {
          snprintf(word, sizeof(word), "%lld", (long long)(t + i * step));
        }

      snprintf(at, sizeof(at), "%s/%s/%d", section, key, i);
      p = patch(patches, n, at);
      if (p == NULL || p->with != NULL)
        {
          out += sprintf(out, "%s%s", comma(out),
                         p != NULL ? p->with : word);
        }
    }

  /* As many elements written by hand as the array has */

  assert_true(words == NULL || sscanf(words, "%31s", word) != 1);
  *out++ = ']';
  *out = '\0';
  return out - buf;
}

/* A member of the reply, or of "current": its value as written */

static size_t member(FAR char *buf, FAR const struct fix_patch_s *patches,
                     int n, FAR const char *section, FAR const char *key,
                     FAR const char *value)
{
  FAR const struct fix_patch_s *p;
  char at[96];

  snprintf(at, sizeof(at), "%s%s%s", section, section[0] != '\0' ? "/" : "",
           key);
  p = patch(patches, n, at);
  if (p != NULL && p->with == NULL)
    {
      return 0;
    }

  return sprintf(buf, "%s\"%s\":%s", comma(buf), key,
                 p != NULL ? p->with : value);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

size_t fix_json(FAR char *buf, FAR const struct fix_patch_s *patches,
                int n)
{
  FAR const struct fix_patch_s *p;
  FAR char *b = buf;

  b += sprintf(b, "{");
  b += member(b, patches, n, "", "latitude", "-12.337964");
  b += member(b, patches, n, "", "longitude", "-111.09756");
  b += member(b, patches, n, "", "generationtime_ms", "1.5");
  b += member(b, patches, n, "", "utc_offset_seconds", "3600");
  b += member(b, patches, n, "", "timezone", "\"Etc/GMT-1\"");
  b += member(b, patches, n, "", "timezone_abbreviation", "\"GMT+1\"");
  b += member(b, patches, n, "", "elevation", "321.0");
  b += member(b, patches, n, "", "current_units",
              "{\"time\":\"unixtime\",\"interval\":\"seconds\","
              "\"temperature_2m\":\"\xc2\xb0""C\",\"is_day\":\"\"}");

  p = patch(patches, n, "current");
  if (p == NULL)
    {
      b += sprintf(b, ",\"current\":{");
      b += member(b, patches, n, "current", "time", "1797598800");
      b += member(b, patches, n, "current", "interval", "900");
      b += member(b, patches, n, "current", "temperature_2m", "4.1");
      b += member(b, patches, n, "current", "apparent_temperature", "0.9");
      b += member(b, patches, n, "current", "weather_code", "3");
      b += member(b, patches, n, "current", "wind_speed_10m", "5.12");
      b += member(b, patches, n, "current", "wind_direction_10m", "269");
      b += member(b, patches, n, "current", "wind_gusts_10m", "9.00");
      b += member(b, patches, n, "current", "is_day", "1");
      b += sprintf(b, "}");
    }
  else if (p->with != NULL)
    {
      b += sprintf(b, ",\"current\":%s", p->with);
    }

  p = patch(patches, n, "hourly");
  if (p == NULL)
    {
      b += sprintf(b, ",\"hourly\":{");
      b += put(b, patches, n, "hourly", "time", NULL, FIX_START, 3600, 49);
      b += put(b, patches, n, "hourly", "temperature_2m", g_hour_temp, 0, 0,
               49);
      b += put(b, patches, n, "hourly", "apparent_temperature",
               g_hour_feels, 0, 0, 49);
      b += put(b, patches, n, "hourly", "precipitation", g_hour_rain, 0, 0,
               49);
      b += put(b, patches, n, "hourly", "precipitation_probability",
               g_hour_chance, 0, 0, 49);
      b += put(b, patches, n, "hourly", "weather_code", g_hour_code, 0, 0,
               49);
      b += put(b, patches, n, "hourly", "wind_speed_10m", g_hour_wind, 0, 0,
               49);
      b += put(b, patches, n, "hourly", "wind_gusts_10m", g_hour_gust, 0, 0,
               49);
      b += put(b, patches, n, "hourly", "wind_direction_10m", g_hour_dir, 0,
               0, 49);
      b += sprintf(b, "}");
    }
  else if (p->with != NULL)
    {
      b += sprintf(b, ",\"hourly\":%s", p->with);
    }

  p = patch(patches, n, "daily");
  if (p == NULL)
    {
      b += sprintf(b, ",\"daily\":{");
      b += put(b, patches, n, "daily", "time", NULL, FIX_DAY, 86400, 10);
      b += put(b, patches, n, "daily", "weather_code", g_day_code, 0, 0,
               10);
      b += put(b, patches, n, "daily", "temperature_2m_max", g_day_high, 0,
               0, 10);
      b += put(b, patches, n, "daily", "temperature_2m_min", g_day_low, 0,
               0, 10);
      b += put(b, patches, n, "daily", "precipitation_sum", g_day_rain, 0,
               0, 10);
      b += put(b, patches, n, "daily", "snowfall_sum", g_day_snow, 0, 0,
               10);
      b += put(b, patches, n, "daily", "precipitation_probability_max",
               g_day_chance, 0, 0, 10);
      b += put(b, patches, n, "daily", "wind_speed_10m_max", g_day_wind, 0,
               0, 10);
      b += put(b, patches, n, "daily", "wind_gusts_10m_max", g_day_gust, 0,
               0, 10);
      b += put(b, patches, n, "daily", "wind_direction_10m_dominant",
               g_day_dir, 0, 0, 10);
      b += put(b, patches, n, "daily", "sunrise", NULL, FIX_DAY + 29280,
               86450, 10);
      b += put(b, patches, n, "daily", "sunset", NULL, FIX_DAY + 57240,
               86420, 10);
      b += sprintf(b, "}");
    }
  else if (p->with != NULL)
    {
      b += sprintf(b, ",\"daily\":%s", p->with);
    }

  b += sprintf(b, "}");
  assert_true(b - buf < FIX_JSON_MAX);
  return b - buf;
}

void fix_weather(FAR struct weather_s *w)
{
  FAR const struct weather_source_s *s = weather_source();
  FAR char *json = malloc(FIX_JSON_MAX);
  FAR void *reader = malloc(s->reader_size);
  size_t len;

  assert_non_null(json);
  assert_non_null(reader);
  len = fix_json(json, NULL, 0);
  s->forecast_begin(reader, w);
  assert_int_equal(s->feed(reader, (FAR const uint8_t *)json, len), 0);
  assert_int_equal(s->end(reader), 0);
  w->fetched = FIX_NOW;
  w->lat     = FIX_LAT;
  w->lon     = FIX_LON;
  w->height  = FIX_HEIGHT;
  w->source  = s->id;
  assert_int_equal(weather_check(w, FIX_NOW), 0);
  free(reader);
  free(json);
}

void fix_place(FAR struct weather_place_s *place)
{
  memset(place, 0, sizeof(*place));
  place->id     = 1;
  place->lat    = FIX_LAT;
  place->lon    = FIX_LON;
  place->height = FIX_HEIGHT;
  strcpy(place->name, "Exampleton");
  strcpy(place->region, "Mock Coast, Testland");
}

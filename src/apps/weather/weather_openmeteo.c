/****************************************************************************
 * pnut-os/src/apps/weather/weather_openmeteo.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The first source (weather_source.h): Open-Meteo's forecast, and its
 * place search, over plain HTTP, read as they come (pnut/json.h).  What is
 * the service's own stays here:
 *
 * - An hour's rain, its chance, its gusts and a code of rain or snow are
 *   of the hour before their time; temperatures, wind and a code of sky or
 *   fog are of the instant.  The record's hour i runs from its start on,
 *   so the first kind comes from the time after, and an hour more than the
 *   record holds is asked for.
 * - A day with no sun has its sunrise and sunset both at its start, one
 *   with no night has them a day apart: the record's form as it is.
 * - A search that finds nothing answers without "results".  A name it does
 *   not have in the language asked for, it gives in another.
 *
 * It logs nothing: a URL carries a position, or the owner's words.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/http.h>
#include <pnut/json.h>

#include "dates.h"
#include "weather_source.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define OM_FORECAST_HOST  "api.open-meteo.com"
#define OM_SEARCH_HOST    "geocoding-api.open-meteo.com"

#define OM_HOURS          (WEATHER_HOURS + 1)

/* What is asked for, after the place: about 630 characters in all, which
 * the library's URLs of 768 hold (RFC 0023)
 */

#define OM_FIELDS \
  "&current=temperature_2m,apparent_temperature,weather_code," \
  "wind_speed_10m,wind_direction_10m,wind_gusts_10m,is_day" \
  "&hourly=temperature_2m,apparent_temperature,precipitation," \
  "precipitation_probability,weather_code,wind_speed_10m," \
  "wind_gusts_10m,wind_direction_10m&forecast_hours=%d" \
  "&daily=weather_code,temperature_2m_max,temperature_2m_min," \
  "precipitation_sum,snowfall_sum,precipitation_probability_max," \
  "wind_speed_10m_max,wind_gusts_10m_max,wind_direction_10m_dominant," \
  "sunrise,sunset&forecast_days=%d" \
  "&timezone=auto&timeformat=unixtime&wind_speed_unit=ms"

/* A code that is a number, but none of WMO's: kept as one not known */

#define OM_CODE_ODD       (WEATHER_NO_CODE - 1)

/* No time is after this, the year 9999's end: with one far past it, the
 * sums made with times would not hold
 */

#define OM_TIME_MAX       INT64_C(253402300799)

/* The longest day there is, when the clocks go back */

#define OM_DAY_MAX        (WEATHER_DAY + WEATHER_HOUR)

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* How a value is kept: its record's type, scale and range */

enum om_kind_e
{
  OM_TEMP = 0,                    /* int16_t, tenths */
  OM_TENTHS,                      /* uint16_t, tenths: rain, snow, wind */
  OM_DIR,                         /* uint16_t, degrees */
  OM_CHANCE,                      /* uint8_t, percent */
  OM_CODE,                        /* uint8_t */
  OM_TIME                         /* int64_t */
};

/* A field of the service's: its key, where the record keeps it, and how */

struct om_field_s
{
  FAR const char *key;
  uint16_t at;
  uint8_t kind;
  bool before;                    /* Of the hour before its time */
};

struct om_reader_s
{
  struct pnut_json_s json;        /* First */
  bool search;
  bool answered;                  /* A search's answer, its places or not */

  /* A forecast's */

  FAR struct weather_s *w;
  bool offset;                    /* The UTC offset given */
  int hours;                      /* Times given, in order, from the first */
  int days;
  int64_t day;                    /* The first day's start */
  uint8_t codes[OM_HOURS];        /* As given, by their times */

  /* A search's: the place being read */

  FAR struct weather_matches_s *m;
  struct weather_place_s cur;
  char country[WEATHER_NAME_MAX];
  bool lat;
  bool lon;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const char * const g_om_hosts[] =
{
  OM_FORECAST_HOST, OM_SEARCH_HOST
};

#define NOW(f)   offsetof(struct weather_now_s, f)
#define HOUR(f)  offsetof(struct weather_hour_s, f)
#define DAY(f)   offsetof(struct weather_day_s, f)

static const struct om_field_s g_om_now[] =
{
  { "time", NOW(at), OM_TIME, false },
  { "temperature_2m", NOW(temp), OM_TEMP, false },
  { "apparent_temperature", NOW(feels), OM_TEMP, false },
  { "weather_code", NOW(code), OM_CODE, false },
  { "wind_speed_10m", NOW(wind), OM_TENTHS, false },
  { "wind_direction_10m", NOW(dir), OM_DIR, false },
  { "wind_gusts_10m", NOW(gust), OM_TENTHS, false },
  { NULL, 0, 0, false }
};

static const struct om_field_s g_om_hour[] =
{
  { "temperature_2m", HOUR(temp), OM_TEMP, false },
  { "apparent_temperature", HOUR(feels), OM_TEMP, false },
  { "precipitation", HOUR(rain), OM_TENTHS, true },
  { "precipitation_probability", HOUR(chance), OM_CHANCE, true },
  { "wind_speed_10m", HOUR(wind), OM_TENTHS, false },
  { "wind_gusts_10m", HOUR(gust), OM_TENTHS, true },
  { "wind_direction_10m", HOUR(dir), OM_DIR, false },
  { NULL, 0, 0, false }
};

static const struct om_field_s g_om_day[] =
{
  { "weather_code", DAY(code), OM_CODE, false },
  { "temperature_2m_max", DAY(high), OM_TEMP, false },
  { "temperature_2m_min", DAY(low), OM_TEMP, false },
  { "precipitation_sum", DAY(rain), OM_TENTHS, false },
  { "snowfall_sum", DAY(snow), OM_TENTHS, false },
  { "precipitation_probability_max", DAY(chance), OM_CHANCE, false },
  { "wind_speed_10m_max", DAY(wind), OM_TENTHS, false },
  { "wind_gusts_10m_max", DAY(gust), OM_TENTHS, false },
  { "wind_direction_10m_dominant", DAY(dir), OM_DIR, false },
  { "sunrise", DAY(sunrise), OM_TIME, false },
  { "sunset", DAY(sunset), OM_TIME, false },
  { NULL, 0, 0, false }
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The number given, with decimals, if it is one from min to max */

static bool om_number(FAR const struct pnut_json_s *json, int decimals,
                      int32_t min, int32_t max, FAR int32_t *v)
{
  return pnut_json_fixed(json, decimals, v) == OK && *v >= min &&
         *v <= max;
}

/* A time, seconds since 1970: past 2038 too, so not pnut_json_fixed()'s */

static bool om_time(FAR const struct pnut_json_s *json, FAR int64_t *t)
{
  FAR char *end;

  if (json->type != PNUT_JSON_NUMBER)
    {
      return false;
    }

  *t = strtoll(json->value, &end, 10);
  return end != json->value && *end == '\0' && *t > 0 && *t <= OM_TIME_MAX;
}

/* A value into its place in the record; one that is null, not a number or
 * out of any weather's range is left as not given
 */

static void om_keep(FAR const struct pnut_json_s *json, int kind,
                    FAR void *to)
{
  int64_t t;
  int32_t v;

  switch (kind)
    {
      case OM_TEMP:
        if (om_number(json, 1, -1000, 700, &v))
          {
            *(FAR int16_t *)to = (int16_t)v;
          }
        break;

      case OM_TENTHS:
        if (om_number(json, 1, 0, 30000, &v))
          {
            *(FAR uint16_t *)to = (uint16_t)v;
          }
        break;

      case OM_DIR:
        if (om_number(json, 0, 0, 360, &v))
          {
            *(FAR uint16_t *)to = (uint16_t)(v % 360);
          }
        break;

      case OM_CHANCE:
        if (om_number(json, 0, 0, 100, &v))
          {
            *(FAR uint8_t *)to = (uint8_t)v;
          }
        break;

      case OM_CODE:
        if (json->type == PNUT_JSON_NUMBER)
          {
            *(FAR uint8_t *)to = om_number(json, 0, 0, 99, &v) ?
                                 (uint8_t)v : OM_CODE_ODD;
          }
        break;

      case OM_TIME:
        if (om_time(json, &t))
          {
            *(FAR int64_t *)to = t;
          }
        break;
    }
}

static FAR const struct om_field_s *
om_find(FAR const struct om_field_s *fields, FAR const char *key)
{
  for (; fields->key != NULL; fields++)
    {
      if (strcmp(fields->key, key) == 0)
        {
          return fields;
        }
    }

  return NULL;
}

/* A value of "hourly": the array's name, the time it is of */

static int om_hour(FAR struct om_reader_s *r, FAR const char *key, int i)
{
  FAR const struct om_field_s *field;
  int64_t t;

  if (i >= OM_HOURS)
    {
      return OK;
    }

  if (strcmp(key, "time") == 0)
    {
      if (!om_time(&r->json, &t) ||
          (i > 0 && t != r->w->start + (int64_t)i * WEATHER_HOUR))
        {
          return -EBADMSG;
        }

      r->w->start = i == 0 ? t : r->w->start;
      r->hours++;
      return OK;
    }

  if (strcmp(key, "weather_code") == 0)
    {
      om_keep(&r->json, OM_CODE, &r->codes[i]);
      return OK;
    }

  field = om_find(g_om_hour, key);
  if (field != NULL)
    {
      i -= field->before ? 1 : 0;
      if (i >= 0 && i < WEATHER_HOURS)
        {
          om_keep(&r->json, field->kind,
                  (FAR char *)&r->w->hours[i] + field->at);
        }
    }

  return OK;
}

/* A value of "daily".  Days are a day apart, but for an hour when the
 * clocks change there.
 */

static int om_day(FAR struct om_reader_s *r, FAR const char *key, int i)
{
  FAR const struct om_field_s *field;
  int64_t t;

  if (i >= WEATHER_DAYS)
    {
      return OK;
    }

  if (strcmp(key, "time") == 0)
    {
      if (!om_time(&r->json, &t))
        {
          return -EBADMSG;
        }

      r->day = i == 0 ? t : r->day;
      if (llabs(t - r->day - (int64_t)i * WEATHER_DAY) > WEATHER_HOUR)
        {
          return -EBADMSG;
        }

      r->days++;
      return OK;
    }

  field = om_find(g_om_day, key);
  if (field != NULL)
    {
      om_keep(&r->json, field->kind,
              (FAR char *)&r->w->days[i] + field->at);
    }

  return OK;
}

static int om_now(FAR struct om_reader_s *r, FAR const char *key)
{
  FAR const struct om_field_s *field;
  int32_t v;

  if (strcmp(key, "is_day") == 0)
    {
      r->w->now.day = om_number(&r->json, 0, 1, 1, &v);
      return OK;
    }

  field = om_find(g_om_now, key);
  if (field != NULL)
    {
      om_keep(&r->json, field->kind, (FAR char *)&r->w->now + field->at);
    }

  return OK;
}

/* The forecast's own members */

static int om_top(FAR struct om_reader_s *r, FAR const char *key)
{
  FAR const struct pnut_json_s *json = &r->json;
  int32_t v;

  if (strcmp(key, "utc_offset_seconds") == 0)
    {
      if (pnut_json_fixed(json, 0, &v) == OK)
        {
          r->w->offset = v;
          r->offset = true;
        }
    }
  else if (strcmp(key, "timezone") == 0)
    {
      if (json->type == PNUT_JSON_STRING && !json->cut &&
          json->len < sizeof(r->w->zone))
        {
          strcpy(r->w->zone, json->value);
        }
    }

  return OK;
}

/* Text of the service's to show: its control characters as spaces, cut
 * at a whole character
 */

static void om_text(FAR char *dst, size_t size, FAR const char *src)
{
  size_t len = strlen(src);
  size_t i;

  if (len >= size)
    {
      len = size - 1;
      while (len > 0 && ((uint8_t)src[len] & 0xc0) == 0x80)
        {
          len--;
        }
    }

  for (i = 0; i < len; i++)
    {
      dst[i] = (uint8_t)src[i] < 0x20 || src[i] == 0x7f ? ' ' : src[i];
    }

  dst[len] = '\0';
}

/* A member of a place found */

static void om_place(FAR struct om_reader_s *r, FAR const char *key)
{
  FAR const struct pnut_json_s *json = &r->json;
  int32_t v;

  if (json->type == PNUT_JSON_STRING)
    {
      if (strcmp(key, "name") == 0)
        {
          om_text(r->cur.name, sizeof(r->cur.name), json->value);
        }
      else if (strcmp(key, "admin1") == 0)
        {
          om_text(r->cur.region, sizeof(r->cur.region), json->value);
        }
      else if (strcmp(key, "country") == 0)
        {
          om_text(r->country, sizeof(r->country), json->value);
        }
    }
  else if (strcmp(key, "latitude") == 0)
    {
      r->lat = om_number(json, 2, -90 * WEATHER_DEGREE, 90 * WEATHER_DEGREE,
                         &v);
      r->cur.lat = r->lat ? (int16_t)v : 0;
    }
  else if (strcmp(key, "longitude") == 0)
    {
      r->lon = om_number(json, 2, -180 * WEATHER_DEGREE,
                         180 * WEATHER_DEGREE, &v);
      r->cur.lon = r->lon ? (int16_t)v : 0;
    }
  else if (strcmp(key, "elevation") == 0)
    {
      r->cur.height = om_number(json, 0, -500, 9000, &v) ?
                      (int16_t)v : WEATHER_NO_HEIGHT;
    }
}

static void om_place_begin(FAR struct om_reader_s *r)
{
  memset(&r->cur, 0, sizeof(r->cur));
  r->cur.height = WEATHER_NO_HEIGHT;
  r->country[0] = '\0';
  r->lat = false;
  r->lon = false;
}

/* A place read whole: kept if it has a name and a position; its region
 * "Region, Country", or the one it has
 */

static void om_place_end(FAR struct om_reader_s *r)
{
  char both[2 * WEATHER_NAME_MAX + 2];

  if (r->cur.name[0] == '\0' || !r->lat || !r->lon ||
      r->m->count >= WEATHER_MATCHES)
    {
      return;
    }

  snprintf(both, sizeof(both), "%s%s%s", r->cur.region,
           r->cur.region[0] != '\0' && r->country[0] != '\0' ? ", " : "",
           r->country);
  om_text(r->cur.region, sizeof(r->cur.region), both);
  r->m->places[r->m->count++] = r->cur;
}

/* The reader's events */

static int om_event(FAR void *arg, FAR const struct pnut_json_s *json,
                    enum pnut_json_event_e event)
{
  FAR struct om_reader_s *r = arg;
  FAR const char *section;
  FAR const char *key;

  if (json->depth == 0)
    {
      return json->type == PNUT_JSON_OBJECT ? OK : -EBADMSG;
    }

  section = pnut_json_key(json, 0);
  if (json->path[0].cut)
    {
      return OK;
    }

  if (json->depth == 1)
    {
      /* {"error": true, "reason": "..."}, with a 400 as a rule */

      if (json->type == PNUT_JSON_TRUE && strcmp(section, "error") == 0)
        {
          return -EBADMSG;
        }

      r->answered = r->answered || strcmp(section, "results") == 0 ||
                    strcmp(section, "generationtime_ms") == 0;
      return r->search || event != PNUT_JSON_VALUE ? OK :
             om_top(r, section);
    }

  if (r->search)
    {
      if (strcmp(section, "results") != 0 || !json->path[1].array)
        {
          return OK;
        }

      if (json->depth == 2 && json->type == PNUT_JSON_OBJECT)
        {
          event == PNUT_JSON_BEGIN ? om_place_begin(r) : om_place_end(r);
        }
      else if (json->depth == 3 && event == PNUT_JSON_VALUE &&
               !json->path[2].array)
        {
          om_place(r, json->path[2].key);
        }

      return OK;
    }

  key = pnut_json_key(json, 1);
  if (event != PNUT_JSON_VALUE || key == NULL || json->path[1].cut)
    {
      return OK;
    }

  if (json->depth == 2)
    {
      return strcmp(section, "current") == 0 ? om_now(r, key) : OK;
    }

  if (json->depth == 3 && json->path[2].array)
    {
      return strcmp(section, "hourly") == 0 ?
               om_hour(r, key, json->path[2].index) :
             strcmp(section, "daily") == 0 ?
               om_day(r, key, json->path[2].index) : OK;
    }

  return OK;
}

/* A code of rain or snow, which is of the hour before its time */

static bool om_fallen(uint8_t code)
{
  return code >= 50 && code <= 99;
}

/* The hours' codes: what falls in the hour, or else the sky as it starts
 * (as it ends, when the code at its start is of rain that has passed)
 */

static void om_codes(FAR struct om_reader_s *r)
{
  uint8_t before;
  uint8_t after;
  int i;

  for (i = 0; i < WEATHER_HOURS; i++)
    {
      before = r->codes[i];
      after  = r->codes[i + 1];
      r->w->hours[i].code = om_fallen(after) || om_fallen(before) ||
                            after == WEATHER_NO_CODE ||
                            before == WEATHER_NO_CODE ? after : before;
    }
}

/* The days' suns: one that rises on another day, or is up for longer than a
 * day has, is as none given.  A day starts an hour off where r->day says
 * when the clocks have changed since the first; near a pole the sun may set
 * after midnight.
 */

static void om_suns(FAR struct om_reader_s *r)
{
  FAR struct weather_day_s *d;
  int64_t start;
  int i;

  for (i = 0; i < WEATHER_DAYS; i++)
    {
      d     = &r->w->days[i];
      start = r->day + (int64_t)i * WEATHER_DAY;
      if (d->sunrise < start - WEATHER_HOUR ||
          d->sunrise > start + OM_DAY_MAX || d->sunset < d->sunrise ||
          d->sunset > d->sunrise + OM_DAY_MAX)
        {
          d->sunrise = 0;
          d->sunset  = 0;
        }
    }
}

/* The source's functions ***************************************************/

static int om_forecast_url(FAR const struct weather_place_s *place,
                           FAR char *url, size_t size)
{
  char height[24] = "";
  int n;

  if (place->height != WEATHER_NO_HEIGHT)
    {
      snprintf(height, sizeof(height), "&elevation=%d", place->height);
    }

  n = snprintf(url, size, "http://" OM_FORECAST_HOST "/v1/forecast"
               "?latitude=%s%d.%02d&longitude=%s%d.%02d%s" OM_FIELDS,
               place->lat < 0 ? "-" : "", abs(place->lat) / WEATHER_DEGREE,
               abs(place->lat) % WEATHER_DEGREE,
               place->lon < 0 ? "-" : "", abs(place->lon) / WEATHER_DEGREE,
               abs(place->lon) % WEATHER_DEGREE, height,
               OM_HOURS, WEATHER_DAYS);
  return n < 0 || (size_t)n >= size ? -ENAMETOOLONG : OK;
}

static int om_search_url(FAR const char *words, FAR const char *lang,
                         FAR char *url, size_t size)
{
  int n;
  int ret;

  n = snprintf(url, size, "http://" OM_SEARCH_HOST "/v1/search?count=%d"
               "&format=json&language=%s&name=", WEATHER_MATCHES, lang);
  if (n < 0 || (size_t)n >= size)
    {
      return -ENAMETOOLONG;
    }

  ret = pnut_http_escape(url + n, size - n, words);
  return ret < 0 ? ret : OK;
}

static void om_forecast_begin(FAR void *reader, FAR struct weather_s *w)
{
  FAR struct om_reader_s *r = reader;

  memset(r, 0, sizeof(*r));
  memset(r->codes, WEATHER_NO_CODE, sizeof(r->codes));
  weather_clear(w);
  r->w = w;
  pnut_json_init(&r->json, om_event, r);
}

static void om_search_begin(FAR void *reader,
                            FAR struct weather_matches_s *m)
{
  FAR struct om_reader_s *r = reader;

  memset(r, 0, sizeof(*r));
  memset(m, 0, sizeof(*m));
  r->search = true;
  r->m = m;
  pnut_json_init(&r->json, om_event, r);
}

static int om_feed(FAR void *reader, FAR const uint8_t *data, size_t len)
{
  FAR struct om_reader_s *r = reader;
  int ret = pnut_json_feed(&r->json, (FAR const char *)data, len);

  return ret < 0 ? ret : OK;      /* 1: ended, what follows not read */
}

static int om_end(FAR void *reader)
{
  FAR struct om_reader_s *r = reader;
  int64_t local;
  int ret;

  ret = pnut_json_finish(&r->json);
  if (ret < 0)
    {
      return ret;
    }

  if (r->search)
    {
      return r->answered ? OK : -EBADMSG;
    }

  if (!r->offset || r->hours != OM_HOURS || r->days != WEATHER_DAYS)
    {
      return -EBADMSG;
    }

  om_codes(r);
  om_suns(r);

  /* The first day's date, from its noon: its start may be an hour off
   * midnight when the clocks change there
   */

  local = r->day + r->w->offset + WEATHER_DAY / 2;
  r->w->date = dates_date((int32_t)(local / WEATHER_DAY));
  return OK;
}

/****************************************************************************
 * Public Data
 ****************************************************************************/

const struct weather_source_s g_weather_openmeteo =
{
  .id             = WEATHER_SOURCE_OPENMETEO,
  .credit         = "Open-Meteo.com",
  .licence        = "CC BY 4.0",
  .places         = "GeoNames",
  .hosts          = g_om_hosts,
  .nhosts         = sizeof(g_om_hosts) / sizeof(g_om_hosts[0]),
  .reader_size    = sizeof(struct om_reader_s),
  .forecast_url   = om_forecast_url,
  .search_url     = om_search_url,
  .forecast_begin = om_forecast_begin,
  .search_begin   = om_search_begin,
  .feed           = om_feed,
  .end            = om_end
};

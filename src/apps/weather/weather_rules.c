/****************************************************************************
 * pnut-os/src/apps/weather/weather_rules.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What a forecast says (weather_rules.h).  An hour is wet when its code
 * is of something that falls: the service's own judgement, where a trace
 * of rain in the numbers is none.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <string.h>

#include <pnut/tz.h>

#include "dates.h"
#include "weather_rules.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* New snow from its water, 7 cm for 10 mm, as Open-Meteo reckons it and
 * near enough for any: for the hours, whose snow is given as water
 */

#define RULES_SNOW(water)  ((uint32_t)(water) * 7 / 10)

/* A day whose sun does not set, by its times */

#define RULES_ALL_DAY      (WEATHER_DAY - 60)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct rules_code_s
{
  uint8_t code;
  uint8_t kind;
  uint8_t strength;
  FAR const char *icon;
  FAR const char *night;          /* The icon by night; NULL: the same */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* WMO's codes, every one the services document (Open-Meteo's list) */

static const struct rules_code_s g_rules_codes[] =
{
  { 0, WEATHER_DRY, 0, "wx-clear-day", "wx-clear-night" },
  { 1, WEATHER_DRY, 0, "wx-clear-day", "wx-clear-night" },
  { 2, WEATHER_DRY, 0, "wx-partly-day", "wx-partly-night" },
  { 3, WEATHER_DRY, 0, "wx-cloudy", NULL },
  { 45, WEATHER_DRY, 0, "wx-fog", NULL },
  { 48, WEATHER_DRY, 0, "wx-fog", NULL },
  { 51, WEATHER_DRIZZLE, 0, "wx-drizzle", NULL },
  { 53, WEATHER_DRIZZLE, 1, "wx-drizzle", NULL },
  { 55, WEATHER_DRIZZLE, 2, "wx-drizzle", NULL },
  { 56, WEATHER_FREEZING, 0, "wx-freezing", NULL },
  { 57, WEATHER_FREEZING, 1, "wx-freezing", NULL },
  { 61, WEATHER_RAIN, 0, "wx-rain", NULL },
  { 63, WEATHER_RAIN, 1, "wx-rain", NULL },
  { 65, WEATHER_RAIN, 2, "wx-rain", NULL },
  { 66, WEATHER_FREEZING, 1, "wx-freezing", NULL },
  { 67, WEATHER_FREEZING, 2, "wx-freezing", NULL },
  { 71, WEATHER_SNOW, 0, "wx-snow", NULL },
  { 73, WEATHER_SNOW, 1, "wx-snow", NULL },
  { 75, WEATHER_SNOW, 2, "wx-snow", NULL },
  { 77, WEATHER_SNOW, 0, "wx-snow", NULL },
  { 80, WEATHER_SHOWERS, 0, "wx-showers-day", "wx-showers-night" },
  { 81, WEATHER_SHOWERS, 1, "wx-showers-day", "wx-showers-night" },
  { 82, WEATHER_SHOWERS, 2, "wx-showers-day", "wx-showers-night" },
  { 85, WEATHER_SNOW, 0, "wx-snow", NULL },
  { 86, WEATHER_SNOW, 2, "wx-snow", NULL },
  { 95, WEATHER_THUNDER, 0, "wx-thunder", NULL },
  { 96, WEATHER_THUNDER, 1, "wx-thunder", NULL },
  { 97, WEATHER_THUNDER, 2, "wx-thunder", NULL },
  { 99, WEATHER_THUNDER, 2, "wx-thunder", NULL }
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR const struct rules_code_s *rules_code(uint8_t code)
{
  size_t i;

  for (i = 0; i < sizeof(g_rules_codes) / sizeof(g_rules_codes[0]); i++)
    {
      if (g_rules_codes[i].code == code)
        {
          return &g_rules_codes[i];
        }
    }

  return NULL;
}

/* Divided, rounded down below zero too */

static int64_t rules_floor(int64_t a, int64_t b)
{
  int64_t q = a / b;

  return a % b < 0 ? q - 1 : q;
}

/* The index of the hour an instant is in; the first, for a clock a little
 * behind the forecast's; -1 for one further back, WEATHER_HOURS or more
 * past the last
 */

static int64_t rules_hour(FAR const struct weather_s *w, int64_t at)
{
  int64_t i = rules_floor(at - w->start, WEATHER_HOUR);

  return i >= 0 ? i : at >= w->start - WEATHER_CLOCK_SLACK ? 0 : -1;
}

static int64_t rules_start(FAR const struct weather_s *w, int i)
{
  return w->start + (int64_t)i * WEATHER_HOUR;
}

/* The instant of an hour of a day there, days since 1970 */

static int64_t rules_wall(FAR const struct weather_s *w, int32_t day,
                          int hour)
{
  int64_t wall = (int64_t)day * WEATHER_DAY + hour * WEATHER_HOUR;
  struct tm tm;

  return wall - weather_local(w, wall - w->offset, &tm);
}

/* Kinds that sound the same change into each other: rain, showers and
 * drizzle
 */

static bool rules_same(uint8_t a, uint8_t b)
{
  return a == b || (a != WEATHER_DRY && b != WEATHER_DRY &&
                    a <= WEATHER_RAIN && b <= WEATHER_RAIN);
}

/* Whether a day has the sun's times, and rises and sets by them */

static bool rules_sun(FAR const struct weather_day_s *d)
{
  return d->sunrise != 0 && d->sunset >= d->sunrise;
}

static bool rules_sun_moves(FAR const struct weather_day_s *d)
{
  return rules_sun(d) && d->sunset > d->sunrise &&
         d->sunset - d->sunrise < RULES_ALL_DAY;
}

static uint16_t rules_amount(uint32_t amount)
{
  return amount >= WEATHER_NO_AMOUNT ? WEATHER_NO_AMOUNT - 1 :
                                       (uint16_t)amount;
}

/* The sky of most of a window's hours */

static uint8_t rules_sky(FAR const struct weather_hour_s *h, int count)
{
  uint8_t code = WEATHER_NO_CODE;
  int most = 0;
  int n;
  int i;
  int j;

  for (i = 0; i < count; i++)
    {
      n = 0;
      for (j = 0; j < count; j++)
        {
          n += h[j].code == h[i].code;
        }

      if (n > most)
        {
          most = n;
          code = h[i].code;
        }
    }

  return code;
}

/* What falls in a window, from its hours */

static void rules_falls(FAR const struct weather_s *w,
                        FAR struct weather_window_s *out)
{
  FAR const struct weather_hour_s *h = &w->hours[out->first];
  uint32_t water = 0;
  uint32_t snow = 0;
  uint16_t most = 0;
  int first = -1;
  int last = -1;
  int wet = 0;
  int kind;
  int i;

  out->code = WEATHER_NO_CODE;
  for (i = 0; i < out->count; i++, h++)
    {
      if (h->chance != WEATHER_NO_CHANCE &&
          (out->chance == WEATHER_NO_CHANCE || h->chance > out->chance))
        {
          out->chance = h->chance;
        }

      kind = weather_kind(h->code);
      if (kind == WEATHER_DRY)
        {
          continue;
        }

      if (kind > out->kind ||
          (kind == out->kind &&
           weather_strength(h->code) > weather_strength(out->code)))
        {
          out->kind = kind;
          out->code = h->code;
        }

      if (h->rain > most)
        {
          most = h->rain;
          out->most = rules_start(w, out->first + i);
        }

      water += h->rain;
      snow  += kind == WEATHER_SNOW ? h->rain : 0;
      first  = first < 0 ? i : first;
      last   = i;
      wet++;
    }

  if (wet == 0)
    {
      out->code = rules_sky(&w->hours[out->first], out->count);
      return;
    }

  out->amount  = rules_amount(out->kind == WEATHER_SNOW ? RULES_SNOW(snow) :
                                                          water);
  out->from    = rules_start(w, out->first + first);
  out->until   = rules_start(w, out->first + last + 1);
  out->already = first == 0;
  out->still   = last == out->count - 1;
  out->broken  = wet * 3 <= (last - first + 1) * 2;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int weather_kind(uint8_t code)
{
  FAR const struct rules_code_s *c = rules_code(code);

  return c != NULL ? c->kind : WEATHER_DRY;
}

int weather_strength(uint8_t code)
{
  FAR const struct rules_code_s *c = rules_code(code);

  return c != NULL ? c->strength : 0;
}

FAR const char *weather_icon(uint8_t code, bool day)
{
  FAR const struct rules_code_s *c = rules_code(code);

  return c == NULL ? "wx-unknown" :
         !day && c->night != NULL ? c->night : c->icon;
}

int weather_age(FAR const struct weather_s *w, int64_t now)
{
  if (w == NULL || weather_today(w, now) < 0)
    {
      return WEATHER_AGE_NONE;
    }

  if (now - w->fetched > WEATHER_HOURS_UNTIL ||
      rules_hour(w, now) >= WEATHER_HOURS)
    {
      return WEATHER_AGE_DAYS;
    }

  return now - w->fetched > WEATHER_OLD_AFTER ? WEATHER_AGE_OLD :
                                                WEATHER_AGE_NEW;
}

bool weather_due(FAR const struct weather_s *w, int64_t now)
{
  return now > 0 && (w == NULL || now - w->fetched > WEATHER_FRESH_FOR ||
                     now < w->fetched - WEATHER_CLOCK_SLACK);
}

bool weather_zone(FAR const struct weather_s *w, FAR struct pnut_tz_s *tz)
{
  FAR const char *rule = w->zone[0] != '\0' ? pnut_tz_find(w->zone) : NULL;
  int32_t offset;
  struct tm tm;

  if (rule == NULL || pnut_tz_parse(rule, tz) != OK)
    {
      return false;
    }

  pnut_tz_local(tz, (time_t)w->now.at, &tm, &offset);
  return offset == w->offset;
}

int32_t weather_local(FAR const struct weather_s *w, int64_t at,
                      FAR struct tm *tm)
{
  struct pnut_tz_s tz;
  int32_t offset;
  time_t t;

  if (weather_zone(w, &tz))
    {
      pnut_tz_local(&tz, (time_t)at, tm, &offset);
      tm->tm_zone = NULL;         /* It would point into tz */
      return offset;
    }

  t = (time_t)(at + w->offset);
  gmtime_r(&t, tm);
  tm->tm_gmtoff = w->offset;
  tm->tm_zone   = NULL;
  return w->offset;
}

uint32_t weather_date(FAR const struct weather_s *w, int64_t at)
{
  struct tm tm;

  weather_local(w, at, &tm);
  return dates_make(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

int weather_today(FAR const struct weather_s *w, int64_t now)
{
  uint32_t date = weather_date(w, now);
  int32_t i;

  if (date == 0 || !dates_valid(w->date))
    {
      return -1;
    }

  i = dates_days(date) - dates_days(w->date);
  if (i < 0 && now >= w->now.at - WEATHER_CLOCK_SLACK)
    {
      return 0;                   /* The clock a little behind, at midnight */
    }

  return i >= 0 && i < WEATHER_DAYS ? (int)i : -1;
}

bool weather_is_day(FAR const struct weather_s *w, int64_t at)
{
  bool known = false;
  struct tm tm;
  int i;

  for (i = 0; i < WEATHER_DAYS; i++)
    {
      if (rules_sun(&w->days[i]))
        {
          known = true;
          if (at >= w->days[i].sunrise && at < w->days[i].sunset)
            {
              return true;
            }
        }
    }

  if (known)
    {
      return false;
    }

  weather_local(w, at, &tm);
  return tm.tm_hour >= WEATHER_NIGHT_TO && tm.tm_hour < WEATHER_NIGHT_FROM;
}

bool weather_now(FAR const struct weather_s *w, int64_t now,
                 FAR struct weather_now_s *out)
{
  FAR const struct weather_hour_s *h;
  int64_t i;

  if (w == NULL)
    {
      return false;
    }

  i = rules_hour(w, now);
  if (i < 0 || i >= WEATHER_HOURS)
    {
      return false;
    }

  if (now < w->now.at + WEATHER_HOUR)
    {
      *out = w->now;
      return true;
    }

  h = &w->hours[i];
  out->at    = rules_start(w, (int)i);
  out->temp  = h->temp;
  out->feels = h->feels;
  out->wind  = h->wind;
  out->gust  = h->gust;
  out->dir   = h->dir;
  out->code  = h->code;
  out->day   = weather_is_day(w, now);
  return true;
}

void weather_change(FAR const struct weather_s *w, int64_t now,
                    FAR struct weather_change_s *out)
{
  int64_t first = rules_hour(w, now);
  uint8_t kind;
  int end;
  int i;

  memset(out, 0, sizeof(*out));
  if (first < 0 || first >= WEATHER_HOURS)
    {
      return;
    }

  out->kind = weather_kind(w->hours[first].code);
  end = first + WEATHER_AHEAD < WEATHER_HOURS ?
        (int)first + WEATHER_AHEAD : WEATHER_HOURS;
  for (i = (int)first + 1; i < end; i++)
    {
      kind = weather_kind(w->hours[i].code);
      if (rules_same(kind, out->kind))
        {
          continue;
        }

      out->at     = rules_start(w, i);
      out->change = kind == WEATHER_DRY ? WEATHER_CHANGE_STOPS :
                    out->kind == WEATHER_DRY ? WEATHER_CHANGE_STARTS :
                                               WEATHER_CHANGE_TURNS;
      out->kind   = kind == WEATHER_DRY ? out->kind : kind;
      return;
    }

  if (out->kind != WEATHER_DRY)
    {
      out->change = WEATHER_CHANGE_STAYS;
      out->at     = rules_start(w, end);
    }
}

void weather_window(FAR const struct weather_s *w, int64_t from, int hours,
                    FAR struct weather_window_s *out)
{
  FAR const struct weather_hour_s *h;
  FAR const struct weather_day_s *d;
  int64_t first;
  int64_t start;
  int64_t end;
  int i;

  memset(out, 0, sizeof(*out));
  out->high   = WEATHER_NO_TEMP;
  out->low    = WEATHER_NO_TEMP;
  out->code   = WEATHER_NO_CODE;
  out->chance = WEATHER_NO_CHANCE;
  out->wind   = WEATHER_NO_WIND;
  out->dir    = WEATHER_NO_DIR;
  out->gust   = WEATHER_NO_WIND;

  first = rules_floor(from - w->start, WEATHER_HOUR);
  if (first < 0)
    {
      hours += first < -WEATHER_HOURS ? -WEATHER_HOURS : (int)first;
      first  = 0;
    }

  if (first >= WEATHER_HOURS || hours <= 0)
    {
      return;
    }

  out->first = (int)first;
  out->count = hours < WEATHER_HOURS - out->first ?
               hours : WEATHER_HOURS - out->first;

  for (i = 0; i < out->count; i++)
    {
      h = &w->hours[out->first + i];
      if (out->low == WEATHER_NO_TEMP || h->temp < out->low)
        {
          out->low = h->temp;
        }

      if (h->temp > out->high)
        {
          out->high = h->temp;
        }

      if (h->wind != WEATHER_NO_WIND &&
          (out->wind == WEATHER_NO_WIND || h->wind > out->wind))
        {
          out->wind = h->wind;
          out->dir  = h->dir;
        }

      if (h->gust != WEATHER_NO_WIND &&
          (out->gust == WEATHER_NO_WIND || h->gust > out->gust))
        {
          out->gust    = h->gust;
          out->gust_at = rules_start(w, out->first + i);
        }
    }

  rules_falls(w, out);

  start = rules_start(w, out->first);
  end   = rules_start(w, out->first + out->count);
  out->day = weather_is_day(w, start);
  for (i = 0; i < WEATHER_DAYS; i++)
    {
      d = &w->days[i];
      out->sun = out->sun || rules_sun(d);
      if (!rules_sun_moves(d))
        {
          continue;
        }

      if (out->sunrise == 0 && d->sunrise >= start && d->sunrise < end)
        {
          out->sunrise = d->sunrise;
        }

      if (out->sunset == 0 && d->sunset >= start && d->sunset < end)
        {
          out->sunset = d->sunset;
        }
    }
}

void weather_tonight(FAR const struct weather_s *w, int64_t now,
                     FAR struct weather_window_s *out)
{
  struct tm tm;
  int64_t from;
  int64_t to;
  int32_t day;

  weather_local(w, now, &tm);
  day = dates_days(dates_make(tm.tm_year + 1900, tm.tm_mon + 1,
                              tm.tm_mday));
  if (tm.tm_hour < WEATHER_NIGHT_TO)
    {
      from = now;
      to   = rules_wall(w, day, WEATHER_NIGHT_TO);
    }
  else
    {
      from = tm.tm_hour >= WEATHER_NIGHT_FROM ? now :
             rules_wall(w, day, WEATHER_NIGHT_FROM);
      to   = rules_wall(w, day + 1, WEATHER_NIGHT_TO);
    }

  /* From the hour's own start, and to the end of the hour it ends in */

  from = w->start + rules_floor(from - w->start, WEATHER_HOUR) *
                    WEATHER_HOUR;
  weather_window(w, from, (int)((to - from + WEATHER_HOUR - 1) /
                                WEATHER_HOUR), out);
}

int64_t weather_tomorrow(FAR const struct weather_s *w, int64_t now)
{
  return rules_wall(w, dates_days(weather_date(w, now)) + 1, 0);
}

void weather_day_facts(FAR const struct weather_s *w, int i,
                       FAR struct weather_day_facts_s *out)
{
  FAR const struct weather_day_s *d = &w->days[i];

  memset(out, 0, sizeof(*out));
  out->date      = dates_add(w->date, i);
  out->kind      = (uint8_t)weather_kind(d->code);
  out->gusty     = d->gust != WEATHER_NO_WIND && d->gust >= WEATHER_GUSTY;
  out->less_sure = i >= WEATHER_LESS_SURE;
  if (out->kind == WEATHER_SNOW)
    {
      out->amount = d->snow != WEATHER_NO_AMOUNT ? d->snow :
                    rules_amount(RULES_SNOW(d->rain));
    }
  else if (out->kind != WEATHER_DRY)
    {
      out->amount = d->rain;
    }
}

int weather_days_worst(FAR const struct weather_s *w, int from)
{
  int worst = WEATHER_DRY;
  int day = -1;
  int kind;
  int i;

  /* The days that are sure first: the others only when those are dry */

  for (i = from; i < WEATHER_DAYS; i++)
    {
      if (i == WEATHER_LESS_SURE && day >= 0)
        {
          break;
        }

      kind = weather_kind(w->days[i].code);
      if (kind > worst)
        {
          worst = kind;
          day   = i;
        }
    }

  return day;
}

/****************************************************************************
 * pnut-os/src/apps/weather/weather.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The forecast's record (weather.h): emptied, checked, and Here's place
 * made from a position
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "dates.h"
#include "weather.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define HERE_HEIGHT      50       /* Metres a height of Here's is kept to */
#define HERE_HEIGHT_MIN  -500     /* On the ground, with a fix's error */
#define HERE_HEIGHT_MAX  9000

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Divided and rounded to the nearest, half away from zero */

static int32_t weather_round(int64_t value, int32_t by)
{
  return (int32_t)((value < 0 ? value - by / 2 : value + by / 2) / by);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void weather_clear(FAR struct weather_s *w)
{
  int i;

  memset(w, 0, sizeof(*w));
  w->height    = WEATHER_NO_HEIGHT;
  w->now.temp  = WEATHER_NO_TEMP;
  w->now.feels = WEATHER_NO_TEMP;
  w->now.wind  = WEATHER_NO_WIND;
  w->now.gust  = WEATHER_NO_WIND;
  w->now.dir   = WEATHER_NO_DIR;
  w->now.code  = WEATHER_NO_CODE;

  for (i = 0; i < WEATHER_HOURS; i++)
    {
      w->hours[i].temp   = WEATHER_NO_TEMP;
      w->hours[i].feels  = WEATHER_NO_TEMP;
      w->hours[i].rain   = WEATHER_NO_AMOUNT;
      w->hours[i].wind   = WEATHER_NO_WIND;
      w->hours[i].gust   = WEATHER_NO_WIND;
      w->hours[i].dir    = WEATHER_NO_DIR;
      w->hours[i].chance = WEATHER_NO_CHANCE;
      w->hours[i].code   = WEATHER_NO_CODE;
    }

  for (i = 0; i < WEATHER_DAYS; i++)
    {
      w->days[i].high   = WEATHER_NO_TEMP;
      w->days[i].low    = WEATHER_NO_TEMP;
      w->days[i].rain   = WEATHER_NO_AMOUNT;
      w->days[i].snow   = WEATHER_NO_AMOUNT;
      w->days[i].wind   = WEATHER_NO_WIND;
      w->days[i].gust   = WEATHER_NO_WIND;
      w->days[i].dir    = WEATHER_NO_DIR;
      w->days[i].chance = WEATHER_NO_CHANCE;
      w->days[i].code   = WEATHER_NO_CODE;
    }
}

int weather_check(FAR const struct weather_s *w, int64_t clock)
{
  int64_t local;
  int i;

  if (w->now.at <= 0 || w->now.temp == WEATHER_NO_TEMP ||
      w->now.code == WEATHER_NO_CODE)
    {
      return -EBADMSG;
    }

  for (i = 0; i < WEATHER_HOURS; i++)
    {
      if (w->hours[i].temp == WEATHER_NO_TEMP ||
          w->hours[i].rain == WEATHER_NO_AMOUNT ||
          w->hours[i].code == WEATHER_NO_CODE)
        {
          return -EBADMSG;
        }
    }

  for (i = 0; i < WEATHER_DAYS; i++)
    {
      if (w->days[i].high == WEATHER_NO_TEMP ||
          w->days[i].low == WEATHER_NO_TEMP ||
          w->days[i].rain == WEATHER_NO_AMOUNT ||
          w->days[i].code == WEATHER_NO_CODE)
        {
          return -EBADMSG;
        }
    }

  /* Now is in the first hour and the first day.  A service may make the
   * two parts a moment apart, either side of an hour or of midnight.
   */

  local = w->now.at + w->offset;
  if (w->now.at < w->start - WEATHER_HOUR ||
      w->now.at >= w->start + 2 * WEATHER_HOUR || !dates_valid(w->date) ||
      local < (int64_t)dates_days(w->date) * WEATHER_DAY - WEATHER_HOUR ||
      local >= ((int64_t)dates_days(w->date) + 1) * WEATHER_DAY +
               WEATHER_HOUR)
    {
      return -EBADMSG;
    }

  if (w->now.at < clock - WEATHER_CLOCK_SLACK ||
      w->now.at > clock + WEATHER_CLOCK_SLACK)
    {
      return -ESTALE;
    }

  return OK;
}

void weather_place_here(FAR struct weather_place_s *place, int32_t lat,
                        int32_t lon, FAR const int32_t *alt_mm)
{
  int32_t height;

  memset(place, 0, sizeof(*place));
  place->id     = WEATHER_HERE;
  place->lat    = (int16_t)weather_round(lat, 10000000 / WEATHER_DEGREE);
  place->lon    = (int16_t)weather_round(lon, 10000000 / WEATHER_DEGREE);
  place->height = WEATHER_NO_HEIGHT;
  if (alt_mm != NULL)
    {
      height = weather_round(*alt_mm, HERE_HEIGHT * 1000) * HERE_HEIGHT;
      place->height = height < HERE_HEIGHT_MIN ? HERE_HEIGHT_MIN :
                      height > HERE_HEIGHT_MAX ? HERE_HEIGHT_MAX :
                                                 (int16_t)height;
    }
}

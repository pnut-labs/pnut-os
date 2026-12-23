/****************************************************************************
 * pnut-os/src/apps/weather/weather.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_WEATHER_WEATHER_H
#define __PNUT_OS_APPS_WEATHER_WEATHER_H

/* Weather's own record of a forecast: now, 48 hours and 10 days of one
 * place, whichever service it came from (weather_source.h).  The store,
 * the rules and the screens know this alone.  Metric, in whole numbers:
 * temperatures in tenths of a degree Celsius, rain in tenths of a
 * millimetre, winds in tenths of a metre a second.  A value the service
 * did not give is WEATHER_NO_*, never a zero.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define WEATHER_APP_ID       "org.pnut.weather"

#define WEATHER_HOURS        48   /* Hourly steps of a forecast */
#define WEATHER_DAYS         10   /* Its days, today the first */
#define WEATHER_PLACES       5    /* Places the owner saves, at most */

#define WEATHER_NAME_MAX     49   /* A place's name, with its NUL: a row's
                                   * title and detail (pnut/ui.proto) */
#define WEATHER_ZONE_MAX     40   /* A zone's name, as TimeInfo's */

#define WEATHER_HOUR         3600
#define WEATHER_DAY          86400

/* The offsets zones have, UTC-12 to UTC+14 in quarters of an hour, as the
 * system UI's chart takes them (UiChart, pnut/ui.proto)
 */

#define WEATHER_OFFSET_MIN   (-12 * WEATHER_HOUR)
#define WEATHER_OFFSET_MAX   (14 * WEATHER_HOUR)
#define WEATHER_OFFSET_STEP  900

/* Not given */

#define WEATHER_NO_TEMP      INT16_MIN
#define WEATHER_NO_HEIGHT    INT16_MIN
#define WEATHER_NO_AMOUNT    UINT16_MAX
#define WEATHER_NO_WIND      UINT16_MAX
#define WEATHER_NO_DIR       UINT16_MAX
#define WEATHER_NO_CHANCE    UINT8_MAX
#define WEATHER_NO_CODE      UINT8_MAX

/* A place's id: Here's, or a saved place's from 1 to WEATHER_PLACES, its
 * file's name (weather_store.h)
 */

#define WEATHER_HERE         0

/* The finest position kept, and so the finest that leaves the phone:
 * hundredths of a degree, about 1 km.  A height is in whole metres.
 */

#define WEATHER_DEGREE       100

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A place.  Here has no name: the rough position names no town. */

struct weather_place_s
{
  uint8_t id;
  int16_t lat;                    /* Hundredths of a degree, WGS84 */
  int16_t lon;
  int16_t height;                 /* Metres, or WEATHER_NO_HEIGHT */
  char name[WEATHER_NAME_MAX];
  char region[WEATHER_NAME_MAX];  /* "Region, Country", or "" */
};

/* The weather at an instant, now's */

struct weather_now_s
{
  int64_t at;                     /* UTC, seconds since 1970 */
  int16_t temp;
  int16_t feels;
  uint16_t wind;
  uint16_t gust;
  uint16_t dir;                   /* Degrees the wind comes from */
  uint8_t code;                   /* WMO 4677's, as the services use it */
  bool day;                       /* The sun is up */
};

/* An hour, from its start to the next one's: temperatures and wind as it
 * starts; rain, its chance, the gusts and the code of the hour itself
 */

struct weather_hour_s
{
  int16_t temp;
  int16_t feels;
  uint16_t rain;                  /* Water: rain, or snow melted */
  uint16_t wind;
  uint16_t gust;
  uint16_t dir;
  uint8_t chance;                 /* Of rain or snow, percent */
  uint8_t code;
};

struct weather_day_s
{
  int64_t sunrise;                /* 0: not given.  The same as sunset: */
  int64_t sunset;                 /* no sun; a day apart: no night */
  int16_t high;
  int16_t low;
  uint16_t rain;                  /* Water, as an hour's */
  uint16_t snow;                  /* New snow, tenths of a centimetre */
  uint16_t wind;                  /* The day's strongest */
  uint16_t gust;
  uint16_t dir;
  uint8_t chance;
  uint8_t code;                   /* The day's most severe */
};

struct weather_s
{
  /* What it is for and where it came from, filled in by the fetch: the
   * place's position as asked for
   */

  int64_t fetched;                /* UTC, by the phone's clock */
  int16_t lat;
  int16_t lon;
  int16_t height;
  uint8_t source;                 /* The service's id (weather_source.h) */

  /* The forecast */

  int32_t offset;                 /* The place's, seconds east of UTC */
  char zone[WEATHER_ZONE_MAX];    /* Its zone's name, or "" */
  int64_t start;                  /* The first hour's, UTC */
  uint32_t date;                  /* The first day's, there: YYYYMMDD */
  struct weather_now_s now;
  struct weather_hour_s hours[WEATHER_HOURS];
  struct weather_day_s days[WEATHER_DAYS];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: weather_clear
 *
 * Description:
 *   A forecast with nothing given: every value WEATHER_NO_*.
 *
 ****************************************************************************/

void weather_clear(FAR struct weather_s *w);

/****************************************************************************
 * Name: weather_check
 *
 * Description:
 *   Whether a forecast just read is whole enough to take the last good
 *   one's place, whichever service it came from.  It is when it has now's
 *   temperature and code, every hour's temperature, rain and code, every
 *   day's high, low, rain and code, its offset is one that zones have, the
 *   first hour is now's and the first day the one now is in, there.  The
 *   rest (chances, winds, feels-like, the sun, new snow) may be missing:
 *   the screens leave it out.
 *
 * Input Parameters:
 *   w     - The forecast.
 *   clock - The phone's clock, UTC: a forecast for another time than this
 *           (an old answer kept on its way) is refused.
 *
 * Returned Value:
 *   Zero (OK); -EBADMSG for one not whole, -ESTALE for one whose now is
 *   more than WEATHER_CLOCK_SLACK from the clock.
 *
 ****************************************************************************/

#define WEATHER_CLOCK_SLACK  (2 * WEATHER_HOUR)

int weather_check(FAR const struct weather_s *w, int64_t clock);

/****************************************************************************
 * Name: weather_place_here
 *
 * Description:
 *   Here, from a position of Location's (1e-7 degrees): rounded to
 *   WEATHER_DEGREE, and with no height.
 *
 ****************************************************************************/

void weather_place_here(FAR struct weather_place_s *place, int32_t lat,
                        int32_t lon);

#endif /* __PNUT_OS_APPS_WEATHER_WEATHER_H */

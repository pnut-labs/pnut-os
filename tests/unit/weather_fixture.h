/****************************************************************************
 * pnut-os/tests/unit/weather_fixture.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_TESTS_UNIT_WEATHER_FIXTURE_H
#define __PNUT_OS_TESTS_UNIT_WEATHER_FIXTURE_H

/* A made-up forecast for Weather's tests, as Open-Meteo would send it: a
 * place that is not (12.34 S, 111.11 W, in the open ocean), on Friday 18
 * December 2026 at 14:05 its time, an hour east of UTC.  Rain from 16:00
 * to 22:00, 4 mm, most of it from 19:00; the sun down at 15:54 and up at
 * 08:09; showers on Saturday, snow on Monday.  Every number is the
 * tests' own, written by hand.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "weather.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FIX_OFFSET     3600
#define FIX_DAY        1797548400           /* Fri 18 Dec, 00:00 there */
#define FIX_START      (FIX_DAY + 14 * 3600)
#define FIX_NOW        (FIX_START + 300)    /* The phone's clock */
#define FIX_LAT        (-1234)
#define FIX_LON        (-11111)
#define FIX_HEIGHT     321

#define FIX_JSON_MAX   16384
#define FIX_PATCHES    8

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A change to the reply: at names a member ("hourly", "timezone"), an
 * array ("hourly/precipitation") or an element ("hourly/precipitation/9");
 * with is written in its value's place, or NULL leaves it out
 */

struct fix_patch_s
{
  FAR const char *at;
  FAR const char *with;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The reply, with the patches (n of them); its length */

size_t fix_json(FAR char *buf, FAR const struct fix_patch_s *patches,
                int n);

/* The same forecast as the record has it, read by the source, and the
 * place it is for
 */

void fix_weather(FAR struct weather_s *w);
void fix_place(FAR struct weather_place_s *place);

#endif /* __PNUT_OS_TESTS_UNIT_WEATHER_FIXTURE_H */

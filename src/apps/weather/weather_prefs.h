/****************************************************************************
 * pnut-os/src/apps/weather/weather_prefs.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_WEATHER_WEATHER_PREFS_H
#define __PNUT_OS_APPS_WEATHER_WEATHER_PREFS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/units.h>

#include "weather.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The measures whose unit the owner may set for Weather alone */

#define WEATHER_TEMPERATURE  0
#define WEATHER_SPEED        1
#define WEATHER_LENGTH       2    /* Rain, snow and heights */
#define WEATHER_PRESSURE     3
#define WEATHER_MEASURES     4

/* ... to the phone's own; or to a unit, enum pnut_unit_e's and one more */

#define WEATHER_UNIT_PHONE   0
#define WEATHER_UNIT(unit)   ((uint8_t)((unit) + 1))

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The places the owner saved, in their order, and Weather's settings */

struct weather_prefs_s
{
  struct weather_place_s places[WEATHER_PLACES];
  int count;
  bool here;                      /* Here uses my location */
  bool height;                    /* Forecast for my height */
  uint8_t units[WEATHER_MEASURES];
  uint8_t widget;                 /* The place the widget shows, by id */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* No places; Here on, no height sent, the phone's units, Here's widget */

void weather_prefs_default(FAR struct weather_prefs_s *prefs);

/****************************************************************************
 * Name: weather_prefs_add
 *
 * Description:
 *   A place found by a search saved, last, with the lowest id free.
 *
 * Returned Value:
 *   Its id; -EEXIST when a place at its position is saved already, -ENOSPC
 *   with WEATHER_PLACES saved.
 *
 ****************************************************************************/

int weather_prefs_add(FAR struct weather_prefs_s *prefs,
                      FAR const struct weather_place_s *place);

/* The place at index i moved to the top, or removed: its id, whose file
 * the caller then removes (weather_store_remove()), the widget back to
 * Here's if it showed that one; -EINVAL for no such place
 */

int weather_prefs_top(FAR struct weather_prefs_s *prefs, int i);
int weather_prefs_remove(FAR struct weather_prefs_s *prefs, int i);

/* A saved place by its id, or NULL (Here's among them) */

FAR const struct weather_place_s *
weather_prefs_find(FAR const struct weather_prefs_s *prefs, uint8_t id);

/* The unit of a measure set for Weather: WEATHER_UNIT_PHONE, or
 * WEATHER_UNIT() of one of that measure; anything else is left out,
 * -EINVAL
 */

int weather_prefs_unit(FAR struct weather_prefs_s *prefs, int measure,
                       uint8_t unit);

/* The units Weather shows: the phone's, but for those set for it */

void weather_prefs_units(FAR const struct weather_prefs_s *prefs,
                         FAR const struct pnut_units_s *phone,
                         FAR struct pnut_units_s *units);

#endif /* __PNUT_OS_APPS_WEATHER_WEATHER_PREFS_H */

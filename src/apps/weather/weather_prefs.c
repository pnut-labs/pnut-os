/****************************************************************************
 * pnut-os/src/apps/weather/weather_prefs.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Weather's saved places and settings (weather_prefs.h).  A place keeps
 * its id, its file's name, while it is saved, wherever it is moved.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stddef.h>
#include <string.h>

#include "weather_prefs.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool prefs_unit_good(int measure, uint8_t unit)
{
  if (unit == WEATHER_UNIT_PHONE)
    {
      return true;
    }

  unit--;
  switch (measure)
    {
      case WEATHER_TEMPERATURE:
        return unit == PNUT_UNIT_C || unit == PNUT_UNIT_F;

      case WEATHER_SPEED:
        return unit >= PNUT_UNIT_MPS && unit <= PNUT_UNIT_KN;

      case WEATHER_LENGTH:
        return unit == PNUT_UNIT_MM || unit == PNUT_UNIT_IN;

      case WEATHER_PRESSURE:
        return unit >= PNUT_UNIT_HPA && unit <= PNUT_UNIT_INHG;

      default:
        return false;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void weather_prefs_default(FAR struct weather_prefs_s *prefs)
{
  memset(prefs, 0, sizeof(*prefs));
  prefs->here   = true;
  prefs->widget = WEATHER_HERE;
}

int weather_prefs_add(FAR struct weather_prefs_s *prefs,
                      FAR const struct weather_place_s *place)
{
  FAR struct weather_place_s *to;
  uint8_t id;
  int i;

  for (i = 0; i < prefs->count; i++)
    {
      if (prefs->places[i].lat == place->lat &&
          prefs->places[i].lon == place->lon)
        {
          return -EEXIST;
        }
    }

  if (prefs->count >= WEATHER_PLACES)
    {
      return -ENOSPC;
    }

  id = 1;
  while (weather_prefs_find(prefs, id) != NULL)
    {
      id++;
    }

  to  = &prefs->places[prefs->count++];
  *to = *place;
  to->id = id;
  return id;
}

int weather_prefs_top(FAR struct weather_prefs_s *prefs, int i)
{
  struct weather_place_s place;

  if (i < 0 || i >= prefs->count)
    {
      return -EINVAL;
    }

  place = prefs->places[i];
  memmove(&prefs->places[1], &prefs->places[0], i * sizeof(place));
  prefs->places[0] = place;
  return place.id;
}

int weather_prefs_remove(FAR struct weather_prefs_s *prefs, int i)
{
  uint8_t id;

  if (i < 0 || i >= prefs->count)
    {
      return -EINVAL;
    }

  id = prefs->places[i].id;
  prefs->count--;
  memmove(&prefs->places[i], &prefs->places[i + 1],
          (prefs->count - i) * sizeof(prefs->places[0]));
  memset(&prefs->places[prefs->count], 0, sizeof(prefs->places[0]));
  if (prefs->widget == id)
    {
      prefs->widget = WEATHER_HERE;
    }

  return id;
}

FAR const struct weather_place_s *
weather_prefs_find(FAR const struct weather_prefs_s *prefs, uint8_t id)
{
  int i;

  for (i = 0; i < prefs->count; i++)
    {
      if (prefs->places[i].id == id)
        {
          return &prefs->places[i];
        }
    }

  return NULL;
}

int weather_prefs_unit(FAR struct weather_prefs_s *prefs, int measure,
                       uint8_t unit)
{
  if (measure < 0 || measure >= WEATHER_MEASURES ||
      !prefs_unit_good(measure, unit))
    {
      return -EINVAL;
    }

  prefs->units[measure] = unit;
  return OK;
}

void weather_prefs_units(FAR const struct weather_prefs_s *prefs,
                         FAR const struct pnut_units_s *phone,
                         FAR struct pnut_units_s *units)
{
  FAR const uint8_t *own = prefs->units;

  *units = *phone;
  units->temperature = own[WEATHER_TEMPERATURE] != WEATHER_UNIT_PHONE ?
                       own[WEATHER_TEMPERATURE] - 1 : phone->temperature;
  units->speed       = own[WEATHER_SPEED] != WEATHER_UNIT_PHONE ?
                       own[WEATHER_SPEED] - 1 : phone->speed;
  units->length      = own[WEATHER_LENGTH] != WEATHER_UNIT_PHONE ?
                       own[WEATHER_LENGTH] - 1 : phone->length;
  units->pressure    = own[WEATHER_PRESSURE] != WEATHER_UNIT_PHONE ?
                       own[WEATHER_PRESSURE] - 1 : phone->pressure;
}

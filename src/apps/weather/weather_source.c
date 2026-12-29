/****************************************************************************
 * pnut-os/src/apps/weather/weather_source.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The sources there are (weather_source.h), the one in use first */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include "weather_source.h"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const struct weather_source_s * const g_sources[] =
{
  &g_weather_openmeteo
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR const struct weather_source_s *weather_source(void)
{
  return g_sources[0];
}

FAR const struct weather_source_s *weather_source_find(uint8_t id)
{
  size_t i;

  for (i = 0; i < sizeof(g_sources) / sizeof(g_sources[0]); i++)
    {
      if (g_sources[i]->id == id)
        {
          return g_sources[i];
        }
    }

  return g_sources[0];
}

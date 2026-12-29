/****************************************************************************
 * pnut-os/src/apps/weather/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* pnut_weather: the Weather app (RFC 0037), the service org.pnut.weather,
 * which the system UI starts through Service states when the owner opens
 * it from Menu.  Its state is large (six forecasts, a Show's request), so
 * it comes from the heap, in external memory.  What blocks, the service's
 * answers and the files, is the loop's one worker's.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <libintl.h>
#include <stdio.h>
#include <stdlib.h>

#include <pnut/loop.h>
#include <pnut/module.h>

#include "weatherapp.h"

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  FAR struct pnut_loop_s *loop;
  FAR struct weatherapp_s *d;
  int saved;
  int ret;

  d = calloc(1, sizeof(*d));
  if (d == NULL)
    {
      fprintf(stderr, "pnut_weather: no memory\n");
      return EXIT_FAILURE;
    }

  weatherapp_init(d);
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  textdomain(WEATHER_APP_ID);     /* An app's own domain (RFC 0037) */
#endif

  pnut_loop_defaults(&config);
  config.name      = WEATHER_APP_ID;
  config.workers   = 1;
  config.jobs      = WEATHERAPP_JOBS;
  config.stacksize = CONFIG_PNUT_APP_WEATHER_WORKER_STACKSIZE;

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_weather: no loop: %d\n", ret);
      free(d);
      return EXIT_FAILURE;
    }

  ret = pnut_module_add(loop, &d->module);
  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);
  saved = weatherapp_finish(d);
  if (saved < 0)
    {
      fprintf(stderr, "pnut_weather: last change not saved: %d\n", saved);
    }

  free(d);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

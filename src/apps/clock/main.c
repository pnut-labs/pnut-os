/****************************************************************************
 * pnut-os/src/apps/clock/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* pnut_clockapp: the Clock app (RFC 0037), the service org.pnut.clock,
 * which the system UI starts through Service states when the owner opens
 * it.  Its state is large (a List's request, the alarms read), so it
 * comes from the heap, in external memory.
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

#include "clockapp.h"

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  FAR struct pnut_loop_s *loop;
  FAR struct clockapp_s *d;
  int ret;

  d = calloc(1, sizeof(*d));
  if (d == NULL)
    {
      fprintf(stderr, "pnut_clockapp: no memory\n");
      return EXIT_FAILURE;
    }

  clockapp_init(d);
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  textdomain(CLOCKAPP_ID);          /* An app's own domain (RFC 0037) */
#endif

  pnut_loop_defaults(&config);
  config.name    = CLOCKAPP_ID;
  config.workers = 0;
  config.jobs    = 0;

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_clockapp: no loop: %d\n", ret);
      free(d);
      return EXIT_FAILURE;
    }

  ret = pnut_module_add(loop, &d->module);
  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);
  free(d);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

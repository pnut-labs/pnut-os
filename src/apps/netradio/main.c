/****************************************************************************
 * pnut-os/src/apps/netradio/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* pnut_netradio: the Radio app (RFC 0037), the service org.pnut.netradio,
 * which the system UI starts through Service states when the owner opens
 * it from Menu.  Its state is large (three lists of stations, the
 * directory's client and what it reads, a Show's request), so it comes
 * from the heap, in external memory.  The directory is read on the loop's
 * one worker, as its HTTP blocks.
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

#include "netradio_app.h"

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  FAR struct pnut_loop_s *loop;
  FAR struct netradio_app_s *d;
  int ret;

  d = calloc(1, sizeof(*d));
  if (d == NULL)
    {
      fprintf(stderr, "pnut_netradio: no memory\n");
      return EXIT_FAILURE;
    }

  netradio_app_init(d);
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  textdomain(NETRADIO_APP_ID);    /* An app's own domain (RFC 0037) */
#endif

  pnut_loop_defaults(&config);
  config.name      = NETRADIO_APP_ID;
  config.workers   = 1;
  config.jobs      = 1;           /* One reading at a time */
  config.stacksize = CONFIG_PNUT_APP_NETRADIO_WORKER_STACKSIZE;

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_netradio: no loop: %d\n", ret);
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

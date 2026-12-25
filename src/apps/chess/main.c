/****************************************************************************
 * pnut-os/src/apps/chess/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* pnut_chess: the Chess app (RFC 0037), the service org.pnut.chess, which
 * the system UI starts through Service states when the owner opens it from
 * Menu's Games.  Its state holds two games and a Show's request, so it
 * comes from the heap, in external memory.  Its one worker has the engine's
 * stack: it thinks, and reads and writes the games.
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

#include "chessapp.h"

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  FAR struct pnut_loop_s *loop;
  FAR struct chessapp_s *d;
  int ret;

  d = calloc(1, sizeof(*d));
  if (d == NULL)
    {
      fprintf(stderr, "pnut_chess: no memory\n");
      return EXIT_FAILURE;
    }

  chessapp_init(d);
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  textdomain(CHESSAPP_ID);        /* An app's own domain (RFC 0037) */
#endif

  pnut_loop_defaults(&config);
  config.name      = CHESSAPP_ID;
  config.workers   = 1;
  config.jobs      = 2;
  config.stacksize = CONFIG_PNUT_APP_CHESS_ENGINE_STACKSIZE;

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_chess: no loop: %d\n", ret);
      free(d);
      return EXIT_FAILURE;
    }

  ret = pnut_module_add(loop, &d->module);
  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);        /* The worker is done with it all */
  chessapp_free(d);
  free(d);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

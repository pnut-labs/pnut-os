/****************************************************************************
 * pnut-os/src/apps/notes/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* pnut_notesapp: the Notes app (RFC 0037), the service org.pnut.notes,
 * which the system UI starts through Service states when the owner opens
 * it.  Its state is large (the notes listed, a List's request), so it
 * comes from the heap, in external memory.  Its notes are read and
 * written on the loop's one worker, as flash is slow.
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

#include "notesapp.h"

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  FAR struct pnut_loop_s *loop;
  FAR struct notesapp_s *d;
  int ret;

  d = calloc(1, sizeof(*d));
  if (d == NULL)
    {
      fprintf(stderr, "pnut_notesapp: no memory\n");
      return EXIT_FAILURE;
    }

  notesapp_init(d, NULL);
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  textdomain(NOTESAPP_ID);        /* An app's own domain (RFC 0037) */
#endif

  pnut_loop_defaults(&config);
  config.name      = NOTESAPP_ID;
  config.workers   = 1;
  config.jobs      = 2;
  config.stacksize = CONFIG_PNUT_APP_NOTES_WORKER_STACKSIZE;

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_notesapp: no loop: %d\n", ret);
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

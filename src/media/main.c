/****************************************************************************
 * pnut-os/src/media/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The media program (RFC 0007): so far Haptics (RFC 0033).  NxInit starts
 * it once the system program is ready.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/loop.h>
#include <pnut/module.h>

#include "haptics.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Board's service, in the system program: the motor */

#define MEDIA_BOARD  "board"

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  struct haptics_config_s hconfig;
  FAR struct pnut_loop_s *loop;
  FAR struct haptics_s *haptics;
  int ret;

  /* The module's state (5 KB) from the heap, in external memory: a static
   * would keep it in the internal memory, the kernel's (#180)
   */

  haptics = calloc(1, sizeof(*haptics));
  if (haptics == NULL)
    {
      fprintf(stderr, "pnut_media: no memory\n");
      return EXIT_FAILURE;
    }

  pnut_loop_defaults(&config);
  config.name    = "media";
  config.levels  = true;
  config.workers = 0;
  config.jobs    = 0;

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_media: no loop: %d\n", ret);
      free(haptics);
      return EXIT_FAILURE;
    }

  memset(&hconfig, 0, sizeof(hconfig));
  hconfig.ops   = &g_haptics_ff;
  hconfig.board = MEDIA_BOARD;
  if (CONFIG_PNUT_HAPTICS_DEVICE[0] != '\0')
    {
      hconfig.device = CONFIG_PNUT_HAPTICS_DEVICE;
    }

  haptics_init(haptics, &hconfig);

  ret = pnut_module_add(loop, &haptics->module);
  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);
  free(haptics);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

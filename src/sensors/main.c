/****************************************************************************
 * pnut-os/src/sensors/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The sensors program (RFC 0007): so far Location (RFC 0035) and Motion
 * (RFC 0036).  NxInit starts it once the system program is ready.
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

#include "location.h"
#ifdef CONFIG_PNUT_MOTION
#  include "motion.h"
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Board's service, in the system program: the receiver; and Service states:
 * who asks for the shake
 */

#define SENSORS_BOARD     "board"
#define SENSORS_SERVICES  "services"

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* The program's modules, on its heap */

struct sensors_s
{
  struct location_s loc;
#ifdef CONFIG_PNUT_MOTION
  struct motion_s mo;
#endif
};

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  struct location_config_s lconfig;
  FAR struct pnut_loop_s *loop;
  FAR struct sensors_s *s;
#ifdef CONFIG_PNUT_MOTION
  struct motion_config_s mconfig;
#endif
  int ret;

  /* The modules' state (8 KB) from the heap, in external memory: statics
   * would keep it in the internal memory, the kernel's (#180)
   */

  s = calloc(1, sizeof(*s));
  if (s == NULL)
    {
      fprintf(stderr, "pnut_sensors: no memory\n");
      return EXIT_FAILURE;
    }

  pnut_loop_defaults(&config);
  config.name      = "sensors";
  config.levels    = true;
  config.workers   = 1;
  config.jobs      = 4;
#ifdef CONFIG_PNUT_MOTION

  /* Its sensors, Service states' connection; that one's timer, the shake's */

  config.fds       = CONFIG_PNUT_LIB_FDS + MOTION_NSENSORS + 1;
  config.timers    = CONFIG_PNUT_LIB_TIMERS + 2;
#endif
  config.stacksize = CONFIG_PNUT_SENSORS_WORKER_STACKSIZE;

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_sensors: no loop: %d\n", ret);
      free(s);
      return EXIT_FAILURE;
    }

  memset(&lconfig, 0, sizeof(lconfig));
  lconfig.ops       = &g_location_gnss;
  lconfig.board     = SENSORS_BOARD;
  lconfig.dir       = CONFIG_PNUT_LOCATION_DIR;
  lconfig.linger_ms = CONFIG_PNUT_LOCATION_LINGER;
  location_init(&s->loc, &lconfig);

#ifdef CONFIG_PNUT_MOTION
  memset(&mconfig, 0, sizeof(mconfig));
  mconfig.ops      = &g_motion_hub;
  mconfig.dir      = CONFIG_PNUT_MOTION_DIR;
  mconfig.save_ms  = CONFIG_PNUT_MOTION_SAVE;
  mconfig.services = SENSORS_SERVICES;
  motion_init(&s->mo, &mconfig);
#endif

  ret = pnut_module_add(loop, &s->loc.module);
#ifdef CONFIG_PNUT_MOTION
  if (ret >= 0)
    {
      ret = pnut_module_add(loop, &s->mo.module);
    }
#endif

  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);
  location_deinit(&s->loc);
#ifdef CONFIG_PNUT_MOTION
  motion_deinit(&s->mo);
#endif

  free(s);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

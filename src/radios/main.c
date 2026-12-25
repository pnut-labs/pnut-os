/****************************************************************************
 * pnut-os/src/radios/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The radios program (RFC 0007): so far Radio (RFC 0034).  NxInit starts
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

#include "packetradio.h"
#ifdef CONFIG_PNUT_RADIOS_SIM
#  include "sim_radio.h"
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Board's service, in the system program: the radios; and Service states:
 * who opens one
 */

#define RADIOS_BOARD     "board"
#define RADIOS_SERVICES  "services"

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  struct radio_config_s rconfig;
  FAR struct pnut_loop_s *loop;
  FAR struct radio_s *radio;
#ifdef CONFIG_PNUT_RADIOS_SIM
  FAR struct sim_radio_s *sim;
#endif
  int ret;

  /* The module's state (14 KB) from the heap, in external memory: a
   * static would keep it in the internal memory, the kernel's (#180)
   */

  radio = calloc(1, sizeof(*radio));
  if (radio == NULL)
    {
      fprintf(stderr, "pnut_radios: no memory\n");
      return EXIT_FAILURE;
    }

  pnut_loop_defaults(&config);
  config.name      = "radios";
  config.levels    = true;
  config.workers   = 1;
  config.jobs      = 2;
  config.stacksize = CONFIG_PNUT_RADIOS_WORKER_STACKSIZE;

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_radios: no loop: %d\n", ret);
      free(radio);
      return EXIT_FAILURE;
    }

  memset(&rconfig, 0, sizeof(rconfig));
#ifdef CONFIG_PNUT_RADIOS_SIM
  /* The simulator's: a file on the computer is the air */

  sim = calloc(1, sizeof(*sim));
  if (sim == NULL)
    {
      fprintf(stderr, "pnut_radios: no memory\n");
      pnut_loop_destroy(loop);
      free(radio);
      return EXIT_FAILURE;
    }

  sim_radio_init(sim, &radio->module, NULL);
  rconfig.ops      = &g_radio_sim;
  rconfig.arg      = sim;
#else
  rconfig.ops      = &g_radio_sx126x;
#endif
  rconfig.board    = RADIOS_BOARD;
  rconfig.services = RADIOS_SERVICES;
  radio_init(radio, &rconfig);

  ret = pnut_module_add(loop, &radio->module);
  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);
  radio_deinit(radio);
#ifdef CONFIG_PNUT_RADIOS_SIM
  sim_radio_deinit(sim);
  free(sim);
#endif
  free(radio);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

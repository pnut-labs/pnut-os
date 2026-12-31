/****************************************************************************
 * pnut-os/src/meshcore/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The program org.pnut.mesh.mc (RFC 0039): the MeshCore provider.  NxInit
 * starts it once the mesh program is ready.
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

#include "mc.h"

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  struct mc_config_s mconfig;
  FAR struct pnut_loop_s *loop;
  FAR struct mc_s *mc;
  int ret;

  /* The module's state from the heap, in external memory: a static would
   * keep it in the internal memory, the kernel's (#180)
   */

  mc = calloc(1, sizeof(*mc));
  if (mc == NULL)
    {
      fprintf(stderr, "pnut_meshcore: no memory\n");
      return EXIT_FAILURE;
    }

  pnut_loop_defaults(&config);
  config.name      = "org.pnut.mesh.mc";
  config.levels    = true;
  config.workers   = 1;
  config.stacksize = CONFIG_PNUT_MESHCORE_WORKER_STACKSIZE;

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_meshcore: no loop: %d\n", ret);
      free(mc);
      return EXIT_FAILURE;
    }

  memset(&mconfig, 0, sizeof(mconfig));
  mconfig.nodes = CONFIG_PNUT_MESH_NODES;
  mc_init(mc, &mconfig);

  ret = pnut_module_add(loop, &mc->module);
  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);
  mc_deinit(mc);
  free(mc);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

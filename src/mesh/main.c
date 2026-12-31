/****************************************************************************
 * pnut-os/src/mesh/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The mesh program (RFC 0039): the mesh layer.  NxInit starts it once the
 * system program is ready.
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

#include "mesh.h"

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  struct mesh_config_s mconfig;
  FAR struct pnut_loop_s *loop;
  FAR struct mesh_s *mesh;
  int ret;

  /* The module's state from the heap, in external memory: a static would
   * keep it in the internal memory, the kernel's (#180)
   */

  mesh = calloc(1, sizeof(*mesh));
  if (mesh == NULL)
    {
      fprintf(stderr, "pnut_mesh: no memory\n");
      return EXIT_FAILURE;
    }

  pnut_loop_defaults(&config);
  config.name      = "mesh";
  config.levels    = true;
  config.workers   = 1;
  config.stacksize = CONFIG_PNUT_MESH_WORKER_STACKSIZE;

  /* Descriptors, 20 at most: its two services' sockets and their nine
   * connections; five of its own, to Service states, Messages, Contacts and,
   * twice, Settings; and the topics contacts, settings, twice, and radio.
   * The rest is for one that closes as another opens.
   */

  config.fds       = CONFIG_PNUT_LIB_FDS + 12;

  /* Timers, 18 at most: one for each service and each connection of its
   * own; one each for what mesh_link, mesh_carry, mesh_contacts, mesh_keys
   * and its settings, mesh_radio, mesh_nets, mesh_calls and the topic wait
   * for; the finish time's; and one as a wait begins from the end of another
   */

  config.timers    = CONFIG_PNUT_LIB_TIMERS + 4;

  /* Asked to stop, it writes the meshes' nodes and records: a table of 350
   * nodes is 64 KB, in 11 jobs.  Three quarters of what NxInit waits before
   * it kills the program.
   */

#ifdef CONFIG_SYSTEM_NXINIT_SERVICE_GENTLE_KILL_TIMEOUT
  config.finish    = CONFIG_SYSTEM_NXINIT_SERVICE_GENTLE_KILL_TIMEOUT;
  config.finish    = config.finish / 4 * 3;
#endif

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_mesh: no loop: %d\n", ret);
      free(mesh);
      return EXIT_FAILURE;
    }

  memset(&mconfig, 0, sizeof(mconfig));
  mconfig.dir       = CONFIG_PNUT_MESH_DIR;
  mconfig.nodes     = CONFIG_PNUT_MESH_NODES;
  mconfig.percaller = 1;
  mesh_init(mesh, &mconfig);

  ret = pnut_module_add(loop, &mesh->module);
  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);
  mesh_deinit(mesh);
  free(mesh);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

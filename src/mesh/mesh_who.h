/****************************************************************************
 * pnut-os/src/mesh/mesh_who.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESH_MESH_WHO_H
#define __PNUT_OS_MESH_MESH_WHO_H

/* Who sent a request to one of the mesh program's two services, and whether
 * they have the permission it takes: asked of Service states (RFC 0007), the
 * request and its body kept meanwhile.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/module.h>
#include <pnut/service.h>

#include "pnut/services.pnut.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Requests asked for at once; a request's body, at most, in bytes: the
 * longest is AddChannel's
 */

#define MESH_WHO_ASKS  PNUT_CLIENT_INFLIGHT
#define MESH_WHO_BODY  512

/* What Service states is given to answer, in ms: less than a caller waits,
 * so that it hears when nobody can tell
 */

#define MESH_WHO_MS    2000

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mesh_caller_s
{
  FAR const char *program;        /* Its name in the programs' table; "" for
                                   * a shell's command, and for a task that
                                   * is no program's */
  bool shell;                     /* A command typed in the developer's
                                   * shell */
  bool permitted;                 /* It has the permission asked for: a
                                   * shell's command always */
  uint32_t waited;                /* ms since the request came: its sender
                                   * has waited as long */
};

/* Who sent a request: on the loop, once for each that was asked for, never
 * from inside the call that asked for it (another call's may be told there,
 * as Service states goes).  in is the copy of its body, as it was given.  A
 * caller of NULL is not known yet, since Service states gives no answer: the
 * request is refused as NOT_YET, to be sent again.
 *
 * All three are good until this returns, and the body is wiped then, since
 * it may hold what the owner typed of a key: copy what is kept.
 *
 * Not called for a request whose connection closed meanwhile: nobody waits
 * for an answer, and what it asked for is not done.
 */

typedef CODE void (*mesh_who_told_t)(FAR void *arg,
                                     FAR const struct pnut_request_s *req,
                                     FAR const void *in,
                                     FAR const struct mesh_caller_s *caller);

struct mesh_who_ask_s             /* A request that waits for the answer */
{
  bool used;
  uint64_t came;                  /* ms */
  struct pnut_request_s req;
  mesh_who_told_t told;
  FAR void *arg;
  union
  {
    int64_t align;
    uint8_t bytes[MESH_WHO_BODY];
  } in;
};

struct mesh_who_s
{
  struct pnut_services_client_s services;
  bool open;
  struct mesh_who_ask_s asks[MESH_WHO_ASKS];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_who_open, mesh_who_close
 *
 * Description:
 *   Connect to Service states, whose service is named services, for as long
 *   as the module runs; it may come later.  Close, from the module's stop
 *   handler, before the services whose requests wait here: what still waits
 *   is wiped, and nobody is told.  Harmless for a zeroed one.
 *
 * Input Parameters:
 *   who - It stays where it is until it is closed.
 *
 * Returned Value:
 *   Zero (OK); a negated errno value: every mesh_who_ask() fails then.
 *
 ****************************************************************************/

int mesh_who_open(FAR struct mesh_who_s *who, FAR struct pnut_loop_s *loop,
                  FAR const char *services);
void mesh_who_close(FAR struct mesh_who_s *who);

/****************************************************************************
 * Name: mesh_who_ask
 *
 * Description:
 *   Ask who sent a request, and whether they have a permission.
 *
 * Input Parameters:
 *   permission - Such as "mesh.nodes", the interface's own name for it
 *                (PNUT_MESH_NODES_PERMISSION).
 *   in, len    - The request's body, decoded, copied; MESH_WHO_BODY bytes at
 *                most.
 *   told, arg  - Called with the answer.
 *
 * Returned Value:
 *   Zero (OK), and told is called later.  Any other, and it is not: the
 *   caller refuses the request as NOT_YET.  -ENOTCONN: Service states is not
 *   there; -EBUSY: MESH_WHO_ASKS wait already; -E2BIG.
 *
 ****************************************************************************/

int mesh_who_ask(FAR struct mesh_who_s *who,
                 FAR const struct pnut_request_s *req,
                 FAR const char *permission, FAR const void *in, size_t len,
                 mesh_who_told_t told, FAR void *arg);

#endif /* __PNUT_OS_MESH_MESH_WHO_H */

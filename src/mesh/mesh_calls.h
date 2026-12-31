/****************************************************************************
 * pnut-os/src/mesh/mesh_calls.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESH_MESH_CALLS_H
#define __PNUT_OS_MESH_MESH_CALLS_H

/* The interface Mesh (proto/pnut/mesh.proto) answered: what apps, the system
 * UI and the shell ask the mesh layer.
 *
 * Every call is answered, once.  First Service states is asked who calls.
 * What the layer knows by itself follows at once: Nodes, Node, MyNode,
 * Channels, and every refusal that needs no provider.  The other four are
 * an order of the mesh's provider, and are answered as it is over:
 *
 *   AddChannel     with the channel, once the layer has it in its list on
 *                  the flash: a provider that says so without having told
 *                  the channel is not believed (STORE)
 *   RemoveChannel  once the list is without it, the same way, and its key
 *                  is gone
 *   Advertise      once the advert is on the air
 *   NewIdentity    with the new node, once its key is on the flash and in
 *                  use, and the node written beside it.  Where that last
 *                  write fails the identity is the new one all the same, and
 *                  the call says so.  The node's id is empty where the
 *                  provider has not told it yet: MyNode has it soon after.
 *
 * or as the provider goes (NOT_RUNNING); or at the call's limit, since a
 * provider may hang, and an advert waits without end for a radio that does
 * not open.  The limits are a little less than the time that the interface
 * tells a caller to give each call, from when it came, so that it hears more
 * than silence: NOT_RUNNING again, but with the status TIMEOUT, not
 * UNAVAILABLE, and wait_s of 0: it is no advice to ask again.
 *
 * What the layer has counts, not the provider's word: a channel that is
 * gone, or a new key in use, is answered as done where its provider reports
 * a failure too.
 *
 * What such a call asked for may have been done all the same, or be done
 * later: the order stays under way until its provider reports it or goes,
 * and until then another AddChannel or NewIdentity on that mesh is BUSY.
 * Channels and MyNode say what there is, and the topic's changes moves.
 * Only what the owner gave for a channel is wiped as the call ends, however
 * it ended: a provider that asks for it later finds nothing, and adds
 * nothing.
 *
 * A provider drops an advert without a report as it is told to stop and as
 * the owner gets a new identity: mesh.c ends its order then.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/service.h>
#include <pnut/timer.h>

#include "pnut/mesh.pnut.h"

#include "mesh_link.h"
#include "mesh_nets.h"
#include "mesh_orders.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Calls that wait for a provider at once: all the orders of every provider
 * attached.  One more is BUSY.
 */

#define MESH_CALLS           (MESH_LINK_SIDES * MESH_ORDERS)

/* The limits, in seconds from when the call came: its answer comes up to a
 * second and a half sooner, or half a second later.  mesh.proto has callers
 * give 30, 30 and 60, and says nothing of RemoveChannel, which then has the
 * library's 5 (CONFIG_PNUT_LIB_CALL_TIMEOUT).  Who calls is known, or that
 * nobody can tell, sooner than any of them (MESH_WHO_MS).
 */

#define MESH_CALLS_ADD       27
#define MESH_CALLS_ADVERT    27
#define MESH_CALLS_IDENTITY  57
#define MESH_CALLS_REMOVE    4

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mesh_s;

struct mesh_call_s                /* One whose order is under way */
{
  uint8_t kind;                   /* MeshProviderOrder's tag; 0: free */
  uint8_t left;                   /* Seconds until its limit; 0: its caller
                                   * has the answer */
  bool renewed;                   /* NewIdentity's: a new key is in use */
  FAR struct mesh_s *mesh;
  FAR struct mesh_net_s *net;
  struct pnut_request_s req;
  char channel[MESH_LINK_CHANNEL_MAX];  /* RemoveChannel's */
};

struct mesh_calls_s
{
  struct mesh_call_s calls[MESH_CALLS];

  /* What the owner gave for the channel being added on each mesh, by its
   * place in mesh_nets_s
   */

  pnut_mesh_add_channel_request_t given[MESH_NETS_MAX];
  FAR struct pnut_timer_s *timer; /* Each second, while a call waits */

  /* An answer that is too much for the stack */

  union
  {
    pnut_mesh_nodes_t nodes;
    pnut_mesh_channels_t channels;
  } out;
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

/* For pnut_mesh_serve(), whose arg is the struct mesh_s.  They ask through
 * its who, and take one of the loop's timers while a call waits for a
 * provider; without one such a call is refused, NOT_YET.
 */

extern const struct pnut_mesh_handlers_s g_mesh_calls;

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_calls_renewed
 *
 * Description:
 *   A new identity of a mesh is on the flash, and in use: whoever waits for
 *   one is told so once the provider says that it is done, and is not where
 *   the provider says that without a new key.
 *
 ****************************************************************************/

void mesh_calls_renewed(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net);

/****************************************************************************
 * Name: mesh_calls_stop
 *
 * Description:
 *   From the module's stop handler, before mesh_who_close() and all that the
 *   calls ask for: what still waits is dropped, unanswered, since the
 *   service closes next, and what the owner gave is wiped.  Harmless for a
 *   zeroed one.
 *
 ****************************************************************************/

void mesh_calls_stop(FAR struct mesh_s *mesh);

#endif /* __PNUT_OS_MESH_MESH_CALLS_H */

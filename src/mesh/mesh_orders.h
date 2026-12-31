/****************************************************************************
 * pnut-os/src/mesh/mesh_orders.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESH_MESH_ORDERS_H
#define __PNUT_OS_MESH_MESH_ORDERS_H

/* The mesh layer's orders that a provider's report answers (RFC 0039), for
 * whoever has to wait for one: join a channel, leave one, tell of the
 * owner's node now, make the owner's identity.  Which each order is, and
 * who made it, is kept here until then (mesh_s's orders).
 *
 * What the provider does meanwhile is seen to by the layer (mesh_answers.h):
 * it is given what the owner typed for a channel, its keys are sealed and
 * saved, its channels and the owner's node kept, and Messages is told of a
 * channel before the provider hears that it is saved.
 *
 * A provider that hangs with its connection open never answers, and its
 * orders stay under way until it goes.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "pnut/mesh.pb.h"
#include "pnut/mesh_provider.pb.h"

#include "mesh_link.h"
#include "mesh_nets.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Under way at once, of each mesh: a provider is kept no more of them, and
 * one that hangs with as many keeps no other from its own.  And the longest
 * wait_s a report is passed on with, an hour, in seconds.
 */

#define MESH_ORDERS          MESH_LINK_CHANGES
#define MESH_ORDERS_ALL      (MESH_NETS_MAX * MESH_ORDERS)
#define MESH_ORDERS_WAIT_MAX 3600

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mesh_s;

/* What became of an order, once, on the loop, never from inside a call that
 * made it: the provider's report, DONE or FAILED; or NULL, its provider went
 * before it said (MeshError's NOT_RUNNING).  A report's reason may be one
 * that is not known here.  The order is over already, so another may be made
 * from inside.
 *
 * DONE is the provider's word.  From one that keeps to it, a channel added
 * (report->channel) is in net->about then, one left is gone from it, and a
 * new identity is in use (mesh_identity()), though its node is not known yet
 * where it could not be told (net->about.id is empty), and may not be on the
 * flash (mesh_nets_save()).  So look, before anybody is told that it is so.
 */

typedef CODE void
  (*mesh_ordered_t)(FAR void *arg, FAR struct mesh_net_s *net,
                    FAR const pnut_mesh_provider_report_request_t *report);

struct mesh_order_s
{
  uint32_t number;                /* 0: free */
  uint8_t kind;                   /* MeshProviderOrder's tag */
  bool replace;                   /* An identity's: the one there may go */
  FAR struct mesh_net_s *net;
  FAR const pnut_mesh_add_channel_request_t *given;
  mesh_ordered_t done;
  FAR void *arg;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_order_add, mesh_order_remove, mesh_order_advert,
 *       mesh_order_keys
 *
 * Description:
 *   Make an order of a mesh's provider.
 *
 * Input Parameters:
 *   given   - What the owner gave for the channel: its name, key and link.
 *             It stays where it is until done is called; the caller wipes it
 *             then, however it ended.
 *   channel - A channel's id.
 *   replace - The owner agreed to lose the identity that is there; where the
 *             file of the keys does not open, all that is in it, the other
 *             meshes' keys too.
 *   done    - Called once for each order that was taken.
 *
 * Returned Value:
 *   Zero (OK); any other, and done is not called: -ENOTCONN, its provider is
 *   not attached; -EBUSY, a channel is being added, or an identity made, on
 *   this mesh already, or MESH_ORDERS of it are under way; -EINVAL, no
 *   channel's id; and from mesh_order_keys(), -EAGAIN while the keys are not
 *   read, -ENOTSUP where a newer system wrote them, and -EEXIST for an
 *   identity that is there, or lost, without replace.
 *
 ****************************************************************************/

int mesh_order_add(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
                   FAR const pnut_mesh_add_channel_request_t *given,
                   mesh_ordered_t done, FAR void *arg);
int mesh_order_remove(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
                      FAR const char *channel, mesh_ordered_t done,
                      FAR void *arg);
int mesh_order_advert(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
                      bool neighbours, mesh_ordered_t done, FAR void *arg);
int mesh_order_keys(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
                    bool replace, mesh_ordered_t done, FAR void *arg);

/****************************************************************************
 * Name: mesh_orders_at, mesh_orders_of
 *
 * Description:
 *   An order under way on a mesh, by its number; one of a kind.  A number
 *   alone proves nothing: another mesh's provider can name it too.
 *
 * Returned Value:
 *   NULL for none.
 *
 ****************************************************************************/

FAR const struct mesh_order_s *
mesh_orders_at(FAR const struct mesh_s *mesh,
               FAR const struct mesh_net_s *net, uint32_t number);
FAR const struct mesh_order_s *
mesh_orders_of(FAR const struct mesh_s *mesh,
               FAR const struct mesh_net_s *net, uint8_t kind);

/****************************************************************************
 * Name: mesh_orders_report, mesh_orders_gone
 *
 * Description:
 *   A provider's report; a provider that went: what was ordered of it is
 *   over.
 *
 * Returned Value:
 *   mesh_orders_report(): whether the order is one of these; else it is a
 *   text's, or none.
 *
 ****************************************************************************/

bool mesh_orders_report(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
                        FAR const pnut_mesh_provider_report_request_t *in);
void mesh_orders_gone(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net);

#endif /* __PNUT_OS_MESH_MESH_ORDERS_H */

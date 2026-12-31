/****************************************************************************
 * pnut-os/src/mesh/mesh.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESH_MESH_H
#define __PNUT_OS_MESH_MESH_H

/* The mesh layer (RFC 0039): the module of the mesh program.  It joins the
 * files of this folder, none of which knows another, and keeps what they
 * have between them:
 *
 *   mesh_who       who sent a request
 *   mesh_link      the providers: who is attached, their orders and calls
 *   mesh_carry     Messages: the transports, and the texts both ways
 *   mesh_keys      the owner's keys, sealed
 *   mesh_contacts  the contacts' nodes
 *   mesh_radio     the owner's choice, and what Radio says
 *   mesh_nets      the meshes known, each with its nodes, and their files
 *   mesh_choice    from all that, who runs and what Messages is told
 *
 * and, of the layer itself: mesh_answers, what a provider says and asks,
 * mesh_orders, the orders whose outcome somebody waits for, and mesh_calls,
 * what is asked over the interface Mesh.
 *
 * The functions here and in mesh_orders.h are for those files, on the loop.
 * A mesh is a struct mesh_net_s (mesh_nets.h), which stays where it is as
 * long as the program runs.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "pnut/mesh.pnut.h"
#include "pnut/mesh.topics.h"
#include "pnut/mesh_provider.pnut.h"

#include "mesh_calls.h"
#include "mesh_carry.h"
#include "mesh_contacts.h"
#include "mesh_keys.h"
#include "mesh_link.h"
#include "mesh_nets.h"
#include "mesh_orders.h"
#include "mesh_radio.h"
#include "mesh_who.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The two services, and the connections each takes: the system UI's, the
 * Messages app's and another's, and as many of theirs that ended and were
 * not seen closed yet; and a provider's, its last one's, and one to spare
 */

#define MESH_SERVICE         "mesh"
#define MESH_CONNS           6
#define MESH_PROVIDER        "mesh-provider"
#define MESH_PROVIDER_CONNS  3

/* The services it calls */

#define MESH_SERVICES        "services"
#define MESH_SETTINGS        "settings"
#define MESH_CONTACTS        "contacts"

/* From one message on the topic mesh to the next, in ms, at least */

#define MESH_TOPIC_MS        2000

/* A provider that goes MESH_NETS_GONE times in this long is told in the
 * log, once in as long
 */

#define MESH_GONE_MS         600000

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mesh_config_s
{
  FAR const char *dir;            /* Its files: made at the start, in a
                                   * folder that is there */
  uint16_t nodes;                 /* The nodes kept for each mesh */
  uint8_t percaller;              /* Connections one program may hold to the
                                   * providers' service: 1 (mesh_link.h);
                                   * 0 for the library's */

  /* A test's: its clock, in ms, NULL for the monotonic one; and shorter
   * waits than each file's own
   */

  CODE uint64_t (*now)(void);
  uint32_t topic;
  uint32_t retry;
  uint32_t soon;
  uint32_t settle;
  uint32_t second;                /* Of a call's limit (mesh_calls.h) */
};

struct mesh_s
{
  struct pnut_module_s module;    /* First */
  struct mesh_config_s config;

  struct mesh_who_s who;
  struct mesh_link_s link;
  struct mesh_carry_s carry;
  struct mesh_contacts_s contacts;
  struct mesh_keys_s keys;
  struct mesh_radio_s radio;
  struct mesh_nets_s nets;

  struct pnut_mesh_server_s server;
  bool serving;

  /* The mesh that is on: the one the owner chose; NULL while LoRa is off,
   * or goes to a program that is no mesh.  Whether it runs is its state.
   */

  FAR struct mesh_net_s *on;
  uint8_t state;                  /* MeshInfo's State */

  bool lost;                      /* The keys' file is known as lost */
  struct mesh_order_s orders[MESH_ORDERS_ALL];
  struct mesh_calls_s calls;

  /* The topic mesh, and what was said on it last */

  FAR struct pnut_publisher_s *topic;
  pnut_mesh_info_t said;
  uint32_t changes;
  bool saying;                    /* Something was said, */
  uint64_t said_ms;               /* then */
  FAR struct pnut_timer_s *timer;

  /* A record on its way to Messages: too much for the stack */

  pnut_mesh_about_record_t about;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_init, mesh_deinit
 *
 * Description:
 *   Set the mesh layer up, as a module to add to a loop with a worker.  It
 *   keeps pointing to config's strings.  The struct is 72 KB: on the heap,
 *   where each mesh takes about 70 KB more with room for 350 nodes.
 *
 *   Deinit, after pnut_loop_destroy(): it wipes the owner's keys and gives
 *   the memory back.
 *
 ****************************************************************************/

void mesh_init(FAR struct mesh_s *mesh,
               FAR const struct mesh_config_s *config);
void mesh_deinit(FAR struct mesh_s *mesh);

/****************************************************************************
 * Name: mesh_named
 *
 * Description:
 *   The mesh a request means: by its provider's id, or, where that is empty,
 *   the one that is on.
 *
 * Returned Value:
 *   NULL for none (MeshError's NO_MESH); while mesh->nets.known is not set
 *   that is not known yet (NOT_YET).
 *
 ****************************************************************************/

FAR struct mesh_net_s *mesh_named(FAR struct mesh_s *mesh,
                                  FAR const char *id);

/****************************************************************************
 * Name: mesh_identity
 *
 * Description:
 *   Whether the owner has an identity on a mesh.  Its about record has the
 *   node; for a new identity that is empty until the provider told it.
 *
 * Returned Value:
 *   MeshMyNode's Identity; -EAGAIN while the keys are not read (NOT_YET).
 *
 ****************************************************************************/

int mesh_identity(FAR struct mesh_s *mesh, FAR const struct mesh_net_s *net);

/****************************************************************************
 * Name: mesh_describe, mesh_sweep, mesh_noted, mesh_changed
 *
 * Description:
 *   Between the files of the layer, after a change:
 *
 *   mesh_describe  of what a mesh is, or of its channels: Messages is told,
 *                  once there is a LoRa radio.
 *   mesh_sweep     of its channels, or of their keys: the keys go whose
 *                  channel it does not have, but not while one is being
 *                  added, whose key comes first.
 *   mesh_noted     of its table of nodes, by what the call that changed it
 *                  returned (mesh_nodes.h).
 *   mesh_changed   of what a screen shows of a mesh: the topic says so.
 *
 ****************************************************************************/

void mesh_describe(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net);
void mesh_sweep(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net);
void mesh_noted(FAR struct mesh_s *mesh, FAR struct mesh_net_s *net,
                int changed);
void mesh_changed(FAR struct mesh_s *mesh);

#endif /* __PNUT_OS_MESH_MESH_H */

/****************************************************************************
 * pnut-os/src/mesh/mesh_contacts.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESH_MESH_CONTACTS_H
#define __PNUT_OS_MESH_MESH_CONTACTS_H

/* The contacts' LoRa nodes, for the mesh layer (RFC 0039): it reads who has
 * one from Contacts (RFC 0038), and again whenever a contact changed, and
 * gives each mesh those on it.  So a message from a contact whose node was
 * never heard can be read, and a contact's node is kept.
 *
 * Contacts may come later, go and come again: nothing waits for it, nothing
 * is given meanwhile, and what was given last still holds.  It is asked one
 * thing at a time, so that whoever else asks it gets their turn between.
 *
 * It takes a connection, the topic contacts and two timers of the loop, the
 * connection's among them, with room for a third for a moment.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/module.h>
#include <pnut/node.h>
#include <pnut/timer.h>

#include "pnut/contacts.pnut.h"
#include "pnut/contacts.topics.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MESH_CONTACTS_MESHES    8

/* The waits, in ms: after a contact changed, for others to change with it;
 * before Contacts is read again when it failed, doubling to the longest
 */

#define MESH_CONTACTS_SETTLE    1000
#define MESH_CONTACTS_RETRY     2000
#define MESH_CONTACTS_WAIT_MAX  600000

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The contacts' nodes on a mesh, all of them, in place of those given
 * before: each once, in the form it is kept in (pnut_node_id()), good until
 * this returns.  None is an answer too: no contact has a node there any
 * more, or ever had.
 *
 * Called on the loop, never from inside a call to this file: for each mesh
 * once after mesh_contacts_mesh(), and then each time they are others than
 * before.  mesh_nodes_contacts() takes them as they are.
 *
 * It may call mesh_contacts_mesh() and mesh_contacts_stop().
 */

typedef CODE void
  (*mesh_contacts_nodes_t)(FAR void *arg, FAR const char *mesh,
                           FAR const char (*ids)[PNUT_NODE_ID_MAX],
                           size_t count);

struct mesh_contacts_config_s
{
  FAR const char *service;        /* Contacts' socket's name */
  uint16_t max;                   /* Nodes given for a mesh, at most: as many
                                   * as its table has room for.  Of more, the
                                   * first contacts' in Contacts' own order,
                                   * favourites before all */
  mesh_contacts_nodes_t nodes;
  FAR void *arg;
  uint32_t settle;                /* ms; 0 for MESH_CONTACTS_SETTLE */
  uint32_t retry;                 /* ms; 0 for MESH_CONTACTS_RETRY */
};

struct mesh_contacts_ids_s
{
  FAR char (*ids)[PNUT_NODE_ID_MAX];
  uint16_t count;
  uint16_t room;
};

struct mesh_contacts_mesh_s
{
  char mesh[PNUT_NODE_MESH_MAX];
  bool given;
  struct mesh_contacts_ids_s last;  /* As given last, by id */
  struct mesh_contacts_ids_s next;  /* As read so far */
};

struct mesh_contacts_s
{
  FAR struct pnut_module_s *module;
  struct mesh_contacts_config_s config;
  bool started;
  struct pnut_contacts_client_s client;
  struct pnut_contacts_change_reader_s changes;
  bool subscribed;
  uint32_t seq;                   /* The topic's last count; 0 for none */

  struct mesh_contacts_mesh_s meshes[MESH_CONTACTS_MESHES];
  uint8_t nmeshes;

  /* A reading of them all: a page of who has a node, then each one of it */

  bool connected;
  bool reading;
  bool again;                     /* Something changed since it began */
  uint16_t missing;               /* Contacts that could not be read */
  uint16_t without;               /* How many those given last are without */
  bool failing;                   /* The last one failed, and was logged */
  uint8_t tries;                  /* Those in a row with some missing */
  pnut_contacts_list_request_t page;
  uint32_t rows[16];
  uint8_t nrows;
  uint8_t row;
  bool more;
  uint32_t wait;                  /* The next wait after a failure, in ms */
  FAR struct pnut_timer_s *timer;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_contacts_start, mesh_contacts_stop
 *
 * Description:
 *   Connect to Contacts and follow it.  Nothing is read until a mesh is
 *   named.  Stop, from the module's stop handler: nothing is given any more.
 *   Harmless for a zeroed one.
 *
 * Input Parameters:
 *   contacts - It stays where it is until it is stopped.
 *   module   - The module it belongs to, on a running loop; it logs as that.
 *   config   - Copied.
 *
 * Returned Value:
 *   Zero (OK); a negated errno value, and nothing is open: the mesh runs
 *   without its contacts' nodes.
 *
 ****************************************************************************/

int mesh_contacts_start(FAR struct mesh_contacts_s *contacts,
                        FAR struct pnut_module_s *module,
                        FAR const struct mesh_contacts_config_s *config);
void mesh_contacts_stop(FAR struct mesh_contacts_s *contacts);

/****************************************************************************
 * Name: mesh_contacts_mesh
 *
 * Description:
 *   Give the nodes of a mesh, by its provider's id, from now on.  Call it
 *   once the mesh's table is loaded (mesh_nodes_load()), not before: it is
 *   that table they are for.  Named again, they are given again.
 *
 * Returned Value:
 *   Zero (OK), and they are given later; -EAGAIN when it is not started;
 *   -ENOSPC past MESH_CONTACTS_MESHES; -EINVAL.
 *
 ****************************************************************************/

int mesh_contacts_mesh(FAR struct mesh_contacts_s *contacts,
                       FAR const char *mesh);

#endif /* __PNUT_OS_MESH_MESH_CONTACTS_H */

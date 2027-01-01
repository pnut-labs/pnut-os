/****************************************************************************
 * pnut-os/src/mesh/mesh_nodes.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESH_MESH_NODES_H
#define __PNUT_OS_MESH_MESH_NODES_H

/* The nodes kept of one mesh, in memory (RFC 0039): each mesh has a table
 * of its own.  It calls nothing, reads no clock and writes no file: the
 * caller gives the time, and mesh_nodes_due() says when the file is to be
 * written.
 *
 * Two marks keep a node: a contact's, and talked with, which is that a
 * text of the owner's went to it or one of its own was kept.  When the
 * table is full, another node makes room in this order: those with neither
 * mark, the one heard longest ago first; then those talked with, the one
 * whose last text is oldest first; never a contact's.
 *
 * An id is one in the form pnut_node_id() gives, and a name is valid
 * UTF-8: the caller has checked both.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/node.h>

#include "pnut/mesh.pb.h"
#include "pnut/mesh_provider.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* New nodes that an advert alone lets push another out of a full table, in
 * any hour: else a stranger with made-up nodes would empty it in minutes
 */

#define MESH_NODES_HOUR     20

/* What a call changed, as bits.  With none of them only a time moved: that
 * is not worth telling anybody.
 */

#define MESH_NODES_NEW      0x01  /* A node was added */
#define MESH_NODES_CHANGED  0x02  /* A name, a kind or a mark; or a node is
                                   * heard for the first time */
#define MESH_NODES_SIGNAL   0x04  /* Hops or signal, for a screen: no reason
                                   * to write the file soon */
#define MESH_NODES_GONE     0x08  /* A node went: it made room, or nothing
                                   * keeps it any more */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* Now, by two clocks: the device's, which nodes are marked with and the
 * owner reads, and may jump; and the monotonic one, which hours are
 * measured with
 */

struct mesh_when_s
{
  int64_t clock;                  /* Seconds since 1970 */
  uint64_t ms;
};

struct mesh_nodes_s
{
  uint16_t count;                 /* Nodes in the table: to read */

  /* The table's own.  A node stays at its place for as long as it is kept;
   * a free place has an empty id.
   */

  FAR pnut_mesh_node_record_t *table;
  uint16_t max;
  uint32_t order;                 /* The last heard node's */

  uint64_t pushed[MESH_NODES_HOUR];  /* When an advert pushed one out */
  uint8_t npushed;
  uint8_t oldest;

  bool changed;                   /* Not on flash: nodes, names, marks */
  bool aged;                      /* Not on flash: times alone */
  bool saved;                     /* Written, or tried, since the start */
  uint64_t changed_ms;            /* Since when, each */
  uint64_t aged_ms;
  uint64_t saved_ms;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_nodes_init, mesh_nodes_free
 *
 * Description:
 *   A table, empty, with room for max nodes, taken from the heap at once
 *   (176 bytes each); given back.
 *
 * Returned Value:
 *   Zero (OK); -ENOMEM; -EINVAL: room for none.
 *
 ****************************************************************************/

int mesh_nodes_init(FAR struct mesh_nodes_s *nodes, uint16_t max);
void mesh_nodes_free(FAR struct mesh_nodes_s *nodes);

/****************************************************************************
 * Name: mesh_nodes_load
 *
 * Description:
 *   A node read from the file, with its marks and its times.  Of a file
 *   with more nodes than the table has room for, those stay that would by
 *   the order above.
 *
 *   The whole file is loaded before any other call: the caller lets no
 *   provider attach, and gives no contacts' nodes, until the read is
 *   answered (mesh_files_read_nodes()'s done).  Else what was heard before
 *   would count as older than all that is in the file, and the provider's
 *   pages would lack nodes.
 *
 * Returned Value:
 *   Zero (OK); -ENOSPC: not kept; -EINVAL: a record of no node, or one that
 *   no table gave.
 *
 ****************************************************************************/

int mesh_nodes_load(FAR struct mesh_nodes_s *nodes,
                    FAR const pnut_mesh_node_record_t *record);

/****************************************************************************
 * Name: mesh_nodes_heard
 *
 * Description:
 *   A node told of itself, or was heard again (the provider's Heard): added
 *   or changed; what is left out stays as it was.  Only this call may keep
 *   a new node out of a full table for the sake of those in it
 *   (MESH_NODES_HOUR).
 *
 *   With key_changed, what was heard is not that node: the mark is set on
 *   the one known, and nothing else of it changes.
 *
 * Returned Value:
 *   What changed, MESH_NODES_* bits or zero; -ENOSPC: a new node, not kept;
 *   -ENOENT: key_changed for a node that is not in the table; -EINVAL: no
 *   id.
 *
 ****************************************************************************/

int mesh_nodes_heard(FAR struct mesh_nodes_s *nodes,
                     FAR const pnut_mesh_provider_heard_request_t *heard,
                     FAR const struct mesh_when_s *when);

/****************************************************************************
 * Name: mesh_nodes_wrote
 *
 * Description:
 *   A text of a node's was kept: it is heard, with the hops and the signal
 *   the text came with, and talked with.  Not for a text that could not be
 *   kept, nor for one in a channel, whose sender is a name.
 *
 * Returned Value:
 *   As mesh_nodes_heard(); -ENOSPC only where all nodes are contacts'.
 *
 ****************************************************************************/

int mesh_nodes_wrote(FAR struct mesh_nodes_s *nodes,
                     FAR const pnut_mesh_provider_heard_request_t *heard,
                     FAR const struct mesh_when_s *when);

/****************************************************************************
 * Name: mesh_nodes_talked
 *
 * Description:
 *   A text of the owner's goes to a node: it is talked with, and added,
 *   as never heard, if it is not there.
 *
 * Returned Value:
 *   As mesh_nodes_wrote().
 *
 ****************************************************************************/

int mesh_nodes_talked(FAR struct mesh_nodes_s *nodes, FAR const char *id,
                      FAR const struct mesh_when_s *when);

/****************************************************************************
 * Name: mesh_nodes_contact, mesh_nodes_contacts
 *
 * Description:
 *   One node made a contact's, or no contact's any more; all of the
 *   contacts' nodes on this mesh at once, in place of those marked before.
 *   A contact's node that is not there is added, as never heard; one that
 *   was never heard, nor talked with, goes with its mark.
 *
 *   The provider is to ask for the nodes again (nodes_changed) after any
 *   change: it lets a contact's go last too.
 *
 * Returned Value:
 *   What changed, MESH_NODES_* bits or zero.  mesh_nodes_contact() also
 *   -ENOSPC, where all nodes are contacts', and -EINVAL;
 *   mesh_nodes_contacts() leaves those out.
 *
 ****************************************************************************/

int mesh_nodes_contact(FAR struct mesh_nodes_s *nodes, FAR const char *id,
                       bool contact, FAR const struct mesh_when_s *when);
int mesh_nodes_contacts(FAR struct mesh_nodes_s *nodes,
                        FAR const char (*ids)[PNUT_NODE_ID_MAX],
                        size_t count, FAR const struct mesh_when_s *when);

/****************************************************************************
 * Name: mesh_nodes_find
 *
 * Returned Value:
 *   A node by its whole id, or NULL: as it is kept, to read, until the next
 *   call that changes the table.
 *
 ****************************************************************************/

FAR const pnut_mesh_node_record_t *
mesh_nodes_find(FAR const struct mesh_nodes_s *nodes, FAR const char *id);

/****************************************************************************
 * Name: mesh_nodes_list
 *
 * Description:
 *   A page of Nodes, for a screen: the one heard last first, those never
 *   heard after all others; after the order of the page before's last row,
 *   0 for the first page.  A node heard meanwhile is on top, and so not on
 *   a later page.
 *
 ****************************************************************************/

void mesh_nodes_list(FAR const struct mesh_nodes_s *nodes, uint32_t after,
                     FAR pnut_mesh_nodes_t *out);

/****************************************************************************
 * Name: mesh_nodes_known
 *
 * Description:
 *   A page of KnownNodes, for the provider: by place, from out->next of the
 *   page before, 0 for the first.  Every node that stays meanwhile is given
 *   once.
 *
 ****************************************************************************/

void mesh_nodes_known(FAR const struct mesh_nodes_s *nodes, uint32_t from,
                      FAR pnut_mesh_provider_known_nodes_t *out);

/****************************************************************************
 * Name: mesh_nodes_records
 *
 * Description:
 *   The next nodes for the file, by place: *place is 0 at first, and moved
 *   on.
 *
 * Returned Value:
 *   How many, max at most; fewer only at the table's end.
 *
 ****************************************************************************/

size_t mesh_nodes_records(FAR const struct mesh_nodes_s *nodes,
                          FAR uint32_t *place,
                          FAR pnut_mesh_node_record_t *records, size_t max);

/****************************************************************************
 * Name: mesh_nodes_count_heard
 *
 * Description:
 *   The nodes heard, for the topic: all of the table but those never heard,
 *   a contact's or one the owner only wrote to.
 *
 ****************************************************************************/

uint32_t mesh_nodes_count_heard(FAR const struct mesh_nodes_s *nodes);

/****************************************************************************
 * Name: mesh_nodes_due
 *
 * Description:
 *   When the file is to be written: a minute after a node, a name or a mark
 *   changed, but 10 minutes after the write before at the earliest; an hour
 *   after a time alone did.  A program that stops writes at once what is
 *   due at all.
 *
 * Returned Value:
 *   Milliseconds from ms on, zero for now; -1: the file has it all.
 *
 ****************************************************************************/

int32_t mesh_nodes_due(FAR const struct mesh_nodes_s *nodes, uint64_t ms);

/****************************************************************************
 * Name: mesh_nodes_saving, mesh_nodes_unsaved
 *
 * Description:
 *   A write begins: what changes from now on is due again.  It failed: it
 *   is due again, 10 minutes after it began.  Not for one that ended with
 *   -EAGAIN (mesh_files_write_nodes()), which is begun again at once.
 *
 ****************************************************************************/

void mesh_nodes_saving(FAR struct mesh_nodes_s *nodes, uint64_t ms);
void mesh_nodes_unsaved(FAR struct mesh_nodes_s *nodes, uint64_t ms);

#endif /* __PNUT_OS_MESH_MESH_NODES_H */

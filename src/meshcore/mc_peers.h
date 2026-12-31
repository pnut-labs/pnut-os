/****************************************************************************
 * pnut-os/src/meshcore/mc_peers.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESHCORE_MC_PEERS_H
#define __PNUT_OS_MESHCORE_MC_PEERS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MC_PEERS_ID      32       /* A node's id: its public key */
#define MC_PEERS_SECRET  32       /* The secret shared with it */
#define MC_PEERS_PATH    64       /* The longest way, in bytes */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* What is known of the secret shared with a node */

enum mc_peers_secret_e
{
  MC_PEERS_SECRET_NONE = 0,       /* Not made yet */
  MC_PEERS_SECRET_MADE,
  MC_PEERS_SECRET_NEVER           /* The id is no public key: there is none,
                                   * and nothing is read from it or sent to
                                   * it */
};

/* A node.  To read: only the calls below change it. */

struct mc_peer_s
{
  uint8_t id[MC_PEERS_ID];
  uint8_t secret[MC_PEERS_SECRET];

  /* The way to it, as a returned path gave it: each repeater by the first
   * 1 to 3 bytes of its key.  A way of no hops (a neighbour) is not the
   * same as none.
   */

  uint8_t path[MC_PEERS_PATH];
  uint8_t path_len;               /* As in a packet: the hops in the low 6
                                   * bits, a repeater's bytes less 1 in the
                                   * two above.  Not a length. */
  bool routed;                    /* There is a way */

  uint8_t shared;                 /* enum mc_peers_secret_e */
  bool kept;                      /* A contact's, or one the owner wrote
                                   * with: as the layer said last, or
                                   * mc_peers_keep() */
  int64_t announced;              /* The time its last advert carried; 0:
                                   * none */
  uint32_t used;                  /* This file's own: 0 is a free place */
  uint32_t round;
};

/* The nodes the MeshCore provider knows (RFC 0039): their keys, the secrets
 * shared with them, and the ways to them, which are in memory alone.
 *
 * A pointer to a node is good until the next call that may give its place
 * to another: mc_peers_use(), mc_peers_keep(), mc_peers_name(),
 * mc_peers_sweep() and mc_peers_clear().  A job on a worker takes a copy of
 * the id with it, and brings its secret back with mc_peers_secret().
 */

struct mc_peers_s
{
  FAR struct mc_peer_s *table;    /* The caller's */
  uint16_t max;
  uint32_t round;                 /* Counts the readings */
  uint32_t clock;                 /* Counts the uses */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mc_peers_init, mc_peers_clear
 *
 * Description:
 *   Use a table of the caller's, of max nodes, as many as the layer keeps:
 *   152 bytes each, on the heap.  It is emptied.
 *
 *   mc_peers_clear() lets every node go, the secrets wiped: when the
 *   layer's connection is lost, and before the table is freed.
 *
 ****************************************************************************/

void mc_peers_init(FAR struct mc_peers_s *peers,
                   FAR struct mc_peer_s *table, uint16_t max);
void mc_peers_clear(FAR struct mc_peers_s *peers);

/****************************************************************************
 * Name: mc_peers_find
 *
 * Returned Value:
 *   The node of an id (MC_PEERS_ID bytes), or NULL.
 *
 ****************************************************************************/

FAR struct mc_peer_s *mc_peers_find(FAR struct mc_peers_s *peers,
                                    FAR const uint8_t *id);

/****************************************************************************
 * Name: mc_peers_next
 *
 * Description:
 *   The nodes whose id begins with a byte, one after another: a packet
 *   names its sender so, and several nodes may share the byte.  The one
 *   whose secret opens the packet is the sender.
 *
 * Input Parameters:
 *   first - The byte.
 *   after - NULL for the first, then the node given before.
 *
 * Returned Value:
 *   The next one, or NULL when there is no more.
 *
 ****************************************************************************/

FAR struct mc_peer_s *mc_peers_next(FAR struct mc_peers_s *peers,
                                    uint8_t first,
                                    FAR const struct mc_peer_s *after);

/****************************************************************************
 * Name: mc_peers_use
 *
 * Description:
 *   A node that something was heard from: added if it is not known, and the
 *   one used last from now on.  When the table is full, the one used longest
 *   ago goes that is not kept, with its secret and its way.
 *
 * Returned Value:
 *   The node.  NULL when it is new and the table is full of kept ones, in
 *   the middle of a reading too: it is left out.
 *
 ****************************************************************************/

FAR struct mc_peer_s *mc_peers_use(FAR struct mc_peers_s *peers,
                                   FAR const uint8_t *id);

/****************************************************************************
 * Name: mc_peers_keep
 *
 * Description:
 *   A node the owner writes with: used, as mc_peers_use() has it, and kept
 *   from now on.  Called when a text to it is ordered, and when one of its
 *   own was stored: the layer keeps it from then on, and does not say so
 *   (nodes_changed).  Without this, strangers' adverts would push it out,
 *   and its next text could not be read.
 *
 * Returned Value:
 *   The node.  NULL when it is new and the table is full of kept ones: the
 *   layer's own was full too, and it has let one go without a word.  After
 *   mc_peers_mark() there is room for it, and the reading that has to
 *   follow brings back whichever went wrongly.
 *
 ****************************************************************************/

FAR struct mc_peer_s *mc_peers_keep(FAR struct mc_peers_s *peers,
                                    FAR const uint8_t *id);

/****************************************************************************
 * Name: mc_peers_mark, mc_peers_name, mc_peers_sweep
 *
 * Description:
 *   The layer's nodes read (KnownNodes), at the start and each time they
 *   have changed: mc_peers_mark() before the first page, mc_peers_name()
 *   for each node of each page, and mc_peers_sweep() after the last, which
 *   lets go of all that were neither named nor used since the mark.  A node
 *   named keeps its secret and its way.
 *
 *   Between the two, a full table makes room for a node named, or one for
 *   mc_peers_keep(), with a node not named yet, one that is kept too: it
 *   comes back when it is named.  So a reading that stops half-way is not
 *   left so: no sweep, and the caller begins again with another mark, as
 *   when the nodes have changed meanwhile.
 *
 * Input Parameters:
 *   id        - The node's.
 *   announced - The time of its last advert, as the layer has it, or 0.  A
 *               later one known here stays.
 *   kept      - A contact's, or one the owner wrote with.
 *
 * Returned Value:
 *   mc_peers_name(): the node, or NULL for no room, which more nodes than
 *   the table has places would need.  mc_peers_sweep(): how many went; 0
 *   without a mark.
 *
 ****************************************************************************/

void mc_peers_mark(FAR struct mc_peers_s *peers);
FAR struct mc_peer_s *mc_peers_name(FAR struct mc_peers_s *peers,
                                    FAR const uint8_t *id,
                                    int64_t announced, bool kept);
int mc_peers_sweep(FAR struct mc_peers_s *peers);

/****************************************************************************
 * Name: mc_peers_announced
 *
 * Description:
 *   The time of an advert whose signature was right.  Whether it is later
 *   is looked at before the signature too, which is slow to check: the
 *   node's announced, where the node is known.
 *
 * Returned Value:
 *   True when it is later than the last one's, and it is kept; false for an
 *   older or an equal one: the advert is dropped.
 *
 ****************************************************************************/

bool mc_peers_announced(FAR struct mc_peer_s *peer, int64_t announced);

/****************************************************************************
 * Name: mc_peers_secret
 *
 * Description:
 *   The secret shared with a node, made on a worker: kept from now on.
 *
 * Input Parameters:
 *   id     - The node's.
 *   secret - MC_PEERS_SECRET bytes, copied: the caller wipes its own.  NULL
 *            when the id turned out to be no public key, so that nobody
 *            tries it again.
 *
 * Returned Value:
 *   The node; NULL when it has gone meanwhile.
 *
 ****************************************************************************/

FAR struct mc_peer_s *mc_peers_secret(FAR struct mc_peers_s *peers,
                                      FAR const uint8_t *id,
                                      FAR const uint8_t *secret);

/****************************************************************************
 * Name: mc_peers_route, mc_peers_unroute
 *
 * Description:
 *   The way to a node, in place of any before it, from a returned path; and
 *   that way dropped.
 *
 * Input Parameters:
 *   path_len - The byte that says how many hops, and of how many bytes
 *              each, as the returned path has it.
 *   path     - The path's bytes, which the caller has found to be there.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL for a way over 64 bytes, or with hops of 4 bytes:
 *   the way before it stays.
 *
 ****************************************************************************/

int mc_peers_route(FAR struct mc_peer_s *peer, uint8_t path_len,
                   FAR const uint8_t *path);
void mc_peers_unroute(FAR struct mc_peer_s *peer);

/****************************************************************************
 * Name: mc_peers_hops
 *
 * Returned Value:
 *   The hops of the way to a node: 0 for a neighbour, -1 without a way,
 *   as mc_queue.h takes them.
 *
 ****************************************************************************/

int mc_peers_hops(FAR const struct mc_peer_s *peer);

/****************************************************************************
 * Name: mc_peers_renew
 *
 * Description:
 *   The owner has another identity: every shared secret is wiped, to be
 *   made again, and every way dropped, since the nodes know theirs to the
 *   old one.  The nodes stay.  A secret still being made with the old
 *   identity must not come to mc_peers_secret() any more.
 *
 ****************************************************************************/

void mc_peers_renew(FAR struct mc_peers_s *peers);

#endif /* __PNUT_OS_MESHCORE_MC_PEERS_H */

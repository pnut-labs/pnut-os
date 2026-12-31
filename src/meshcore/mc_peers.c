/****************************************************************************
 * pnut-os/src/meshcore/mc_peers.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The nodes the MeshCore provider knows (mc_peers.h; RFC 0039) */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include <pnut/crypto.h>

#include "mc_peers.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The byte before a way: its hops, and the bytes of each less 1 */

#define PEERS_HOPS(b)     ((b) & 0x3f)
#define PEERS_SIZE(b)     (((b) >> 6) + 1)
#define PEERS_SIZE_MAX    3

/* Which node makes room for another: the lowest of these */

#define PEERS_UNNAMED     0       /* Not named (yet) in the reading */
#define PEERS_UNNAMED_KEPT 1
#define PEERS_LOOSE       2       /* Not kept */
#define PEERS_STAYS       3

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_peers_rank
 *
 * Description:
 *   How soon a node goes.  A kept one that is not named yet makes room only
 *   for a node that is kept too, or named itself: the reading may stop
 *   before its turn comes, and strangers would have all their places.
 *
 ****************************************************************************/

static int mc_peers_rank(FAR const struct mc_peers_s *peers,
                         FAR const struct mc_peer_s *peer, bool stranger)
{
  if (peer->round == peers->round)
    {
      return peer->kept ? PEERS_STAYS : PEERS_LOOSE;
    }

  if (!peer->kept)
    {
      return PEERS_UNNAMED;
    }

  return stranger ? PEERS_STAYS : PEERS_UNNAMED_KEPT;
}

/****************************************************************************
 * Name: mc_peers_add
 *
 * Description:
 *   A place for a node not known yet: a free one, or that of the node of
 *   the lowest rank that was used longest ago.
 *
 ****************************************************************************/

static FAR struct mc_peer_s *mc_peers_add(FAR struct mc_peers_s *peers,
                                          FAR const uint8_t *id,
                                          bool stranger)
{
  FAR struct mc_peer_s *best = NULL;
  FAR struct mc_peer_s *peer;
  int best_rank = PEERS_STAYS;
  int rank;
  int i;

  for (i = 0; i < peers->max; i++)
    {
      peer = &peers->table[i];
      if (peer->used == 0)
        {
          best = peer;
          break;
        }

      rank = mc_peers_rank(peers, peer, stranger);
      if (rank < best_rank ||
          (best != NULL && rank == best_rank && peer->used < best->used))
        {
          best      = peer;
          best_rank = rank;
        }
    }

  if (best == NULL)
    {
      return NULL;
    }

  pnut_wipe(best, sizeof(*best));
  memcpy(best->id, id, MC_PEERS_ID);
  return best;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_peers_init, mc_peers_clear
 ****************************************************************************/

void mc_peers_init(FAR struct mc_peers_s *peers,
                   FAR struct mc_peer_s *table, uint16_t max)
{
  memset(peers, 0, sizeof(*peers));
  peers->table = table;
  peers->max   = max;
  mc_peers_clear(peers);
}

void mc_peers_clear(FAR struct mc_peers_s *peers)
{
  pnut_wipe(peers->table, peers->max * sizeof(peers->table[0]));
  peers->round = 0;
  peers->clock = 1;
}

/****************************************************************************
 * Name: mc_peers_find
 ****************************************************************************/

FAR struct mc_peer_s *mc_peers_find(FAR struct mc_peers_s *peers,
                                    FAR const uint8_t *id)
{
  int i;

  for (i = 0; i < peers->max; i++)
    {
      if (peers->table[i].used != 0 &&
          memcmp(peers->table[i].id, id, MC_PEERS_ID) == 0)
        {
          return &peers->table[i];
        }
    }

  return NULL;
}

/****************************************************************************
 * Name: mc_peers_next
 ****************************************************************************/

FAR struct mc_peer_s *mc_peers_next(FAR struct mc_peers_s *peers,
                                    uint8_t first,
                                    FAR const struct mc_peer_s *after)
{
  int i = after != NULL ? (int)(after - peers->table) + 1 : 0;

  for (; i < peers->max; i++)
    {
      if (peers->table[i].used != 0 && peers->table[i].id[0] == first)
        {
          return &peers->table[i];
        }
    }

  return NULL;
}

/****************************************************************************
 * Name: mc_peers_use
 ****************************************************************************/

FAR struct mc_peer_s *mc_peers_use(FAR struct mc_peers_s *peers,
                                   FAR const uint8_t *id)
{
  FAR struct mc_peer_s *peer = mc_peers_find(peers, id);

  if (peer == NULL)
    {
      peer = mc_peers_add(peers, id, true);
    }

  if (peer != NULL)
    {
      /* Never 0 again, which is a free place */

      if (peers->clock < UINT32_MAX)
        {
          peers->clock++;
        }

      /* Heard, or written to, the layer has it too: no page of a reading
       * under way may, since it began before
       */

      peer->used  = peers->clock;
      peer->round = peers->round;
    }

  return peer;
}

/****************************************************************************
 * Name: mc_peers_keep
 ****************************************************************************/

FAR struct mc_peer_s *mc_peers_keep(FAR struct mc_peers_s *peers,
                                    FAR const uint8_t *id)
{
  FAR struct mc_peer_s *peer = mc_peers_use(peers, id);

  /* No room but, in a reading, that of a kept node not named yet */

  if (peer == NULL && mc_peers_name(peers, id, 0, true) != NULL)
    {
      peer = mc_peers_use(peers, id);
    }

  if (peer != NULL)
    {
      peer->kept = true;
    }

  return peer;
}

/****************************************************************************
 * Name: mc_peers_mark, mc_peers_name, mc_peers_sweep
 ****************************************************************************/

void mc_peers_mark(FAR struct mc_peers_s *peers)
{
  peers->round++;
}

FAR struct mc_peer_s *mc_peers_name(FAR struct mc_peers_s *peers,
                                    FAR const uint8_t *id,
                                    int64_t announced, bool kept)
{
  FAR struct mc_peer_s *peer = mc_peers_find(peers, id);

  if (peer == NULL)
    {
      peer = mc_peers_add(peers, id, false);
      if (peer == NULL)
        {
          return NULL;
        }

      peer->used = 1;             /* Longer ago than any that was */
    }

  peer->round = peers->round;
  peer->kept  = kept;
  mc_peers_announced(peer, announced);
  return peer;
}

int mc_peers_sweep(FAR struct mc_peers_s *peers)
{
  int gone = 0;
  int i;

  /* Without a mark every node is of this round */

  for (i = 0; i < peers->max; i++)
    {
      if (peers->table[i].used != 0 &&
          peers->table[i].round != peers->round)
        {
          pnut_wipe(&peers->table[i], sizeof(peers->table[i]));
          gone++;
        }
    }

  return gone;
}

/****************************************************************************
 * Name: mc_peers_announced
 ****************************************************************************/

bool mc_peers_announced(FAR struct mc_peer_s *peer, int64_t announced)
{
  if (announced <= peer->announced)
    {
      return false;
    }

  peer->announced = announced;
  return true;
}

/****************************************************************************
 * Name: mc_peers_secret
 ****************************************************************************/

FAR struct mc_peer_s *mc_peers_secret(FAR struct mc_peers_s *peers,
                                      FAR const uint8_t *id,
                                      FAR const uint8_t *secret)
{
  FAR struct mc_peer_s *peer = mc_peers_find(peers, id);

  if (peer == NULL)
    {
      return NULL;
    }

  if (secret == NULL)
    {
      peer->shared = MC_PEERS_SECRET_NEVER;
      return peer;
    }

  memcpy(peer->secret, secret, MC_PEERS_SECRET);
  peer->shared = MC_PEERS_SECRET_MADE;
  return peer;
}

/****************************************************************************
 * Name: mc_peers_route, mc_peers_unroute
 ****************************************************************************/

int mc_peers_route(FAR struct mc_peer_s *peer, uint8_t path_len,
                   FAR const uint8_t *path)
{
  size_t len = PEERS_HOPS(path_len) * PEERS_SIZE(path_len);

  if (PEERS_SIZE(path_len) > PEERS_SIZE_MAX || len > MC_PEERS_PATH)
    {
      return -EINVAL;
    }

  if (len > 0)
    {
      memcpy(peer->path, path, len);
    }

  peer->path_len = path_len;
  peer->routed   = true;
  return OK;
}

void mc_peers_unroute(FAR struct mc_peer_s *peer)
{
  peer->routed = false;
}

/****************************************************************************
 * Name: mc_peers_hops
 ****************************************************************************/

int mc_peers_hops(FAR const struct mc_peer_s *peer)
{
  return peer->routed ? PEERS_HOPS(peer->path_len) : -1;
}

/****************************************************************************
 * Name: mc_peers_renew
 ****************************************************************************/

void mc_peers_renew(FAR struct mc_peers_s *peers)
{
  FAR struct mc_peer_s *peer;
  int i;

  for (i = 0; i < peers->max; i++)
    {
      peer = &peers->table[i];
      pnut_wipe(peer->secret, sizeof(peer->secret));
      peer->routed = false;
      if (peer->shared == MC_PEERS_SECRET_MADE)
        {
          peer->shared = MC_PEERS_SECRET_NONE;
        }
    }
}

/****************************************************************************
 * pnut-os/src/meshcore/mc_traffic.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What the MeshCore provider hears and sends (RFC 0039), behind struct
 * mc_ops_s of mc.h, which keeps the connections to the mesh layer and to
 * Radio.
 *
 * It is in four files.  This one has what the others share: the queue to
 * Radio, the packets known, the secrets asked of the worker, the one timer.
 * mc_hear.h has the packets heard, mc_say.h the owner's texts, mc_announce.h
 * the adverts.  Each of those is called from here, and calls the functions
 * below; none of them calls another, but for mc_say_own_told().
 *
 * Everything that has to go out goes in mc_traffic_go(), at the end of each
 * event: the files only write down what is to go.  So a connection found
 * lost ends all of it in one place, mc_traffic.c's stop().
 */

#ifndef __PNUT_OS_MESHCORE_MC_TRAFFIC_H
#define __PNUT_OS_MESHCORE_MC_TRAFFIC_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/crypto.h>
#include <pnut/timer.h>

#include "mc.h"
#include "mc_announce.h"
#include "mc_hear.h"
#include "mc_packet.h"
#include "mc_peers.h"
#include "mc_queue.h"
#include "mc_say.h"
#include "mc_seen.h"

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A receipt or a returned path in the queue */

struct mc_traffic_reply_s
{
  bool used;
  bool answers;                   /* A packet heard, which counts as not
                                   * answered when this one is dropped */
  uint8_t packet[MC_PACKET_ID];
};

/* A secret being made, or waiting for the worker */

struct mc_traffic_secret_s
{
  bool used;
  uint8_t id[PNUT_ED25519_PUBLIC];
};

/* About 13 KB: on the heap */

struct mc_traffic_s
{
  FAR struct mc_s *mc;
  bool run;                       /* Ordered to */
  bool on;                        /* The radio is open */
  bool warned;                    /* ... and does not send: the log says so
                                   * once, until it is opened again */

  /* ... on this one's channel, or was; NULL before the first */

  FAR const struct mc_preset_s *preset;
  struct mc_queue_s queue;
  struct mc_seen_s seen;

  /* mc_traffic.c's own */

  FAR struct pnut_timer_s *timer;
  bool going;                     /* In mc_traffic_go(), */
  bool again;                     /* and there is more to do */
  bool know;                      /* The layer's nodes are to be read */
  struct mc_traffic_reply_s replies[MC_QUEUE_PACKETS];
  struct mc_traffic_secret_s secrets[MC_WORKS + 1];

  struct mc_hear_s hear;
  struct mc_say_s say;
  struct mc_announce_s announce;
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

/* For struct mc_config_s, its arg a struct mc_traffic_s */

extern const struct mc_ops_s g_mc_traffic;

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mc_traffic_new, mc_traffic_free
 *
 * Description:
 *   The traffic of a provider, which mc.c makes as it starts.  It is freed,
 *   wiped, after its stop() was called.
 *
 * Returned Value:
 *   It, or NULL without memory.
 *
 ****************************************************************************/

FAR struct mc_traffic_s *mc_traffic_new(FAR struct mc_s *mc);
void mc_traffic_free(FAR struct mc_traffic_s *t);

/****************************************************************************
 * Name: mc_traffic_go
 *
 * Description:
 *   Do all there is to do now, and set the timer for what comes next.
 *   Called at the end of whatever happens here; from inside it, too, when it
 *   goes round once more.
 *
 ****************************************************************************/

void mc_traffic_go(FAR struct mc_traffic_s *t);

/****************************************************************************
 * Name: mc_traffic_secret
 *
 * Description:
 *   Have the secret shared with a node made, on the worker, unless it is
 *   being made.  mc_hear_go_on() and mc_say_go_on() are called when any is.
 *
 * Returned Value:
 *   Zero (OK): it comes; -EBUSY with no room at the worker, and another one
 *   comes; another negated errno value when it cannot be made.
 *
 ****************************************************************************/

int mc_traffic_secret(FAR struct mc_traffic_s *t, FAR const uint8_t *id);

/****************************************************************************
 * Name: mc_traffic_keep
 *
 * Description:
 *   A node the owner writes with, kept (mc_peers_keep()), whatever room it
 *   takes.
 *
 * Returned Value:
 *   The node; NULL only for a table of none.
 *
 ****************************************************************************/

FAR struct mc_peer_s *mc_traffic_keep(FAR struct mc_traffic_s *t,
                                      FAR const uint8_t *id);

/****************************************************************************
 * Name: mc_traffic_frame, mc_traffic_seal
 *
 * Description:
 *   A packet of ours, whole, of MC_QUEUE_DATA bytes at most.
 *   mc_traffic_seal() encrypts its inside for a node, whose secret is made.
 *
 * Input Parameters:
 *   type  - enum mc_packet_type_e.
 *   along - The node along whose way it goes, direct; NULL: to everyone.
 *   way   - Whether it goes along the way to the node; else to everyone.
 *   raw   - MC_QUEUE_DATA bytes.
 *
 * Returned Value:
 *   The packet's length, or a negated errno value.
 *
 ****************************************************************************/

int mc_traffic_frame(FAR struct mc_traffic_s *t, uint8_t type,
                     FAR const struct mc_peer_s *along,
                     FAR const uint8_t *payload, size_t len,
                     FAR uint8_t *raw);
int mc_traffic_seal(FAR struct mc_traffic_s *t, uint8_t type,
                    FAR const struct mc_peer_s *peer, bool way,
                    FAR const uint8_t *plain, size_t len, FAR uint8_t *raw);

/****************************************************************************
 * Name: mc_traffic_reply
 *
 * Description:
 *   A receipt or a returned path to the queue.
 *
 * Input Parameters:
 *   raw, len - The packet.
 *   when     - Not before, ms.
 *   answers  - The identity of the packet that it answers, a text's or a
 *              returned path's: one that was answered in the last ten
 *              minutes gets no other.  NULL when it answers none.
 *
 ****************************************************************************/

void mc_traffic_reply(FAR struct mc_traffic_s *t, FAR const uint8_t *raw,
                      size_t len, uint64_t when, FAR const uint8_t *answers);

/****************************************************************************
 * Name: mc_traffic_random
 *
 * Description:
 *   Random bytes that only make a packet unlike others, or a wait unlike
 *   another phone's: zeros when there are none.
 *
 ****************************************************************************/

void mc_traffic_random(FAR struct mc_traffic_s *t, FAR void *buf,
                       size_t len);

#endif /* __PNUT_OS_MESHCORE_MC_TRAFFIC_H */

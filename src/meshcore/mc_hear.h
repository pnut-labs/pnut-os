/****************************************************************************
 * pnut-os/src/meshcore/mc_hear.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What the MeshCore provider does with a packet heard (RFC 0039): a node
 * and a text told to the mesh layer, a receipt and a way taken, and what
 * goes back for them.  A part of mc_traffic.h, which says how the files
 * belong together.
 *
 * A receipt goes back once the layer has the text on flash.  Until then the
 * text's packet, and the way it came, wait here.
 */

#ifndef __PNUT_OS_MESHCORE_MC_HEAR_H
#define __PNUT_OS_MESHCORE_MC_HEAR_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/crypto.h>

#include "pnut/radio.pnut.h"

#include "mc_packet.h"
#include "mc_text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Packets that wait for the secret shared with a node.  One more is let go,
 * and another repeater's copy of it may be taken.
 */

#define MC_HEAR_PACKETS   4

/* Texts the layer has and has said nothing of: the 8 that it keeps waiting
 * for Messages, and the 2 that it may not have answered yet
 */

#define MC_HEAR_TEXTS     10

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mc_traffic_s;

/* A text given to the layer.  Each try of a sender's is one, under the same
 * key, until the layer has said that it took the newer.
 */

struct mc_hear_text_s
{
  uint32_t number;                /* mc_received()'s; 0: a free place */
  bool group;                     /* A channel's: no receipt */
  char key[MC_TEXT_KEY];
  uint8_t packet[MC_PACKET_ID];

  /* What its receipt is made of */

  uint8_t from[PNUT_ED25519_PUBLIC];
  uint8_t receipt[MC_PACKET_RECEIPT];
  uint8_t attempt;
  bool flooded;                   /* It came by everyone, on this path */
  uint8_t pathlen;
  uint8_t path[MC_PACKET_PATH];
  uint64_t ended;                 /* The packet, ms */
};

struct mc_hear_s
{
  /* That file's own */

  bool waits[MC_HEAR_PACKETS];
  pnut_radio_packet_t packets[MC_HEAR_PACKETS];
  struct mc_hear_text_s texts[MC_HEAR_TEXTS];
  uint32_t number;                /* The last text's */
  uint32_t passed;                /* Packets that were nothing for us, */
  uint64_t passed_told;           /* and when the log was told of them */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Any of these may find the layer gone, and all of it dropped, before it
 * returns.
 */

/****************************************************************************
 * Name: mc_hear_packet, mc_hear_go_on
 *
 * Description:
 *   A packet as Radio gave it, seen to.  mc_hear_go_on() is for those that
 *   waited, once a secret shared with a node is made.
 *
 ****************************************************************************/

void mc_hear_packet(FAR struct mc_traffic_s *t,
                    FAR const pnut_radio_packet_t *in);
void mc_hear_go_on(FAR struct mc_traffic_s *t);

/****************************************************************************
 * Name: mc_hear_received, mc_hear_stored
 *
 * Description:
 *   What the layer says of a text: that it took it or had no room, then
 *   what became of it (struct mc_ops_s, received() and stored()).
 *
 ****************************************************************************/

void mc_hear_received(FAR struct mc_traffic_s *t, uint32_t number,
                      bool taken);
void mc_hear_stored(FAR struct mc_traffic_s *t, FAR const char *key,
                    bool kept);

/****************************************************************************
 * Name: mc_hear_drop
 *
 * Description:
 *   All that waits is over.  Its packets are as never heard: a copy of one
 *   that comes later is taken.
 *
 ****************************************************************************/

void mc_hear_drop(FAR struct mc_traffic_s *t);

#endif /* __PNUT_OS_MESHCORE_MC_HEAR_H */

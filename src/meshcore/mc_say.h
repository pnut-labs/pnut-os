/****************************************************************************
 * pnut-os/src/meshcore/mc_say.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The owner's texts (RFC 0039), to a node and into a channel: looked at,
 * given a time of their own, made into packets, and reported.  When each
 * goes, and how often, is mc_queue.h's.  A part of mc_traffic.h.
 */

#ifndef __PNUT_OS_MESHCORE_MC_SAY_H
#define __PNUT_OS_MESHCORE_MC_SAY_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "pnut/mesh_provider.pnut.h"

#include "mc_queue.h"
#include "mc_text.h"

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mc_traffic_s;

/* A text to a node, kept until it is over: each try is made of it anew */

struct mc_say_text_s
{
  uint32_t order;
  uint32_t time;                  /* The one it carries */
  bool queued;                    /* Not yet: the node's secret is made */
  uint8_t id[MC_QUEUE_ID];
  char text[MC_TEXT_MAX + 1];
};

struct mc_say_s
{
  /* That file's own */

  struct mc_say_text_s texts[MC_QUEUE_TEXTS];     /* As they were ordered */
  uint8_t count;
  bool timed;                     /* A text has had its time since the
                                   * program began: struct mc_s's text_last
                                   * is the last one used, to the second */
  bool owed;                      /* The layer is to hear of that time */
  uint64_t told;                  /* When it last did, ms; 0: never */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Any of these may find the layer gone, and all of it dropped, before it
 * returns.
 */

/****************************************************************************
 * Name: mc_say_text
 *
 * Description:
 *   The order to send a text.  What can be wrong with it is reported at
 *   once: a node or a channel that there is not, a text that MeshCore's
 *   nodes would not take.
 *
 ****************************************************************************/

void mc_say_text(FAR struct mc_traffic_s *t,
                 FAR const pnut_mesh_provider_text_t *in);

/****************************************************************************
 * Name: mc_say_give_up, mc_say_drop
 *
 * Description:
 *   A text, or all of them, over without a report.
 *
 ****************************************************************************/

void mc_say_give_up(FAR struct mc_traffic_s *t, uint32_t order);
void mc_say_drop(FAR struct mc_traffic_s *t);

/****************************************************************************
 * Name: mc_say_go_on
 *
 * Description:
 *   A secret shared with a node is made: the texts that waited go to the
 *   queue, in the order they were ordered.
 *
 ****************************************************************************/

void mc_say_go_on(FAR struct mc_traffic_s *t);

/****************************************************************************
 * Name: mc_say_make, mc_say_told
 *
 * Description:
 *   The queue's: a try's packet (struct mc_queue_ops_s, make()), and what
 *   became of a text.
 *
 ****************************************************************************/

int mc_say_make(FAR struct mc_traffic_s *t, uint32_t order, int attempt,
                bool everyone, FAR struct mc_queue_try_s *out);
void mc_say_told(FAR struct mc_traffic_s *t,
                 FAR const struct mc_queue_told_s *told);

/****************************************************************************
 * Name: mc_say_run, mc_say_own_told
 *
 * Description:
 *   Tell the layer the last text's time, if it is to know of it: at most
 *   once a minute.  mc_say_own_told() is for whoever tells it of the owner's
 *   node for another reason, with that time in it.
 *
 * Returned Value:
 *   The ms until it wants to be called again, or MC_QUEUE_IDLE.
 *
 ****************************************************************************/

uint32_t mc_say_run(FAR struct mc_traffic_s *t, uint64_t now);
void mc_say_own_told(FAR struct mc_traffic_s *t, uint64_t now);

#endif /* __PNUT_OS_MESHCORE_MC_SAY_H */

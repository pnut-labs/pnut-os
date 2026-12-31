/****************************************************************************
 * pnut-os/src/meshcore/mc_announce.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The owner's node told of to others (RFC 0039): when an advert is due, and
 * its making.  A part of mc_traffic.h.
 *
 * By itself one goes to the neighbours, soon after the mesh starts, after a
 * new identity and after another preset; and one across the mesh as often as
 * the owner's setting says, at least a minute after the neighbours'.  Both
 * wait for the clock to be known, for a region, and for the end of airplane
 * mode, so that the time in them is right as they go.  Radio keeps them to
 * their half of the hour (pnut/radio.proto, spare).
 */

#ifndef __PNUT_OS_MESHCORE_MC_ANNOUNCE_H
#define __PNUT_OS_MESHCORE_MC_ANNOUNCE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "mc_queue.h"

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mc_traffic_s;

/* The adverts there may be at once, one of each */

enum mc_announce_e
{
  MC_ANNOUNCE_NEAR = 0,           /* By themselves */
  MC_ANNOUNCE_MESH,
  MC_ANNOUNCE_NEAR_ORDER,         /* By hand */
  MC_ANNOUNCE_MESH_ORDER,
  MC_ANNOUNCES
};

/* Where one is */

enum mc_announce_state_e
{
  MC_ANNOUNCE_NONE = 0,
  MC_ANNOUNCE_WANTED,             /* The worker had no room for it yet */
  MC_ANNOUNCE_SIGNING,
  MC_ANNOUNCE_QUEUED
};

struct mc_announce_one_s
{
  uint8_t state;                  /* enum mc_announce_state_e */
  uint32_t order;
  int64_t clock;                  /* The clock's as it was made, seconds */
};

struct mc_announce_s
{
  /* That file's own.  Times in ms, 0 for never */

  struct mc_announce_one_s ones[MC_ANNOUNCES];
  bool near;                      /* The neighbours' is owed, */
  uint64_t near_due;              /* not before then; 0: something that it
                                   * needs is not there */
  uint64_t near_over;             /* When it went, or failed */
  uint64_t mesh_made;             /* The mesh's own: when the last was */
  uint64_t again;                 /* The worker is asked again */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Any of these may find the layer gone, and all of it dropped, before it
 * returns.
 */

/****************************************************************************
 * Name: mc_announce_near
 *
 * Description:
 *   An advert to the neighbours is due, 5 to 30 s from now, or from when the
 *   radio is open, the clock known and sending allowed: at random, since
 *   many phones may start, or hear of the time, at once.
 *
 ****************************************************************************/

void mc_announce_near(FAR struct mc_traffic_s *t);

/****************************************************************************
 * Name: mc_announce_order
 *
 * Description:
 *   The order for one by hand, reported when it is on the air, or why it is
 *   not.
 *
 ****************************************************************************/

void mc_announce_order(FAR struct mc_traffic_s *t, uint32_t order,
                       bool neighbours);

/****************************************************************************
 * Name: mc_announce_run
 *
 * Description:
 *   See to those that are due.
 *
 * Returned Value:
 *   The ms until it wants to be called again, or MC_QUEUE_IDLE while only an
 *   event can bring more to do.
 *
 ****************************************************************************/

uint32_t mc_announce_run(FAR struct mc_traffic_s *t, uint64_t now);

/****************************************************************************
 * Name: mc_announce_told, mc_announce_drop
 *
 * Description:
 *   What became of one (the queue's told(), whose number is enum
 *   mc_announce_e); and all of them over, unreported.
 *
 ****************************************************************************/

void mc_announce_told(FAR struct mc_traffic_s *t,
                      FAR const struct mc_queue_told_s *told);
void mc_announce_drop(FAR struct mc_traffic_s *t);

#endif /* __PNUT_OS_MESHCORE_MC_ANNOUNCE_H */

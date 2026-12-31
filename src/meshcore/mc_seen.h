/****************************************************************************
 * pnut-os/src/meshcore/mc_seen.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_MESHCORE_MC_SEEN_H
#define __PNUT_OS_MESHCORE_MC_SEEN_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MC_SEEN_ID           8        /* A packet's identity, in bytes */
#define MC_SEEN_PACKETS      160      /* Packets remembered */
#define MC_SEEN_ANSWERED     64       /* Packets answered remembered */
#define MC_SEEN_ANSWERED_MS  600000   /* ... for 10 minutes */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* Repeats (RFC 0039): the packets heard and sent lately, and those answered
 * lately: a direct message with a receipt, a returned path with one of ours.
 * A packet is known by its identity: the first 8 bytes of SHA-256 of its
 * payload's type and its payload, so the same packet by another way is the
 * same.
 *
 * The two are apart: a packet recorded and sent again once 160 others have
 * passed is new to the first, and still gets no second answer.
 *
 * All zeros is an empty one.  About 2.3 KB: on the heap, not on a stack.
 */

struct mc_seen_answered_s
{
  uint8_t id[MC_SEEN_ID];
  uint64_t at;                    /* When, in ms */
};

struct mc_seen_s
{
  /* This file's own, the oldest first */

  uint8_t packets[MC_SEEN_PACKETS][MC_SEEN_ID];
  struct mc_seen_answered_s answered[MC_SEEN_ANSWERED];
  uint8_t npackets;
  uint8_t nanswered;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Every "now" is in ms, of a clock that never goes back */

/****************************************************************************
 * Name: mc_seen_init
 *
 * Description:
 *   Forget everything.
 *
 ****************************************************************************/

void mc_seen_init(FAR struct mc_seen_s *seen);

/****************************************************************************
 * Name: mc_seen_before, mc_seen_forget
 *
 * Description:
 *   Whether a packet is among the last 160; and now it is.  What the
 *   provider sends goes in too, so that a repeater's copy of it is not
 *   news.  Hearing one again does not keep it longer.
 *
 *   mc_seen_forget() takes one out again: a packet there was no room for,
 *   so that another repeater's copy of it has its chance.
 *
 ****************************************************************************/

bool mc_seen_before(FAR struct mc_seen_s *seen, FAR const uint8_t *id);
void mc_seen_forget(FAR struct mc_seen_s *seen, FAR const uint8_t *id);

/****************************************************************************
 * Name: mc_seen_answered, mc_seen_answer, mc_seen_unanswer
 *
 * Description:
 *   Whether a direct message had its receipt, or a returned path one of
 *   ours, in the last 10 minutes.  mc_seen_answered() only looks, when the
 *   packet is heard; mc_seen_answer() looks, and now it had, as its answer
 *   is queued; mc_seen_unanswer() takes it back, when that answer was
 *   dropped.
 *
 *   A sender's next try is another packet, and has its own receipt.  With
 *   more than 64 in 10 minutes the oldest is forgotten early.
 *
 ****************************************************************************/

bool mc_seen_answered(FAR const struct mc_seen_s *seen,
                      FAR const uint8_t *id, uint64_t now);
bool mc_seen_answer(FAR struct mc_seen_s *seen, FAR const uint8_t *id,
                    uint64_t now);
void mc_seen_unanswer(FAR struct mc_seen_s *seen, FAR const uint8_t *id);

#endif /* __PNUT_OS_MESHCORE_MC_SEEN_H */

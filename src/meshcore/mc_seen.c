/****************************************************************************
 * pnut-os/src/meshcore/mc_seen.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Repeats (mc_seen.h; RFC 0039).  Both lists are kept in the order they
 * came in, the oldest first, and closed up when one goes: at most 1.3 KB
 * moved for a packet, of which a few come in a second.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <string.h>

#include "mc_seen.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A packet's place among those heard, or -1 */

static int mc_seen_packet(FAR const struct mc_seen_s *seen,
                          FAR const uint8_t *id)
{
  int i;

  for (i = 0; i < seen->npackets; i++)
    {
      if (memcmp(seen->packets[i], id, MC_SEEN_ID) == 0)
        {
          return i;
        }
    }

  return -1;
}

static void mc_seen_packet_out(FAR struct mc_seen_s *seen, int i)
{
  seen->npackets--;
  memmove(seen->packets[i], seen->packets[i + 1],
          (seen->npackets - i) * sizeof(seen->packets[0]));
}

/* A packet's place among those answered in the last 10 minutes, or -1 */

static int mc_seen_place(FAR const struct mc_seen_s *seen,
                         FAR const uint8_t *id, uint64_t now)
{
  int i;

  for (i = 0; i < seen->nanswered; i++)
    {
      if (now - seen->answered[i].at < MC_SEEN_ANSWERED_MS &&
          memcmp(seen->answered[i].id, id, MC_SEEN_ID) == 0)
        {
          return i;
        }
    }

  return -1;
}

static void mc_seen_answered_out(FAR struct mc_seen_s *seen, int i)
{
  seen->nanswered--;
  memmove(&seen->answered[i], &seen->answered[i + 1],
          (seen->nanswered - i) * sizeof(seen->answered[0]));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_seen_init
 ****************************************************************************/

void mc_seen_init(FAR struct mc_seen_s *seen)
{
  memset(seen, 0, sizeof(*seen));
}

/****************************************************************************
 * Name: mc_seen_before, mc_seen_forget
 ****************************************************************************/

bool mc_seen_before(FAR struct mc_seen_s *seen, FAR const uint8_t *id)
{
  if (mc_seen_packet(seen, id) >= 0)
    {
      return true;
    }

  if (seen->npackets == MC_SEEN_PACKETS)
    {
      mc_seen_packet_out(seen, 0);
    }

  memcpy(seen->packets[seen->npackets++], id, MC_SEEN_ID);
  return false;
}

void mc_seen_forget(FAR struct mc_seen_s *seen, FAR const uint8_t *id)
{
  int i = mc_seen_packet(seen, id);

  if (i >= 0)
    {
      mc_seen_packet_out(seen, i);
    }
}

/****************************************************************************
 * Name: mc_seen_answered, mc_seen_answer, mc_seen_unanswer
 ****************************************************************************/

bool mc_seen_answered(FAR const struct mc_seen_s *seen,
                      FAR const uint8_t *id, uint64_t now)
{
  return mc_seen_place(seen, id, now) >= 0;
}

bool mc_seen_answer(FAR struct mc_seen_s *seen, FAR const uint8_t *id,
                    uint64_t now)
{
  if (mc_seen_place(seen, id, now) >= 0)
    {
      return true;
    }

  /* The oldest is over before any other is */

  if (seen->nanswered == MC_SEEN_ANSWERED)
    {
      mc_seen_answered_out(seen, 0);
    }

  memcpy(seen->answered[seen->nanswered].id, id, MC_SEEN_ID);
  seen->answered[seen->nanswered++].at = now;
  return false;
}

void mc_seen_unanswer(FAR struct mc_seen_s *seen, FAR const uint8_t *id)
{
  int i;

  for (i = seen->nanswered - 1; i >= 0; i--)
    {
      if (memcmp(seen->answered[i].id, id, MC_SEEN_ID) == 0)
        {
          mc_seen_answered_out(seen, i);
        }
    }
}

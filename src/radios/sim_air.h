/****************************************************************************
 * pnut-os/src/radios/sim_air.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_RADIOS_SIM_AIR_H
#define __PNUT_OS_RADIOS_SIM_AIR_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "packetradio.h"
#include "rules.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SIM_AIR_PACKETS  32       /* The latest packets, kept */
#define SIM_AIR_RULES    64
#define SIM_AIR_LINE     768      /* A line, at most, its NUL included */

/* A rule for every radio */

#define SIM_AIR_ANY      UINT32_MAX

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* What a line of the air says */

enum sim_air_line_e
{
  SIM_AIR_BLANK = 0,
  SIM_AIR_ON,                     /* A radio joined */
  SIM_AIR_PACKET,
  SIM_AIR_RULE
};

/* What a rule sets, for the way from one radio to another */

enum sim_air_rule_e
{
  SIM_RULE_PATH = 0,              /* What it takes off the power, dB */
  SIM_RULE_NOISE,                 /* Noise above the receiver's own, dB */
  SIM_RULE_LOSE,                  /* Packets lost, percent */
  SIM_RULE_DAMAGE,                /* Packets damaged, percent */
  SIM_RULE_COUNT
};

/* What became of a packet at a radio */

enum sim_air_fate_e
{
  SIM_FATE_HEARD = 0,
  SIM_FATE_OTHER,                 /* Another channel or configuration */
  SIM_FATE_LATE,                  /* Listening began after it did */
  SIM_FATE_ASLEEP,                /* Too short a preamble for a duty
                                   * cycle */
  SIM_FATE_SENDING,               /* The radio was sending meanwhile */
  SIM_FATE_WEAK,
  SIM_FATE_COLLIDED,
  SIM_FATE_LOST,                  /* By a rule */
  SIM_FATE_COUNT
};

/* A packet on the air, its times in ms on the air's clock */

struct sim_air_packet_s
{
  uint64_t start_ms;
  uint64_t end_ms;
  uint32_t from;                  /* A radio's number, 0 for the tool */
  uint32_t count;                 /* Its sender's packets so far */
  struct radio_lora_s lora;
  bool done;                      /* Its fate at this radio is known */
  uint8_t len;
  uint8_t data[RADIO_PAYLOAD];
};

struct sim_air_rule_s
{
  uint8_t what;                   /* enum sim_air_rule_e */
  uint32_t from;                  /* Or SIM_AIR_ANY */
  uint32_t to;
  int32_t value;
};

/* The air, as its file tells it: the latest packets, in a ring, and the
 * rules, a later one before an earlier
 */

struct sim_air_s
{
  struct sim_air_packet_s packets[SIM_AIR_PACKETS];
  unsigned int npackets;          /* Read so far */
  struct sim_air_rule_s rules[SIM_AIR_RULES];
  unsigned int nrules;
  uint32_t radios;                /* That joined */
  uint64_t seed;
};

/* How a radio listens */

struct sim_air_ear_s
{
  uint32_t number;                /* The radio's, from 1 */
  struct radio_lora_s lora;
  uint64_t since_ms;
  uint32_t gap_us;                /* A duty cycle's sleep and listen, 0 for
                                   * always */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: sim_air_init
 *
 * Description:
 *   An empty air, without rules.
 *
 ****************************************************************************/

void sim_air_init(FAR struct sim_air_s *air);

/****************************************************************************
 * Name: sim_air_line
 *
 * Description:
 *   Take in a line of the air's file, its newline cut off.  It is changed.
 *
 * Returned Value:
 *   What it says (enum sim_air_line_e); -EINVAL for a line that is not
 *   understood; -ENOSPC for one rule too many.
 *
 ****************************************************************************/

int sim_air_line(FAR struct sim_air_s *air, FAR char *line);

/****************************************************************************
 * Name: sim_air_format
 *
 * Description:
 *   A packet's line, its newline included.
 *
 * Returned Value:
 *   Its length, or -ENOSPC.
 *
 ****************************************************************************/

int sim_air_format(FAR const struct sim_air_packet_s *packet,
                   FAR char *line, size_t size);

/****************************************************************************
 * Name: sim_air_latest
 *
 * Description:
 *   The packet taken in last, or NULL.
 *
 ****************************************************************************/

FAR struct sim_air_packet_s *sim_air_latest(FAR struct sim_air_s *air);

/****************************************************************************
 * Name: sim_air_ended
 *
 * Description:
 *   The oldest packet that has ended and is not done, or NULL.
 *
 ****************************************************************************/

FAR struct sim_air_packet_s *sim_air_ended(FAR struct sim_air_s *air,
                                           uint64_t now_ms);

/****************************************************************************
 * Name: sim_air_fate
 *
 * Description:
 *   What becomes of a packet that has ended at a radio (enum
 *   sim_air_fate_e), and, when it is heard, what the radio reads.
 *
 ****************************************************************************/

int sim_air_fate(FAR const struct sim_air_s *air,
                 FAR const struct sim_air_packet_s *packet,
                 FAR const struct sim_air_ear_s *ear,
                 FAR struct radio_heard_s *heard);

/****************************************************************************
 * Name: sim_air_busy
 *
 * Description:
 *   Whether a radio finds somebody else sending on its channel.
 *
 ****************************************************************************/

bool sim_air_busy(FAR const struct sim_air_s *air,
                  FAR const struct sim_air_ear_s *ear, uint64_t now_ms);

#endif /* __PNUT_OS_RADIOS_SIM_AIR_H */

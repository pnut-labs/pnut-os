/****************************************************************************
 * pnut-os/tests/unit/mc_broken.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Broken packets for the MeshCore provider's tests (RFC 0039), random or
 * made of the vectors' ones (vectors/meshcore), the same in every run.
 */

#ifndef __PNUT_OS_TESTS_UNIT_MC_BROKEN_H
#define __PNUT_OS_TESTS_UNIT_MC_BROKEN_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MCB_SEED      UINT64_C(0x6d657368636f7265)
#define MCB_MOST      255         /* Bytes that Radio may give */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A packet, or an inside: what comes out of the cipher */

struct mcb_bytes_s
{
  uint8_t len;
  uint8_t bytes[MCB_MOST];
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The vectors' packets and insides read, and the numbers begun anew from
 * MCB_SEED
 */

void mcb_broken_open(void);

/* A random number under limit */

uint32_t mcb_random(uint32_t limit);

/* A packet, one in four of them random bytes, the others a vector's broken
 * once or more; and an inside, a vector's broken so
 */

void mcb_broken_packet(FAR struct mcb_bytes_s *out);
void mcb_broken_inside(FAR struct mcb_bytes_s *out);

/* A packet broken once more */

void mcb_break(FAR struct mcb_bytes_s *out);

#endif /* __PNUT_OS_TESTS_UNIT_MC_BROKEN_H */

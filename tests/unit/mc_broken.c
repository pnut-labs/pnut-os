/****************************************************************************
 * pnut-os/tests/unit/mc_broken.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Broken packets for the MeshCore provider's tests (mc_broken.h) */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <cmocka.h>

#include "mc_broken.h"
#include "mc_vectors.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define BROKEN_VECTORS  256

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct mcv_s g_v;
static struct mcb_bytes_s g_packets[BROKEN_VECTORS];
static struct mcb_bytes_s g_insides[BROKEN_VECTORS];
static int g_npackets;
static int g_ninsides;
static uint64_t g_random;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Keep a field of a vector, when it has bytes */

static void broken_keep(FAR struct mcb_bytes_s *samples, FAR int *count,
                        FAR const char *value)
{
  uint8_t bytes[MCV_BYTES];
  int len = mcv_hex(value, bytes, sizeof(bytes));

  assert_true(len > 0 && len <= MCB_MOST && *count < BROKEN_VECTORS);
  samples[*count].len = len;
  memcpy(samples[*count].bytes, bytes, len);
  (*count)++;
}

/****************************************************************************
 * Name: broken_once
 *
 * Description:
 *   Break the packet, or the inside, in one of the ways there are.
 *
 * Input Parameters:
 *   samples, count - What it was taken from, to join another to it.
 *   at             - Where its path length byte is.
 *
 ****************************************************************************/

static void broken_once(FAR struct mcb_bytes_s *out,
                        FAR const struct mcb_bytes_s *samples, int count,
                        int at)
{
  static const uint8_t extremes[] =
  {
    0x00, 0x01, 0x3f, 0x40, 0x60, 0x61, 0x7f, 0x80, 0x95, 0x96, 0xbf, 0xc0,
    0xff
  };

  FAR const struct mcb_bytes_s *other;
  int len;
  int i;

  switch (mcb_random(6))
    {
      case 0:                     /* Some bits flipped */
        for (i = 1 + mcb_random(8); i > 0 && out->len > 0; i--)
          {
            out->bytes[mcb_random(out->len)] ^= 1 << mcb_random(8);
          }
        break;

      case 1:                     /* Cut */
        out->len = mcb_random(out->len + 1);
        break;

      case 2:                     /* Lengthened */
        len = out->len + mcb_random(MCB_MOST - out->len + 1);
        while (out->len < len)
          {
            out->bytes[out->len++] = mcb_random(256);
          }
        break;

      case 3:                     /* The path said to be another length */
        if (at < out->len)
          {
            out->bytes[at] = extremes[mcb_random(sizeof(extremes))];
          }
        break;

      case 4:                     /* The start of one, the end of another */
        other = &samples[mcb_random(count)];
        i     = mcb_random(other->len + 1);
        len   = mcb_random(out->len + 1);
        while (i < other->len && len < MCB_MOST)
          {
            out->bytes[len++] = other->bytes[i++];
          }

        out->len = len;
        break;

      default:                    /* A byte that is anything, or at its end */
        if (out->len > 0)
          {
            i = mcb_random(out->len);
            out->bytes[i] = mcb_random(2) != 0 ? mcb_random(256) :
                            mcb_random(2) != 0 ? 0xff : 0;
          }
        break;
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mcb_broken_open
 ****************************************************************************/

void mcb_broken_open(void)
{
  FAR const char *value;
  int i;
  int n;

  g_random   = MCB_SEED;
  g_npackets = 0;
  g_ninsides = 0;
  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  while ((n = mcv_next(&g_v)) > 0)
    {
      for (i = 0; (value = mcv_nth(&g_v, "packet", i)) != NULL; i++)
        {
          broken_keep(g_packets, &g_npackets, value);
        }

      value = mcv_field(&g_v, "plain");
      if (value != NULL)
        {
          broken_keep(g_insides, &g_ninsides, value);
        }
    }

  assert_int_equal(n, 0);
  mcv_close(&g_v);
  assert_true(g_npackets > 100 && g_ninsides > 15);
}

/* splitmix64 */

uint32_t mcb_random(uint32_t limit)
{
  uint64_t z;

  g_random += UINT64_C(0x9e3779b97f4a7c15);
  z = g_random;
  z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
  z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
  return (uint32_t)((z ^ (z >> 31)) >> 32) % limit;
}

/****************************************************************************
 * Name: mcb_broken_packet, mcb_broken_inside, mcb_break
 ****************************************************************************/

void mcb_break(FAR struct mcb_bytes_s *out)
{
  int way = out->bytes[0] & 3;

  broken_once(out, g_packets, g_npackets, way == 0 || way == 3 ? 5 : 1);
}

void mcb_broken_packet(FAR struct mcb_bytes_s *out)
{
  int i;

  if (mcb_random(4) == 0)
    {
      out->len = mcb_random(MCB_MOST + 1);
      for (i = 0; i < out->len; i++)
        {
          out->bytes[i] = mcb_random(256);
        }

      /* Else three in four would have another version */

      out->bytes[0] &= mcb_random(4) != 0 ? 0x3f : 0xff;
      return;
    }

  *out = g_packets[mcb_random(g_npackets)];
  for (i = 1 + mcb_random(3); i > 0; i--)
    {
      mcb_break(out);
    }
}

void mcb_broken_inside(FAR struct mcb_bytes_s *out)
{
  int i;

  *out = g_insides[mcb_random(g_ninsides)];
  for (i = 1 + mcb_random(3); i > 0; i--)
    {
      broken_once(out, g_insides, g_ninsides, 0);
    }
}

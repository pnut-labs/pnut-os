/****************************************************************************
 * pnut-os/tests/unit/test_mc_seen.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The MeshCore provider's memory of repeats (RFC 0039): the last 160
 * packets, and the direct messages answered with a receipt, for 10 minutes.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <cmocka.h>

#include "mc_seen.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define MINUTE   60000

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct mc_seen_s g_seen;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The identity of the n-th packet, which only its last bytes tell from the
 * others'; good for this call and the next
 */

static FAR const uint8_t *packet(uint32_t n)
{
  static uint8_t ids[2][MC_SEEN_ID];
  static int which;

  which ^= 1;
  memset(ids[which], 0xa5, MC_SEEN_ID);
  ids[which][MC_SEEN_ID - 2] = (uint8_t)(n >> 8);
  ids[which][MC_SEEN_ID - 1] = (uint8_t)n;
  return ids[which];
}

/* Packets first to last heard, each for the first time */

static void hear(uint32_t first, uint32_t last)
{
  uint32_t n;

  for (n = first; n <= last; n++)
    {
      assert_false(mc_seen_before(&g_seen, packet(n)));
    }
}

static int setup(void **state)
{
  memset(&g_seen, 0xff, sizeof(g_seen));
  mc_seen_init(&g_seen);
  return 0;
}

/****************************************************************************
 * Name: test_seen_repeat
 *
 * Description:
 *   A packet is new once.  Nothing is seen at the start, an identity of
 *   zeros neither.
 *
 ****************************************************************************/

static void test_seen_repeat(void **state)
{
  static const uint8_t zeros[MC_SEEN_ID];

  assert_false(mc_seen_before(&g_seen, zeros));
  assert_true(mc_seen_before(&g_seen, zeros));

  assert_false(mc_seen_before(&g_seen, packet(1)));
  assert_false(mc_seen_before(&g_seen, packet(2)));
  assert_true(mc_seen_before(&g_seen, packet(1)));
  assert_true(mc_seen_before(&g_seen, packet(2)));

  mc_seen_init(&g_seen);
  assert_false(mc_seen_before(&g_seen, packet(1)));
}

/****************************************************************************
 * Name: test_seen_160
 *
 * Description:
 *   A packet is still known after 159 others, and new again after 160.
 *   Heard again meanwhile, it is not kept for longer.
 *
 ****************************************************************************/

static void test_seen_160(void **state)
{
  hear(1, 160);                   /* 1, then 159 others */
  assert_true(mc_seen_before(&g_seen, packet(1)));

  hear(161, 161);                 /* The 160th other */
  assert_true(mc_seen_before(&g_seen, packet(2)));
  assert_false(mc_seen_before(&g_seen, packet(1)));

  /* 1 took the place of 2; all from 3 on are there */

  assert_true(mc_seen_before(&g_seen, packet(3)));
  assert_true(mc_seen_before(&g_seen, packet(161)));
  assert_false(mc_seen_before(&g_seen, packet(2)));
}

/****************************************************************************
 * Name: test_seen_forget
 *
 * Description:
 *   A packet taken out is new at its next copy, and is then remembered as
 *   long as any other.  The others stay for as long as they would have.
 *
 ****************************************************************************/

static void test_seen_forget(void **state)
{
  hear(1, 100);
  mc_seen_forget(&g_seen, packet(50));
  mc_seen_forget(&g_seen, packet(999));     /* Never heard */

  assert_true(mc_seen_before(&g_seen, packet(49)));
  assert_true(mc_seen_before(&g_seen, packet(51)));
  assert_false(mc_seen_before(&g_seen, packet(50)));

  hear(101, 160);
  assert_true(mc_seen_before(&g_seen, packet(1)));

  /* 159 others after its second copy: all but it are gone */

  hear(161, 259);
  assert_true(mc_seen_before(&g_seen, packet(50)));
  assert_false(mc_seen_before(&g_seen, packet(100)));
  assert_false(mc_seen_before(&g_seen, packet(50)));

  /* The newest one, and one taken out of a full table */

  mc_seen_init(&g_seen);
  hear(1, 160);
  mc_seen_forget(&g_seen, packet(160));
  mc_seen_forget(&g_seen, packet(1));
  hear(160, 161);
  assert_true(mc_seen_before(&g_seen, packet(2)));
  assert_false(mc_seen_before(&g_seen, packet(1)));
}

/****************************************************************************
 * Name: test_seen_answered
 *
 * Description:
 *   A packet answered is not answered again: not after 160 others have
 *   passed either, when it is a new packet again; and it is, 10 minutes
 *   later.
 *
 ****************************************************************************/

static void test_seen_answered(void **state)
{
  uint64_t now = 5 * MINUTE;

  assert_false(mc_seen_before(&g_seen, packet(1)));
  assert_false(mc_seen_answered(&g_seen, packet(1), now));
  assert_false(mc_seen_answered(&g_seen, packet(1), now));
  assert_false(mc_seen_answer(&g_seen, packet(1), now));
  assert_true(mc_seen_answered(&g_seen, packet(1), now));
  assert_true(mc_seen_answer(&g_seen, packet(1), now));
  assert_false(mc_seen_answered(&g_seen, packet(2), now));

  hear(1001, 1160);
  assert_false(mc_seen_before(&g_seen, packet(1)));
  assert_true(mc_seen_answered(&g_seen, packet(1), now + 9 * MINUTE));

  /* Asked for again, it is not kept for longer */

  assert_true(mc_seen_answer(&g_seen, packet(1), now + 10 * MINUTE - 1));
  assert_false(mc_seen_answered(&g_seen, packet(1), now + 10 * MINUTE));
  assert_false(mc_seen_answer(&g_seen, packet(1), now + 10 * MINUTE));
  assert_true(mc_seen_answered(&g_seen, packet(1), now + 11 * MINUTE));
  assert_true(mc_seen_answered(&g_seen, packet(1),
                               now + 20 * MINUTE - 1));
  assert_false(mc_seen_answered(&g_seen, packet(1), now + 20 * MINUTE));
}

/****************************************************************************
 * Name: test_seen_answered_full
 *
 * Description:
 *   64 of them: one more, and the oldest is forgotten.  Those older than 10
 *   minutes take no place.
 *
 ****************************************************************************/

static void test_seen_answered_full(void **state)
{
  uint32_t n;

  for (n = 1; n <= 64; n++)
    {
      assert_false(mc_seen_answer(&g_seen, packet(n), n));
    }

  assert_true(mc_seen_answered(&g_seen, packet(1), 64));
  assert_false(mc_seen_answer(&g_seen, packet(65), 65));
  assert_false(mc_seen_answered(&g_seen, packet(1), 65));
  assert_true(mc_seen_answered(&g_seen, packet(2), 65));
  assert_true(mc_seen_answered(&g_seen, packet(65), 65));

  /* 2 to 33 are over; 32 new ones, and none of 34 to 65 goes */

  for (n = 101; n <= 132; n++)
    {
      assert_false(mc_seen_answer(&g_seen, packet(n), 33 + 10 * MINUTE));
    }

  assert_false(mc_seen_answered(&g_seen, packet(33), 33 + 10 * MINUTE));
  assert_true(mc_seen_answered(&g_seen, packet(34), 33 + 10 * MINUTE));
  assert_true(mc_seen_answered(&g_seen, packet(65), 33 + 10 * MINUTE));
}

/****************************************************************************
 * Name: test_seen_unanswer
 *
 * Description:
 *   A receipt that was dropped does not count: the packet is not among
 *   those answered any more, and the others are.
 *
 ****************************************************************************/

static void test_seen_unanswer(void **state)
{
  mc_seen_answer(&g_seen, packet(1), 1);
  mc_seen_answer(&g_seen, packet(2), 2);
  mc_seen_answer(&g_seen, packet(3), 3);
  mc_seen_unanswer(&g_seen, packet(2));
  mc_seen_unanswer(&g_seen, packet(9));     /* Never answered */

  assert_true(mc_seen_answered(&g_seen, packet(1), 4));
  assert_true(mc_seen_answered(&g_seen, packet(3), 4));
  assert_false(mc_seen_answer(&g_seen, packet(2), 4));
  assert_true(mc_seen_answered(&g_seen, packet(2), 5));

  /* Forgetting that it was heard is another thing */

  mc_seen_before(&g_seen, packet(3));
  mc_seen_unanswer(&g_seen, packet(3));
  assert_true(mc_seen_before(&g_seen, packet(3)));
  mc_seen_forget(&g_seen, packet(1));
  assert_true(mc_seen_answered(&g_seen, packet(1), 5));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup(test_seen_repeat, setup),
    cmocka_unit_test_setup(test_seen_160, setup),
    cmocka_unit_test_setup(test_seen_forget, setup),
    cmocka_unit_test_setup(test_seen_answered, setup),
    cmocka_unit_test_setup(test_seen_answered_full, setup),
    cmocka_unit_test_setup(test_seen_unanswer, setup),
  };

  return cmocka_run_group_tests(tests, NULL, NULL);
}

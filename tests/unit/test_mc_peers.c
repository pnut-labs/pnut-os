/****************************************************************************
 * pnut-os/tests/unit/test_mc_peers.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The nodes the MeshCore provider knows (RFC 0039): found by their first
 * byte, their secrets and the ways to them, a full table, and the layer's
 * list read again.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <cmocka.h>

#include "mc_peers.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NODES   8

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct mc_peers_s g_peers;
static struct mc_peer_s g_table[NODES + 1];

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The id of a made-up node, which begins with a byte and ends with n; good
 * for this call and the next
 */

static FAR const uint8_t *node(uint8_t first, uint8_t n)
{
  static uint8_t ids[2][MC_PEERS_ID];
  static int which;

  which ^= 1;
  memset(ids[which], 0x5a, MC_PEERS_ID);
  ids[which][0]               = first;
  ids[which][MC_PEERS_ID - 1] = n;
  return ids[which];
}

/* A secret for node n */

static FAR const uint8_t *secret(uint8_t n)
{
  static uint8_t bytes[MC_PEERS_SECRET];

  memset(bytes, 0xc0, sizeof(bytes));
  bytes[0] = n;
  return bytes;
}

/* Whether nothing of a node's secret is left in the table */

static bool wiped(uint8_t n)
{
  FAR const uint8_t *at = (FAR const uint8_t *)g_table;
  size_t i;

  for (i = 0; i + MC_PEERS_SECRET <= NODES * sizeof(g_table[0]); i++)
    {
      if (memcmp(at + i, secret(n), MC_PEERS_SECRET) == 0)
        {
          return false;
        }
    }

  return true;
}

/* Fill the table with nodes 1 to 8, used in that order, each with a secret
 * and a way of no hops
 */

static void fill(void)
{
  FAR struct mc_peer_s *peer;
  uint8_t n;

  for (n = 1; n <= NODES; n++)
    {
      peer = mc_peers_use(&g_peers, node(0x10, n));
      assert_non_null(peer);
      assert_ptr_equal(mc_peers_secret(&g_peers, peer->id, secret(n)),
                       peer);
      assert_int_equal(mc_peers_route(peer, 0, NULL), 0);
    }
}

static int setup(void **state)
{
  memset(g_table, 0xff, sizeof(g_table));
  memset(&g_peers, 0xff, sizeof(g_peers));
  mc_peers_init(&g_peers, g_table, NODES);
  return 0;
}

/* The place after the table was never written to */

static int teardown(void **state)
{
  FAR const uint8_t *at = (FAR const uint8_t *)&g_table[NODES];
  size_t i;

  for (i = 0; i < sizeof(g_table[0]); i++)
    {
      assert_int_equal(at[i], 0xff);
    }

  return 0;
}

/****************************************************************************
 * Name: test_peers_find
 *
 * Description:
 *   A node is known by its whole id, once it was used; used again, it is
 *   the same one.  It has no secret, no way and no advert at first.
 *
 ****************************************************************************/

static void test_peers_find(void **state)
{
  FAR struct mc_peer_s *peer;

  assert_null(mc_peers_find(&g_peers, node(0x10, 1)));

  peer = mc_peers_use(&g_peers, node(0x10, 1));
  assert_non_null(peer);
  assert_memory_equal(peer->id, node(0x10, 1), MC_PEERS_ID);
  assert_int_equal(peer->shared, MC_PEERS_SECRET_NONE);
  assert_false(peer->routed);
  assert_false(peer->kept);
  assert_true(peer->announced == 0);

  assert_ptr_equal(mc_peers_find(&g_peers, node(0x10, 1)), peer);
  assert_ptr_equal(mc_peers_use(&g_peers, node(0x10, 1)), peer);
  assert_null(mc_peers_find(&g_peers, node(0x10, 2)));
  assert_null(mc_peers_find(&g_peers, node(0x11, 1)));
}

/****************************************************************************
 * Name: test_peers_first_byte
 *
 * Description:
 *   Two nodes of one first byte, and others between them: both are given,
 *   each once.  Zero is a first byte as any other, though no free place has
 *   it for a node.
 *
 ****************************************************************************/

static void test_peers_first_byte(void **state)
{
  FAR struct mc_peer_s *one;
  FAR struct mc_peer_s *two;

  assert_null(mc_peers_next(&g_peers, 0x20, NULL));
  assert_null(mc_peers_next(&g_peers, 0x00, NULL));

  mc_peers_use(&g_peers, node(0x10, 1));
  one = mc_peers_use(&g_peers, node(0x20, 2));
  mc_peers_use(&g_peers, node(0x21, 3));
  two = mc_peers_use(&g_peers, node(0x20, 4));
  mc_peers_use(&g_peers, node(0x10, 5));

  assert_non_null(one);
  assert_non_null(two);
  assert_ptr_equal(mc_peers_next(&g_peers, 0x20, NULL), one);
  assert_ptr_equal(mc_peers_next(&g_peers, 0x20, one), two);
  assert_null(mc_peers_next(&g_peers, 0x20, two));
  assert_null(mc_peers_next(&g_peers, 0x00, NULL));
  assert_null(mc_peers_next(&g_peers, 0x5a, NULL));

  /* The table's last place too */

  mc_peers_use(&g_peers, node(0x10, 6));
  mc_peers_use(&g_peers, node(0x10, 7));
  one = mc_peers_use(&g_peers, node(0x20, 8));
  assert_ptr_equal(one, &g_table[NODES - 1]);
  assert_ptr_equal(mc_peers_next(&g_peers, 0x20, two), one);
  assert_null(mc_peers_next(&g_peers, 0x20, one));
}

/****************************************************************************
 * Name: test_peers_secret
 *
 * Description:
 *   A secret is kept with its node, and wiped with it; an id that is no
 *   public key is remembered as such; one for a node that has gone goes
 *   nowhere.
 *
 ****************************************************************************/

static void test_peers_secret(void **state)
{
  FAR struct mc_peer_s *peer;

  peer = mc_peers_use(&g_peers, node(0x10, 1));
  assert_non_null(peer);
  assert_ptr_equal(mc_peers_secret(&g_peers, node(0x10, 1), secret(1)),
                   peer);
  assert_int_equal(peer->shared, MC_PEERS_SECRET_MADE);
  assert_memory_equal(peer->secret, secret(1), MC_PEERS_SECRET);
  assert_false(wiped(1));

  assert_ptr_equal(mc_peers_use(&g_peers, node(0x10, 1)), peer);
  assert_int_equal(peer->shared, MC_PEERS_SECRET_MADE);

  peer = mc_peers_use(&g_peers, node(0x10, 2));
  assert_ptr_equal(mc_peers_secret(&g_peers, node(0x10, 2), NULL), peer);
  assert_int_equal(peer->shared, MC_PEERS_SECRET_NEVER);

  assert_null(mc_peers_secret(&g_peers, node(0x10, 3), secret(3)));
  assert_true(wiped(3));

  mc_peers_clear(&g_peers);
  assert_true(wiped(1));
  assert_null(mc_peers_find(&g_peers, node(0x10, 1)));
  assert_non_null(mc_peers_use(&g_peers, node(0x10, 1)));
}

/****************************************************************************
 * Name: test_peers_route
 *
 * Description:
 *   A way of no hops is not the same as none.  One is kept, replaced by a
 *   newer one, whatever that is, and dropped.
 *
 ****************************************************************************/

static void test_peers_route(void **state)
{
  static const uint8_t two[4] =
  {
    0xa1, 0xa2, 0xb1, 0xb2
  };

  FAR struct mc_peer_s *peer;

  peer = mc_peers_use(&g_peers, node(0x10, 1));
  assert_non_null(peer);
  assert_false(peer->routed);
  assert_int_equal(mc_peers_hops(peer), -1);

  /* A neighbour; hops of 1, 2 and 3 bytes, none of them */

  assert_int_equal(mc_peers_route(peer, 0x00, NULL), 0);
  assert_true(peer->routed);
  assert_int_equal(mc_peers_hops(peer), 0);
  assert_int_equal(mc_peers_route(peer, 0x80, NULL), 0);
  assert_int_equal(peer->path_len, 0x80);
  assert_int_equal(mc_peers_hops(peer), 0);

  /* 2 hops of 2 bytes */

  assert_int_equal(mc_peers_route(peer, 0x42, two), 0);
  assert_int_equal(peer->path_len, 0x42);
  assert_int_equal(mc_peers_hops(peer), 2);
  assert_memory_equal(peer->path, two, sizeof(two));

  /* Used again, it is there still; another node has none */

  assert_ptr_equal(mc_peers_use(&g_peers, node(0x10, 1)), peer);
  assert_int_equal(mc_peers_hops(peer), 2);
  assert_int_equal(mc_peers_hops(mc_peers_use(&g_peers, node(0x10, 2))),
                   -1);

  mc_peers_unroute(peer);
  assert_false(peer->routed);
  assert_int_equal(mc_peers_hops(peer), -1);
}

/****************************************************************************
 * Name: test_peers_route_long
 *
 * Description:
 *   The longest ways of each size of a hop: 63 of 1 byte, 32 of 2, 21 of 3.
 *   One hop more, or hops of 4 bytes, are refused, and the way before
 *   stays.
 *
 ****************************************************************************/

static void test_peers_route_long(void **state)
{
  static const uint8_t good[] =
  {
    63, 0x40 | 32, 0x80 | 21
  };

  static const uint8_t wrong[] =
  {
    0x40 | 33, 0x40 | 63, 0x80 | 22, 0x80 | 63, 0xc0, 0xc1, 0xff
  };

  FAR struct mc_peer_s *peer;
  uint8_t path[MC_PEERS_PATH];
  uint8_t kept[MC_PEERS_PATH];
  size_t i;
  size_t j;

  peer = mc_peers_use(&g_peers, node(0x10, 1));
  assert_non_null(peer);

  for (i = 0; i < sizeof(good); i++)
    {
      for (j = 0; j < sizeof(path); j++)
        {
          path[j] = (uint8_t)(j + 64 * i);
        }

      assert_int_equal(mc_peers_route(peer, good[i], path), 0);
      assert_int_equal(mc_peers_hops(peer), good[i] & 0x3f);
      assert_memory_equal(peer->path, path,
                          (good[i] & 0x3f) * ((good[i] >> 6) + 1));
    }

  memcpy(kept, peer->path, sizeof(kept));
  for (i = 0; i < sizeof(wrong); i++)
    {
      memset(path, 0xee, sizeof(path));
      assert_int_equal(mc_peers_route(peer, wrong[i], path), -EINVAL);
      assert_true(peer->routed);
      assert_int_equal(peer->path_len, 0x80 | 21);
      assert_memory_equal(peer->path, kept, sizeof(kept));
    }

  mc_peers_unroute(peer);
  assert_int_equal(mc_peers_route(peer, 0xc0, path), -EINVAL);
  assert_false(peer->routed);
}

/****************************************************************************
 * Name: test_peers_announced
 *
 * Description:
 *   An advert's time has to be later than the last one's.
 *
 ****************************************************************************/

static void test_peers_announced(void **state)
{
  FAR struct mc_peer_s *peer;

  peer = mc_peers_use(&g_peers, node(0x10, 1));
  assert_non_null(peer);
  assert_true(mc_peers_announced(peer, 1000));
  assert_false(mc_peers_announced(peer, 1000));
  assert_false(mc_peers_announced(peer, 999));
  assert_true(peer->announced == 1000);
  assert_true(mc_peers_announced(peer, 1001));
  assert_true(peer->announced == 1001);

  /* The latest time a packet can carry: 32 bits of it */

  assert_true(mc_peers_announced(peer, 0xffffffffll));
  assert_true(peer->announced == 0xffffffffll);
}

/****************************************************************************
 * Name: test_peers_full
 *
 * Description:
 *   A full table: the one used longest ago makes room, its secret wiped,
 *   and the new one has nothing of it; one the layer keeps never does; with
 *   all of them kept there is no room, for a new one alone.
 *
 ****************************************************************************/

static void test_peers_full(void **state)
{
  FAR struct mc_peer_s *peer;
  uint8_t n;

  fill();
  assert_non_null(mc_peers_use(&g_peers, node(0x10, 1)));
  assert_non_null(mc_peers_name(&g_peers, node(0x10, 2), 0, true));

  /* 1 was used again, and 2 is kept: 3 goes */

  peer = mc_peers_use(&g_peers, node(0x20, 9));
  assert_non_null(peer);
  assert_int_equal(peer->shared, MC_PEERS_SECRET_NONE);
  assert_false(peer->routed);
  assert_true(wiped(3));
  assert_null(mc_peers_find(&g_peers, node(0x10, 3)));
  assert_non_null(mc_peers_find(&g_peers, node(0x10, 1)));
  assert_non_null(mc_peers_find(&g_peers, node(0x10, 2)));
  assert_false(wiped(2));

  /* Looking for one is no use of it: 4 goes next */

  assert_non_null(mc_peers_find(&g_peers, node(0x10, 4)));
  assert_non_null(mc_peers_use(&g_peers, node(0x20, 10)));
  assert_null(mc_peers_find(&g_peers, node(0x10, 4)));

  /* All kept: 1, 2, 5 to 8, 9 and 10 */

  for (n = 1; n <= NODES; n++)
    {
      if (n != 3 && n != 4)
        {
          assert_non_null(mc_peers_name(&g_peers, node(0x10, n), 0, true));
        }
    }

  assert_non_null(mc_peers_name(&g_peers, node(0x20, 9), 0, true));
  assert_non_null(mc_peers_name(&g_peers, node(0x20, 10), 0, true));
  assert_null(mc_peers_use(&g_peers, node(0x30, 11)));
  assert_null(mc_peers_name(&g_peers, node(0x30, 11), 0, true));
  assert_non_null(mc_peers_use(&g_peers, node(0x10, 5)));

  /* One of them is no contact's any more */

  assert_non_null(mc_peers_name(&g_peers, node(0x10, 5), 0, false));
  assert_non_null(mc_peers_use(&g_peers, node(0x30, 11)));
  assert_null(mc_peers_find(&g_peers, node(0x10, 5)));
}

/****************************************************************************
 * Name: test_peers_named
 *
 * Description:
 *   The layer's nodes read again: those not in its list go, with their
 *   secrets; those in it keep their secrets, their ways and the later time
 *   of an advert; one used meanwhile stays, though no page had it.
 *
 ****************************************************************************/

static void test_peers_named(void **state)
{
  FAR struct mc_peer_s *peer;

  fill();
  peer = mc_peers_find(&g_peers, node(0x10, 1));
  assert_non_null(peer);
  assert_true(mc_peers_announced(peer, 5000));

  mc_peers_mark(&g_peers);
  assert_ptr_equal(mc_peers_name(&g_peers, node(0x10, 1), 4000, true),
                   peer);
  assert_non_null(mc_peers_name(&g_peers, node(0x10, 2), 6000, false));
  assert_non_null(mc_peers_use(&g_peers, node(0x10, 5)));
  assert_int_equal(mc_peers_sweep(&g_peers), 5);

  assert_int_equal(peer->shared, MC_PEERS_SECRET_MADE);
  assert_int_equal(mc_peers_hops(peer), 0);
  assert_true(peer->kept);
  assert_true(peer->announced == 5000);

  peer = mc_peers_find(&g_peers, node(0x10, 2));
  assert_non_null(peer);
  assert_false(peer->kept);
  assert_true(peer->announced == 6000);
  assert_non_null(mc_peers_find(&g_peers, node(0x10, 5)));

  assert_null(mc_peers_find(&g_peers, node(0x10, 3)));
  assert_null(mc_peers_find(&g_peers, node(0x10, 8)));
  assert_null(mc_peers_next(&g_peers, 0x10,
                            mc_peers_find(&g_peers, node(0x10, 5))));
  assert_true(wiped(3));
  assert_true(wiped(8));

  /* Without a mark nothing goes */

  assert_int_equal(mc_peers_sweep(&g_peers), 0);
  assert_non_null(mc_peers_find(&g_peers, node(0x10, 1)));

  /* Changed again in the middle: only the last list counts */

  mc_peers_mark(&g_peers);
  mc_peers_name(&g_peers, node(0x10, 1), 0, true);
  mc_peers_name(&g_peers, node(0x10, 7), 0, true);
  mc_peers_mark(&g_peers);
  mc_peers_name(&g_peers, node(0x10, 2), 0, true);
  assert_int_equal(mc_peers_sweep(&g_peers), 3);
  assert_non_null(mc_peers_find(&g_peers, node(0x10, 2)));
}

/****************************************************************************
 * Name: test_peers_named_full
 *
 * Description:
 *   A full table read again, one of its nodes gone and another come: every
 *   node of the list is there afterwards, wherever the new one stood in it,
 *   whether the layer keeps them or not.
 *
 ****************************************************************************/

static void test_peers_named_full(void **state)
{
  uint8_t gone;
  uint8_t at;
  uint8_t n;
  int kept;

  for (kept = 0; kept < 2; kept++)
    {
      for (gone = 1; gone <= NODES; gone++)
        {
          for (at = 1; at <= NODES; at++)
            {
              mc_peers_clear(&g_peers);
              fill();
              mc_peers_mark(&g_peers);
              for (n = 1; n <= NODES; n++)
                {
                  assert_non_null(mc_peers_name(&g_peers, node(0x10, n), 0,
                                                kept));
                }

              assert_int_equal(mc_peers_sweep(&g_peers), 0);

              /* The list again: 99 in the place of the one that is gone,
               * given as the at-th
               */

              mc_peers_mark(&g_peers);
              for (n = 1; n <= NODES; n++)
                {
                  if (n == at)
                    {
                      assert_non_null(mc_peers_name(&g_peers,
                                                    node(0x20, 99), 0,
                                                    kept));
                    }

                  if (n != gone)
                    {
                      assert_non_null(mc_peers_name(&g_peers,
                                                    node(0x10, n), 0,
                                                    kept));
                    }
                }

              mc_peers_sweep(&g_peers);
              for (n = 1; n <= NODES; n++)
                {
                  assert_int_equal(mc_peers_find(&g_peers,
                                                 node(0x10, n)) != NULL,
                                   n != gone);
                }

              assert_non_null(mc_peers_find(&g_peers, node(0x20, 99)));
            }
        }
    }
}

/****************************************************************************
 * Name: test_peers_mark_room
 *
 * Description:
 *   A table full of nodes that the layer keeps has room for one the owner
 *   writes with once a new reading has begun, and none in the places of
 *   those named already.
 *
 ****************************************************************************/

static void test_peers_mark_room(void **state)
{
  FAR struct mc_peer_s *peer;
  uint8_t n;

  for (n = 1; n <= NODES; n++)
    {
      assert_non_null(mc_peers_name(&g_peers, node(0x10, n), 0, true));
    }

  assert_null(mc_peers_keep(&g_peers, node(0x20, 9)));
  mc_peers_mark(&g_peers);
  assert_non_null(mc_peers_name(&g_peers, node(0x10, 1), 0, true));
  peer = mc_peers_keep(&g_peers, node(0x20, 9));
  assert_non_null(peer);
  assert_true(peer->kept);
  assert_non_null(mc_peers_find(&g_peers, node(0x10, 1)));
  assert_null(mc_peers_find(&g_peers, node(0x10, 2)));

  for (n = 3; n <= NODES; n++)
    {
      assert_non_null(mc_peers_name(&g_peers, node(0x10, n), 0, true));
    }

  assert_null(mc_peers_keep(&g_peers, node(0x20, 10)));
  assert_int_equal(mc_peers_sweep(&g_peers), 0);

  /* It was used, the others only named: it is the last to make room */

  mc_peers_mark(&g_peers);
  for (n = 10; n < 9 + NODES; n++)
    {
      assert_ptr_equal(mc_peers_find(&g_peers, node(0x20, 9)), peer);
      assert_non_null(mc_peers_keep(&g_peers, node(0x20, n)));
    }

  assert_ptr_equal(mc_peers_find(&g_peers, node(0x20, 9)), peer);
  assert_non_null(mc_peers_keep(&g_peers, node(0x20, n)));
  assert_null(mc_peers_find(&g_peers, node(0x20, 9)));
}

/****************************************************************************
 * Name: test_peers_keep
 *
 * Description:
 *   A node the owner writes with stays, with its secret and its way,
 *   however many strangers are heard, before any page of the layer's names
 *   it; and until one says that it is kept no more.
 *
 ****************************************************************************/

static void test_peers_keep(void **state)
{
  FAR struct mc_peer_s *peer;
  uint8_t n;

  peer = mc_peers_keep(&g_peers, node(0x10, 1));
  assert_non_null(peer);
  assert_true(peer->kept);
  mc_peers_secret(&g_peers, peer->id, secret(1));
  assert_int_equal(mc_peers_route(peer, 0, NULL), 0);

  /* Known before, as one heard */

  assert_non_null(mc_peers_use(&g_peers, node(0x10, 2)));
  assert_ptr_equal(mc_peers_keep(&g_peers, node(0x10, 2)),
                   mc_peers_find(&g_peers, node(0x10, 2)));

  for (n = 0; n < 5 * NODES; n++)
    {
      assert_non_null(mc_peers_use(&g_peers, node(0x20, n)));
    }

  assert_ptr_equal(mc_peers_find(&g_peers, node(0x10, 1)), peer);
  assert_int_equal(peer->shared, MC_PEERS_SECRET_MADE);
  assert_int_equal(mc_peers_hops(peer), 0);
  assert_non_null(mc_peers_find(&g_peers, node(0x10, 2)));
  assert_int_equal(mc_peers_sweep(&g_peers), 0);

  /* In the middle of a reading: no page has it, and it stays */

  mc_peers_mark(&g_peers);
  assert_non_null(mc_peers_name(&g_peers, node(0x10, 1), 0, false));
  assert_non_null(mc_peers_keep(&g_peers, node(0x10, 3)));
  assert_int_equal(mc_peers_sweep(&g_peers), NODES - 2);
  assert_non_null(mc_peers_find(&g_peers, node(0x10, 3)));

  /* 1 is a contact's no more: it goes as any other */

  for (n = 0; n < NODES; n++)
    {
      assert_non_null(mc_peers_use(&g_peers, node(0x20, n)));
    }

  assert_null(mc_peers_find(&g_peers, node(0x10, 1)));
  assert_non_null(mc_peers_find(&g_peers, node(0x10, 3)));
}

/****************************************************************************
 * Name: test_peers_named_stops
 *
 * Description:
 *   A reading that stops after its first node: strangers get no place of a
 *   node that is kept, only of the others, those not named first.  The
 *   reading begun again finds all as it was.
 *
 ****************************************************************************/

static void test_peers_named_stops(void **state)
{
  uint8_t n;

  fill();
  for (n = 1; n <= NODES; n++)
    {
      assert_non_null(mc_peers_name(&g_peers, node(0x10, n), 0, n > 2));
    }

  mc_peers_mark(&g_peers);
  assert_non_null(mc_peers_name(&g_peers, node(0x10, 1), 0, false));
  assert_non_null(mc_peers_use(&g_peers, node(0x20, 1)));
  assert_null(mc_peers_find(&g_peers, node(0x10, 2)));
  assert_non_null(mc_peers_find(&g_peers, node(0x10, 1)));
  for (n = 2; n < 5 * NODES; n++)
    {
      assert_non_null(mc_peers_use(&g_peers, node(0x20, n)));
    }

  mc_peers_mark(&g_peers);
  for (n = 3; n <= NODES; n++)
    {
      assert_non_null(mc_peers_find(&g_peers, node(0x10, n)));
      assert_false(wiped(n));
      assert_int_equal(mc_peers_hops(mc_peers_find(&g_peers,
                                                   node(0x10, n))), 0);
      assert_non_null(mc_peers_name(&g_peers, node(0x10, n), 0, true));
    }

  /* The two strangers left */

  assert_int_equal(mc_peers_sweep(&g_peers), 2);

  /* All kept: none at all */

  assert_non_null(mc_peers_name(&g_peers, node(0x10, 1), 0, true));
  assert_non_null(mc_peers_name(&g_peers, node(0x10, 2), 0, true));
  mc_peers_mark(&g_peers);
  assert_non_null(mc_peers_name(&g_peers, node(0x10, 1), 0, true));
  assert_null(mc_peers_use(&g_peers, node(0x20, 1)));
  for (n = 1; n <= NODES; n++)
    {
      assert_non_null(mc_peers_find(&g_peers, node(0x10, n)));
    }
}

/****************************************************************************
 * Name: test_peers_uses
 *
 * Description:
 *   However many uses there were, a node is there after one.
 *
 ****************************************************************************/

static void test_peers_uses(void **state)
{
  uint8_t n;

  g_peers.clock = UINT32_MAX - 2;
  for (n = 1; n <= 5; n++)
    {
      assert_non_null(mc_peers_use(&g_peers, node(0x10, n)));
      assert_non_null(mc_peers_find(&g_peers, node(0x10, n)));
    }

  for (n = 1; n <= 5; n++)
    {
      assert_non_null(mc_peers_find(&g_peers, node(0x10, n)));
    }
}

/****************************************************************************
 * Name: test_peers_named_first
 *
 * Description:
 *   Being named is no use of a node: of those the layer does not keep, one
 *   that was only named makes room before one that was heard.
 *
 ****************************************************************************/

static void test_peers_named_first(void **state)
{
  uint8_t n;

  for (n = 1; n < NODES; n++)
    {
      assert_non_null(mc_peers_use(&g_peers, node(0x10, n)));
    }

  assert_non_null(mc_peers_name(&g_peers, node(0x10, NODES), 0, false));
  assert_non_null(mc_peers_use(&g_peers, node(0x20, 9)));
  assert_null(mc_peers_find(&g_peers, node(0x10, NODES)));
  assert_non_null(mc_peers_find(&g_peers, node(0x10, 1)));
}

/****************************************************************************
 * Name: test_peers_renew
 *
 * Description:
 *   Another identity: the nodes stay, with neither their secrets nor their
 *   ways.  An id that is no public key is none for the new one either.
 *
 ****************************************************************************/

static void test_peers_renew(void **state)
{
  FAR struct mc_peer_s *peer;
  uint8_t n;

  fill();
  peer = mc_peers_name(&g_peers, node(0x10, 1), 7000, true);
  assert_non_null(peer);
  mc_peers_secret(&g_peers, node(0x10, 2), NULL);

  mc_peers_renew(&g_peers);
  for (n = 1; n <= NODES; n++)
    {
      assert_true(wiped(n));
      assert_non_null(mc_peers_find(&g_peers, node(0x10, n)));
    }

  assert_int_equal(peer->shared, MC_PEERS_SECRET_NONE);
  assert_int_equal(mc_peers_hops(peer), -1);
  assert_true(peer->kept);
  assert_true(peer->announced == 7000);
  assert_int_equal(mc_peers_find(&g_peers, node(0x10, 2))->shared,
                   MC_PEERS_SECRET_NEVER);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup_teardown(test_peers_find, setup, teardown),
    cmocka_unit_test_setup_teardown(test_peers_first_byte, setup, teardown),
    cmocka_unit_test_setup_teardown(test_peers_secret, setup, teardown),
    cmocka_unit_test_setup_teardown(test_peers_route, setup, teardown),
    cmocka_unit_test_setup_teardown(test_peers_route_long, setup, teardown),
    cmocka_unit_test_setup_teardown(test_peers_announced, setup, teardown),
    cmocka_unit_test_setup_teardown(test_peers_full, setup, teardown),
    cmocka_unit_test_setup_teardown(test_peers_named, setup, teardown),
    cmocka_unit_test_setup_teardown(test_peers_named_full, setup, teardown),
    cmocka_unit_test_setup_teardown(test_peers_mark_room, setup, teardown),
    cmocka_unit_test_setup_teardown(test_peers_keep, setup, teardown),
    cmocka_unit_test_setup_teardown(test_peers_named_stops, setup, teardown),
    cmocka_unit_test_setup_teardown(test_peers_uses, setup, teardown),
    cmocka_unit_test_setup_teardown(test_peers_named_first, setup, teardown),
    cmocka_unit_test_setup_teardown(test_peers_renew, setup, teardown),
  };

  return cmocka_run_group_tests(tests, NULL, NULL);
}

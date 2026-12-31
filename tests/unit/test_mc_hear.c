/****************************************************************************
 * pnut-os/tests/unit/test_mc_hear.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What the MeshCore provider hears, and what goes back for it (RFC 0039), on
 * the bench of mc_bench.h: receipts and ways, tries and copies, what there
 * is no room for.  Every packet of the vectors is in test_mc_traffic.c.  The
 * texts and names here are made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdlib.h>
#include <string.h>

#include "mc_bench.h"
#include "mc_crypt.h"
#include "mc_text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define T0          1800003000u   /* A sender's time, as good as any */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: test_hear_wrong_key
 *
 * Description:
 *   The check in a packet is of two bytes, so one now and then opens with
 *   the key of another channel, or node, of the same first byte.  Its inside
 *   makes no sense then, and the text is still that of the one after it.
 *
 ****************************************************************************/

static void test_hear_wrong_key(void **state)
{
  FAR struct mcb_s *b = *state;
  uint8_t plain[MC_PACKET_PLAIN];
  uint8_t secret[MC_CRYPT_SECRET];
  struct mc_packet_sealed_s s;
  struct mc_packet_s frame;
  struct mcb_packet_s p;
  struct mc_text_s text;
  uint32_t time;
  int len;

  mcb_begin(b);
  assert_int_equal(g_channels[0].hash, g_channels[1].hash);
  for (time = T0; ; time++)
    {
      mcb_line(&p, 1, time, "Ann", "In the second");
      assert_int_equal(mc_packet_read(p.data, p.len, &frame), 0);
      assert_int_equal(mc_packet_sealed_read(&frame, &s), 0);
      len = mc_crypt_open(g_channels[0].secret, s.sealed, s.len, plain,
                          sizeof(plain));
      if (len > 0 && mc_text_channel_read(plain, len, &text) < 0)
        {
          break;
        }
    }

  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, 1);
  assert_string_equal(b->received[0].peer, g_channels[1].told.id);
  assert_string_equal(b->received[0].text, "In the second");

  /* a is before c among the nodes, and has its secret made already */

  mcb_dm(&p, A, T0, 0, "From a");
  mcb_hear(b, &p);
  SENT(b, &p);
  assert_int_equal(g_people[A].pub[0], g_people[C].pub[0]);
  assert_int_equal(mc_crypt_shared(g_people[A].secret, g_people[B].pub,
                                   secret), 0);
  for (time = T0; ; time++)
    {
      mcb_dm(&p, C, time, 0, "From c");
      assert_int_equal(mc_packet_read(p.data, p.len, &frame), 0);
      assert_int_equal(mc_packet_sealed_read(&frame, &s), 0);
      len = mc_crypt_open(secret, s.sealed, s.len, plain, sizeof(plain));
      if (len > 0 && mc_text_node_read(plain, len, &text) < 0)
        {
          break;
        }
    }

  mcb_hear(b, &p);
  UNTIL(b, b->nreceived == 3);
  assert_string_equal(b->received[2].peer, g_people[C].id);
  assert_string_equal(b->received[2].text, "From c");
}

/****************************************************************************
 * Name: test_hear_tries
 *
 * Description:
 *   A sender's tries of one text have one key.  Its receipt goes once the
 *   layer has it on flash, one for each packet: the newest's, when the flash
 *   was slow, and also when the layer has not answered for that one yet.
 *   The same packet again gets none, not even once 160 others have passed,
 *   until ten minutes have.
 *
 ****************************************************************************/

/* The receipt of a try of a's, in a returned path to everyone */

static void answers_try(FAR struct mcb_s *b, uint32_t time, int attempt,
                        FAR const char *text)
{
  struct mc_packet_returned_s returned;
  uint8_t plain[MC_PACKET_PLAIN];
  uint8_t receipt[MC_CRYPT_RECEIPT];
  struct mcb_packet_s out;
  int len;

  len = mc_text_node_write(time, attempt, text, plain, sizeof(plain));
  assert_int_equal(mc_crypt_receipt(plain, len, g_people[A].pub, receipt),
                   0);
  SENT(b, &out);
  assert_int_equal(out.frame.type, MC_PACKET_RETURNED);
  assert_true(mcb_opened(&out, A, plain) > 0);
  assert_int_equal(mc_packet_returned_read(plain, sizeof(plain), &returned),
                   0);
  assert_int_equal(returned.extra, MC_PACKET_EXTRA_RECEIPT);
  assert_memory_equal(returned.bytes, receipt, sizeof(receipt));
  assert_int_equal(returned.bytes[MC_PACKET_RECEIPT], attempt);
}

static void test_hear_tries(void **state)
{
  FAR struct mcb_s *b = *state;
  struct mcb_packet_s tries[3];
  struct mcb_packet_s out;
  struct mcb_packet_s p;
  int i;

  b->stores = false;
  mcb_begin(b);
  for (i = 0; i < 3; i++)
    {
      mcb_dm(&tries[i], A, T0, i, "Are you there?");
    }

  mcb_hear(b, &tries[0]);
  mcb_hear(b, &tries[1]);
  assert_int_equal(b->nreceived, 2);
  assert_string_equal(b->received[0].key, b->received[1].key);
  assert_string_equal(b->received[0].text, "Are you there?");
  assert_true(mcb_quiet(b, 30000));
  mcb_stored(b, b->received[0].key, true);
  answers_try(b, T0, 1, "Are you there?");

  /* Told once more of the same, which the layer may be of each try */

  mcb_stored(b, b->received[0].key, true);
  assert_true(mcb_quiet(b, 5000));

  mcb_hear(b, &tries[2]);
  assert_int_equal(b->nreceived, 3);
  mcb_stored(b, b->received[0].key, true);
  SENT(b, &out);
  mcb_hear(b, &tries[2]);
  mcb_hear(b, &tries[1]);
  assert_int_equal(b->nreceived, 3);

  mcb_others(b, 1000, 160);
  mcb_hear(b, &tries[2]);
  assert_int_equal(b->nreceived, 3);
  assert_true(mcb_quiet(b, 600000));
  mcb_hear(b, &tries[2]);
  assert_int_equal(b->nreceived, 3);      /* Heard just before as well */
  mcb_others(b, 2000, 160);

  mcb_hear(b, &tries[2]);
  assert_int_equal(b->nreceived, 4);
  mcb_stored(b, b->received[3].key, true);
  SENT(b, &out);

  /* The layer slow to answer for the second try of another */

  mcb_dm(&p, A, T0 + 1, 0, "And now?");
  mcb_hear(b, &p);
  b->received_how = MCB_SILENT;
  mcb_dm(&p, A, T0 + 1, 1, "And now?");
  mcb_air(b, &p);
  UNTIL(b, b->nreceived == 6);
  mcb_stored(b, b->received[5].key, true);
  answers_try(b, T0 + 1, 1, "And now?");
}

/****************************************************************************
 * Name: test_hear_many_tries
 *
 * Description:
 *   Somebody who tries again and again, while Messages is slow, takes one
 *   place: the text of another that waits as long still gets its receipt.
 *
 ****************************************************************************/

static void test_hear_many_tries(void **state)
{
  FAR struct mcb_s *b = *state;
  struct mcb_packet_s p;
  int i;

  b->stores = false;
  mcb_begin(b);
  mcb_dm(&p, A, T0, 0, "Once");
  mcb_hear(b, &p);
  for (i = 0; i < MC_HEAR_TEXTS; i++)
    {
      mcb_dm(&p, C, T0, i, "Again and again");
      mcb_hear(b, &p);
      UNTIL(b, b->nreceived == 2 + i);
    }

  mcb_stored(b, b->received[0].key, true);
  answers_try(b, T0, 0, "Once");
}

/****************************************************************************
 * Name: test_hear_no_room
 *
 * Description:
 *   What there was no room for is not remembered: a text the layer had no
 *   room for, or could not keep; one more than it may have unanswered; a
 *   node past those; and what finds no room at the worker.  Another
 *   repeater's copy of the packet is taken.
 *
 ****************************************************************************/

static void test_hear_no_room(void **state)
{
  static const uint8_t path[] =
  {
    0x21
  };

  FAR struct mcb_s *b = *state;
  struct mcb_packet_s p;
  struct mcb_packet_s q;
  struct mcb_packet_s many[6];
  int before;
  int i;

  b->stores = false;
  b->nnodes = 3;
  mcb_begin(b);

  /* FULL, then another copy */

  mcb_dm(&p, A, T0, 0, "Full");
  q = p;
  mcb_way(&q, MC_PACKET_FLOOD, mc_packet_pathlen(1, 1), path);
  b->received_how = MCB_FULL;
  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, 1);
  b->received_how = MCB_TAKES;
  mcb_hear(b, &q);
  assert_int_equal(b->nreceived, 2);
  assert_int_equal(b->received[1].hops, 1);

  /* Not kept, then another copy; and that one is stored */

  mcb_stored(b, b->received[1].key, false);
  assert_true(mcb_quiet(b, 3000));
  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, 3);
  mcb_stored(b, b->received[1].key, true);
  SENT(b, &q);
  mcb_line(&p, 0, T0, "Ann", "Not kept");
  mcb_hear(b, &p);
  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, 4);
  mcb_stored(b, b->received[3].key, false);
  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, 5);
  mcb_stored(b, b->received[4].key, true);
  assert_true(mcb_quiet(b, 3000));

  /* Two unanswered, and a third */

  b->received_how = MCB_SILENT;
  for (i = 0; i < 3; i++)
    {
      mcb_line(&many[i], 0, T0 + 1 + i, "Ann", "One of three");
      before = b->nheard;
      mcb_air(b, &many[i]);
      UNTIL(b, b->nheard > before);
      mcb_pass(b, 10);
    }

  assert_int_equal(b->nreceived, 7);
  b->received_how = MCB_TAKES;
  UNTIL(b, mcb_idle(b));
  for (i = 2; i >= 0; i--)
    {
      mcb_hear(b, &many[i]);
      assert_int_equal(b->nreceived, 10 - i);
    }

  /* The worker does something else.  Of five adverts one has no room, and of
   * five texts from three nodes that nothing was heard of yet
   */

  mcb_hold(b);
  for (i = 0; i < 5; i++)
    {
      mcb_advert(&many[i], D, T0 + i, "Dora");
      mcb_give(b, many[i].data, many[i].len);
    }

  mcb_let_go(b);
  UNTIL(b, mcb_idle(b));
  assert_true(b->ntold >= 1 && b->ntold <= 4);
  assert_int_equal(b->told[b->ntold - 1].announced, T0 + 3);
  before = b->ntold;
  mcb_give(b, many[3].data, many[3].len);
  UNTIL(b, mcb_idle(b));
  assert_int_equal(b->ntold, before);
  mcb_give(b, many[4].data, many[4].len);
  UNTIL(b, mcb_idle(b) && b->ntold == before + 1);
  assert_int_equal(b->told[before].announced, T0 + 4);

  before = b->nreceived;
  mcb_hold(b);
  for (i = 0; i < 5; i++)
    {
      mcb_dm(&many[i], i % 2 == 0 ? C : D, T0 + i, 0, "At once");
      mcb_give(b, many[i].data, many[i].len);
    }

  mcb_let_go(b);
  UNTIL(b, b->nreceived >= before + 4 || mcb_idle(b));
  mcb_pass(b, 50);
  before = b->nreceived;
  mcb_give(b, many[4].data, many[4].len);
  UNTIL(b, b->nreceived == before + 1);
}

/****************************************************************************
 * Name: test_hear_first_things_first
 *
 * Description:
 *   Four adverts and a DM at once, all of which need the worker: the DM is
 *   first.
 *
 ****************************************************************************/

static void test_hear_first_things_first(void **state)
{
  FAR struct mcb_s *b = *state;
  struct mcb_packet_s p;
  int i;

  mcb_begin(b);
  mcb_hold(b);
  for (i = 0; i < 4; i++)
    {
      mcb_advert(&p, D, T0 + i, "Dora");
      mcb_give(b, p.data, p.len);
    }

  mcb_dm(&p, A, T0, 0, "This one first");
  mcb_give(b, p.data, p.len);
  assert_string_equal(b->order, "");
  mcb_let_go(b);
  UNTIL(b, mcb_idle(b) && b->ntold > 0);
  assert_int_equal(strncmp(b->order, "text node ", 10), 0);
}

/****************************************************************************
 * Name: test_hear_ways
 *
 * Description:
 *   A receipt goes along the way to its node, alone, once there is one.  A
 *   receipt that comes by everyone though we have a way to its node says
 *   that it has none to us: ours goes to it 3 s later.  Not one that comes
 *   along its way, nor from a node we have no way to.
 *
 ****************************************************************************/

static void test_hear_ways(void **state)
{
  static const uint8_t path[] =
  {
    0x2f, 0x21, 0x44
  };

  FAR struct mcb_s *b = *state;
  struct mc_packet_returned_s returned;
  uint8_t plain[MC_PACKET_PLAIN];
  uint8_t receipt[MC_CRYPT_RECEIPT];
  struct mcb_packet_s p;
  struct mcb_packet_s out;
  int i;

  mcb_begin(b);
  for (i = 0; i < 3; i++)
    {
      if (i == 1)
        {
          mcb_learns(b, A, mc_packet_pathlen(3, 1), path);
        }

      mcb_text(b, 10 + i, g_people[A].id, "Which way?");
      SENT(b, &out);
      assert_int_equal(out.frame.way, i == 0 ? MC_PACKET_FLOOD :
                                               MC_PACKET_DIRECT);
      UNTIL(b, mcb_idle(b));
      mcb_receipt_of(&out, A, receipt);
      mcb_receipt(&p, receipt);
      mcb_way(&p, i == 2 ? MC_PACKET_DIRECT : MC_PACKET_FLOOD,
              i == 2 ? 0 : mc_packet_pathlen(2, 1), path);
      mcb_hear(b, &p);
      UNTIL(b, mcb_reported(b, 2 * i + 2, 10 + i, RESULT(DELIVERED), 0));
      assert_int_equal(b->reports[2 * i + 1].how,
                       PNUT_MESH_PROVIDER_TEXTS_RECEIPT_ACKNOWLEDGED);
      if (i != 1)
        {
          assert_true(mcb_quiet(b, 20000));
          continue;
        }

      assert_true(mcb_quiet(b, 2500));
      mcb_skip(b, 600);
      SENT(b, &out);
      assert_true(out.at >= p.ended + 3000);
      assert_int_equal(out.frame.type, MC_PACKET_RETURNED);
      assert_int_equal(out.frame.way, MC_PACKET_DIRECT);
      assert_int_equal(out.frame.pathlen, mc_packet_pathlen(3, 1));
      assert_memory_equal(out.frame.path, path, 3);
      assert_true(mcb_opened(&out, A, plain) > 0);
      assert_int_equal(mc_packet_returned_read(plain, sizeof(plain),
                                               &returned), 0);
      assert_int_equal(returned.pathlen, mc_packet_pathlen(2, 1));
      assert_memory_equal(returned.path, path, 2);
      assert_int_equal(returned.extra, MC_PACKET_EXTRA_NONE);
      UNTIL(b, mcb_idle(b));
    }

  /* A text of a's that comes along its way: its receipt, along ours */

  mcb_dm(&p, A, T0, 0, "Along the way");
  mcb_way(&p, MC_PACKET_DIRECT, 0, NULL);
  mcb_hear(b, &p);
  assert_false(b->received[0].has_hops);
  SENT(b, &out);
  assert_int_equal(out.frame.type, MC_PACKET_ACK);
  assert_int_equal(out.frame.way, MC_PACKET_DIRECT);
  assert_int_equal(out.frame.pathlen, mc_packet_pathlen(3, 1));
  assert_int_equal(out.frame.len, 6);
  assert_memory_equal(out.frame.path, path, 3);
}

/****************************************************************************
 * Name: test_hear_returned_again
 *
 * Description:
 *   A returned path that came by everyone is answered once in ten minutes,
 *   as a text is.  The same again, once 160 other packets have passed, gets
 *   nothing, and does not put its way in the place of a newer one.
 *
 ****************************************************************************/

static void test_hear_returned_again(void **state)
{
  static const uint8_t path[] =
  {
    0x21, 0x44
  };

  FAR struct mcb_s *b = *state;
  struct mcb_packet_s out;
  struct mcb_packet_s p;
  int pathlen;
  int told;

  mcb_begin(b);
  mcb_returned(&p, A, mc_packet_pathlen(1, 1), path, NULL);
  mcb_hear(b, &p);
  SENT(b, &out);
  assert_int_equal(out.frame.type, MC_PACKET_RETURNED);
  assert_int_equal(out.frame.pathlen, mc_packet_pathlen(1, 1));
  mcb_learns(b, A, mc_packet_pathlen(2, 1), path);

  told = b->ntold;
  mcb_others(b, 1000, 160);
  mcb_hear(b, &p);
  assert_true(mcb_quiet(b, 5000));
  assert_int_equal(b->ntold, told);
  mcb_path(b, A, &pathlen);
  assert_int_equal(pathlen, mc_packet_pathlen(2, 1));

  assert_true(mcb_quiet(b, 600000));
  mcb_others(b, 2000, 160);
  mcb_hear(b, &p);
  SENT(b, &out);
  assert_int_equal(out.frame.type, MC_PACKET_RETURNED);
  assert_int_equal(out.frame.pathlen, mc_packet_pathlen(1, 1));
}

/****************************************************************************
 * Name: test_hear_strangers
 *
 * Description:
 *   With the table full, a stranger's advert takes the place of the node
 *   that was silent for longest: not of one whose text just came, though it
 *   was not kept.
 *
 ****************************************************************************/

static void test_hear_strangers(void **state)
{
  FAR struct mcb_s *b = *state;
  struct mcb_packet_s p;

  b->nodes  = 3;
  b->stores = false;
  mcb_begin(b);
  mcb_advert(&p, D, T0, "Dora");
  mcb_hear(b, &p);
  mcb_dm(&p, A, T0, 0, "I am here");
  mcb_hear(b, &p);
  UNTIL(b, b->nreceived == 1);
  mcb_advert(&p, E, T0, "Eve");
  mcb_hear(b, &p);
  UNTIL(b, b->ntold == 2);
  assert_non_null(mc_peers_find(&b->mc.peers, g_people[E].pub));
  assert_non_null(mc_peers_find(&b->mc.peers, g_people[A].pub));
  assert_null(mc_peers_find(&b->mc.peers, g_people[C].pub));
}

/****************************************************************************
 * Name: test_hear_node_unanswered
 *
 * Description:
 *   The layer leaves the first two nodes that it is told of unanswered, and
 *   a third is not told: another copy of its advert is, but not of theirs.
 *
 ****************************************************************************/

static void test_hear_node_unanswered(void **state)
{
  FAR struct mcb_s *b = *state;
  struct mcb_packet_s p[3];
  int i;

  b->heard_how = MCB_SILENT;
  mcb_begin(b);
  for (i = 0; i < 3; i++)
    {
      mcb_advert(&p[i], E + i, T0, "Quiet");
      mcb_give(b, p[i].data, p[i].len);
    }

  UNTIL(b, b->ntold == 2 && !b->mc.work.used && b->mc.works[1].count == 0);
  mcb_pass(b, 20);
  assert_int_equal(b->ntold, 2);
  b->heard_how = MCB_TAKES;
  UNTIL(b, mcb_idle(b));
  for (i = 0; i < 3; i++)
    {
      mcb_hear(b, &p[i]);
      assert_int_equal(b->ntold, i < 2 ? 2 : 3);
    }

  assert_string_equal(b->told[2].id, g_people[E + 2].id);
}

/****************************************************************************
 * Name: test_hear_old_advert
 *
 * Description:
 *   Of two adverts of a node that come at once the later counts, also when
 *   the older's signature is looked at after it.  An older one of a node
 *   that is known does not come to the worker.
 *
 ****************************************************************************/

static void test_hear_old_advert(void **state)
{
  FAR struct mcb_s *b = *state;
  struct mcb_packet_s p;
  int i;

  mcb_begin(b);
  mcb_hold(b);
  for (i = 0; i < 2; i++)
    {
      mcb_advert(&p, D, T0 + 5 - i, "Dora");
      mcb_give(b, p.data, p.len);
      assert_int_equal(b->mc.works[1].count, i + 1);
    }

  mcb_let_go(b);
  UNTIL(b, mcb_idle(b));
  assert_int_equal(b->ntold, 1);
  assert_int_equal(b->told[0].announced, T0 + 5);

  mcb_hold(b);
  for (i = 0; i < 2; i++)
    {
      mcb_advert(&p, D, T0 + 5 + i, i == 0 ? "Another" : "Dora");
      mcb_give(b, p.data, p.len);
      assert_int_equal(b->mc.works[1].count, i);
    }

  mcb_let_go(b);
  UNTIL(b, mcb_idle(b));
  assert_int_equal(b->ntold, 2);
}

/****************************************************************************
 * Name: test_hear_passed_over
 *
 * Description:
 *   A packet that came broken, by Radio's word, is nothing, and its next
 *   copy is news.  A receipt counts on its way already, with hops left; one
 *   of several in a packet of its own counts only where that ends.
 *
 ****************************************************************************/

static void test_hear_passed_over(void **state)
{
  static const uint8_t path[] =
  {
    0x21
  };

  FAR struct mcb_s *b = *state;
  uint8_t payload[1 + MC_PACKET_RECEIPT];
  pnut_radio_packet_t in;
  struct mc_packet_s packet;
  struct mcb_packet_s out;
  struct mcb_packet_s p;
  int i;

  mcb_begin(b);
  mcb_line(&p, 0, T0, "Ann", "Broken on its way");
  memset(&in, 0, sizeof(in));
  in.data.size = p.len;
  memcpy(in.data.bytes, p.data, p.len);
  in.ended_ms  = mcb_now();
  in.crc_error = true;
  g_mc_traffic.heard(b->mc.traffic, &in);
  UNTIL(b, mcb_idle(b));
  assert_int_equal(b->nreceived, 0);
  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, 1);

  mcb_text(b, 1, g_people[A].id, "Which of them?");
  SENT(b, &out);
  UNTIL(b, mcb_reported(b, 1, 1, RESULT(SENT), 0) && mcb_idle(b));
  payload[0] = 1 << 4 | MC_PACKET_ACK;
  mcb_receipt_of(&out, A, &payload[1]);
  memset(&packet, 0, sizeof(packet));
  packet.way     = MC_PACKET_DIRECT;
  packet.type    = MC_PACKET_MULTI;
  packet.len     = sizeof(payload);
  packet.payload = payload;
  packet.path    = path;
  for (i = 1; i >= 0; i--)
    {
      packet.pathlen = mc_packet_pathlen(i, 1);
      p.len = mc_packet_write(&packet, p.data, sizeof(p.data));
      mcb_hear(b, &p);
      mcb_pass(b, 20);
      assert_int_equal(b->nreports, 2 - i);
    }

  assert_true(mcb_reported(b, 2, 1, RESULT(DELIVERED), 0));
}

/****************************************************************************
 * Name: test_hear_own
 *
 * Description:
 *   Repeaters pass on what b sent.  Neither a channel's text nor a DM of its
 *   own is news then, nor the first repeater's copy of a DM along a way of
 *   three hops, which has two before it still.
 *
 ****************************************************************************/

static void test_hear_own(void **state)
{
  static const uint8_t path[] =
  {
    0x2f, 0x21, 0x44
  };

  FAR struct mcb_s *b = *state;
  struct mcb_packet_s out;
  int reports;

  mcb_begin(b);
  mcb_text(b, 1, g_channels[2].told.id, "Good evening");
  SENT(b, &out);
  UNTIL(b, mcb_reported(b, 1, 1, RESULT(SENT), 0) && mcb_idle(b));
  mcb_way(&out, MC_PACKET_FLOOD, mc_packet_pathlen(1, 1), path);
  mcb_hear(b, &out);

  mcb_text(b, 2, g_people[A].id, "Good evening");
  SENT(b, &out);
  UNTIL(b, mcb_reported(b, 2, 2, RESULT(SENT), 0) && mcb_idle(b));
  mcb_way(&out, MC_PACKET_FLOOD, mc_packet_pathlen(1, 1), path);
  mcb_hear(b, &out);
  mcb_give_up(b, 2);

  mcb_learns(b, A, mc_packet_pathlen(3, 1), path);
  reports = b->nreports;
  mcb_text(b, 3, g_people[A].id, "Along the way");
  SENT(b, &out);
  assert_int_equal(out.frame.pathlen, mc_packet_pathlen(3, 1));
  UNTIL(b, mcb_reported(b, reports + 1, 3, RESULT(SENT), 0) && mcb_idle(b));
  mcb_way(&out, MC_PACKET_DIRECT, mc_packet_pathlen(2, 1), path + 1);
  mcb_hear(b, &out);
  mcb_way(&out, MC_PACKET_DIRECT, 0, NULL);
  mcb_hear(b, &out);

  assert_int_equal(b->nreceived, 0);
  assert_int_equal(b->ntold, 1);
}

/****************************************************************************
 * Name: test_hear_dropped_receipt
 *
 * Description:
 *   A receipt that Radio refused was no answer, nor one that still waited at
 *   the order to stop: the same packet, once it is news again, gets one.
 *
 ****************************************************************************/

static void test_hear_dropped_receipt(void **state)
{
  FAR struct mcb_s *b = *state;
  struct mcb_packet_s p;
  struct mcb_packet_s out;

  mcb_begin(b);
  strcpy(b->region, "unset");
  mcb_settings(b);
  UNTIL(b, !b->mc.allowed);
  mcb_dm(&p, A, T0, 0, "Nobody may answer");
  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, 1);
  assert_true(mcb_quiet(b, 1000));

  strcpy(b->region, "EU868");
  mcb_settings(b);
  UNTIL(b, b->mc.allowed);
  assert_true(mcb_quiet(b, 1000));
  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, 1);
  mcb_others(b, 1000, 160);

  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, 2);
  SENT(b, &out);
  assert_int_equal(out.frame.type, MC_PACKET_RETURNED);
  UNTIL(b, mcb_idle(b));

  g_mc_traffic.radio(b->mc.traffic, false);
  mcb_dm(&p, A, T0 + 1, 0, "Stopped before the answer");
  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, 3);
  mcb_pass(b, 10);
  mcb_run(b, false);
  UNTIL(b, !b->mc.traffic->on);
  mcb_run(b, true);
  UNTIL(b, b->mc.traffic->on);
  b->free = b->sim.ear.since_ms + 1;
  mcb_skip(b, 1000);
  mcb_others(b, 2000, 160);
  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, 4);
  SENT(b, &out);
  assert_int_equal(out.frame.type, MC_PACKET_RETURNED);
}

/****************************************************************************
 * Name: test_hear_nodes
 *
 * Description:
 *   An advert that another node passed on says nothing of the signal and the
 *   hops of its own.  A node whose text was kept is one the owner writes
 *   with: strangers do not push it out; one whose text was not, is none.
 *
 ****************************************************************************/

static void test_hear_nodes(void **state)
{
  static const uint8_t path[] =
  {
    0x2f, 0x21
  };

  FAR struct mcb_s *b = *state;
  struct mcb_packet_s p;

  b->stores = false;
  mcb_begin(b);
  mcb_advert(&p, D, T0, "Dora");
  mcb_way(&p, MC_PACKET_DIRECT_CODES, 0, NULL);
  mcb_hear(b, &p);
  assert_int_equal(b->ntold, 1);
  assert_string_equal(b->told[0].name, "Dora");
  assert_int_equal(b->told[0].kind, PNUT_MESH_NODE_KIND_MESH_NODE_PERSON);
  assert_false(b->told[0].has_hops);
  assert_false(b->told[0].has_rssi_dbm);
  assert_false(b->told[0].has_snr_cdb);

  mcb_advert(&p, D, T0 + 1, "Dora");
  mcb_way(&p, MC_PACKET_FLOOD, mc_packet_pathlen(2, 1), path);
  mcb_hear(b, &p);
  assert_int_equal(b->ntold, 2);
  assert_true(b->told[1].has_hops && b->told[1].hops == 2);

  /* Known by its advert, d can write */

  mcb_dm(&p, D, T0, 0, "Hello");
  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, 1);
  mcb_stored(b, b->received[0].key, false);
  assert_false(mc_peers_find(&b->mc.peers, g_people[D].pub)->kept);
  mcb_hear(b, &p);
  mcb_stored(b, b->received[0].key, true);
  assert_true(mc_peers_find(&b->mc.peers, g_people[D].pub)->kept);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    MCB_TEST(test_hear_wrong_key),
    MCB_TEST(test_hear_tries),
    MCB_TEST(test_hear_many_tries),
    MCB_TEST(test_hear_no_room),
    MCB_TEST(test_hear_first_things_first),
    MCB_TEST(test_hear_ways),
    MCB_TEST(test_hear_returned_again),
    MCB_TEST(test_hear_strangers),
    MCB_TEST(test_hear_node_unanswered),
    MCB_TEST(test_hear_old_advert),
    MCB_TEST(test_hear_passed_over),
    MCB_TEST(test_hear_own),
    MCB_TEST(test_hear_dropped_receipt),
    MCB_TEST(test_hear_nodes),
  };

  mcb_people();
  return cmocka_run_group_tests(tests, NULL, NULL);
}

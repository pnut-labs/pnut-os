/****************************************************************************
 * pnut-os/tests/unit/test_mc_say.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What the MeshCore provider sends of its owner's (RFC 0039), on the bench
 * of mc_bench.h: texts to a node and into a channel, their tries, their
 * times and what Radio refuses.  The texts here are made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

/* memmem() */

#ifndef _GNU_SOURCE
#  define _GNU_SOURCE
#endif

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "mc_bench.h"
#include "mc_crypt.h"
#include "mc_text.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define T0          1800003000u   /* A sender's time, as good as any */

/* As the provider names itself in a channel: "M-" and four digits, ": " */

#define NAME_ROOM   8

/* The stack that a call runs on by itself, and how deep in it */

#define STACK       (256 * 1024)
#define STACK_GAP   (32 * 1024)

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A text that cannot be sent, and why */

struct wrong_s
{
  FAR const char *peer;
  FAR const char *text;
  int reason;
};

/* A call made by itself, on a stack that is searched after it */

struct alone_s
{
  FAR struct mc_traffic_s *traffic;
  FAR const pnut_mesh_provider_text_t *text;      /* mc_say_text(), or */
  struct mc_queue_try_s made;                     /* mc_say_make() of 1 */
  int ret;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static char g_longest[MC_TEXT_MAX + 2];   /* One byte too many */
static char g_nobody[PNUT_NODE_ID_MAX];   /* An id that is no key */
static uint8_t g_plain[MC_PACKET_PLAIN];
static uint8_t g_stack[STACK] __attribute__((aligned(4096)));

static const struct wrong_s g_wrong[] =
{
  { "nobody", "Hello", REASON(BAD_PEER) },
  { g_people[B].id, "Hello", REASON(BAD_PEER) },
  { g_nobody, "Hello", REASON(BAD_PEER) },
  { g_nobody, "Again", REASON(BAD_PEER) },
  { "ch:0123456789abcdef", "Hello", REASON(BAD_PEER) },
  { g_people[A].id, g_longest, REASON(BAD_TEXT) },
  { g_people[A].id, "A bell\a", REASON(BAD_TEXT) },
  { g_people[A].id, "Broken \xc3", REASON(BAD_TEXT) },
  { g_channels[2].told.id, &g_longest[NAME_ROOM], REASON(BAD_TEXT) },
  { g_channels[2].told.id, "A bell\a", REASON(BAD_TEXT) }
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: test_say_tries
 *
 * Description:
 *   A DM without an answer: along the way that is known, once more, then to
 *   everyone, the way forgotten; each try with a receipt of its own, all
 *   with one time and one text.  It fails then; a receipt of any of them
 *   that comes later still delivers it.
 *
 ****************************************************************************/

static void test_say_tries(void **state)
{
  static const uint8_t path[] =
  {
    0x2f, 0xd9, 0x21, 0x08
  };

  FAR struct mcb_s *b = *state;
  uint8_t receipts[3][MC_CRYPT_RECEIPT];
  char words[MC_TEXT_HEARD + 1];
  struct mcb_packet_s outs[3];
  struct mcb_packet_s p;
  struct mc_text_s text;
  uint32_t time = 0;
  int pathlen;
  int i;

  mcb_begin(b);
  mcb_learns(b, A, mc_packet_pathlen(2, 2), path);
  mcb_text(b, 7, g_people[A].id, "Are you \xc5\xbbywy?");
  for (i = 0; i < 3; i++)
    {
      SENT(b, &outs[i]);
      UNTIL(b, mcb_idle(b));
      assert_int_equal(b->nreports, 1);
      assert_true(mcb_reported(b, 1, 7, RESULT(SENT), 0));
      mcb_reads(&outs[i], A, &text, words);
      assert_string_equal(words, "Are you \xc5\xbbywy?");
      assert_int_equal(text.attempt, i);
      assert_true(i == 0 || text.time == time);
      time = text.time;
      mcb_receipt_of(&outs[i], A, receipts[i]);
      if (i < 2)
        {
          assert_int_equal(outs[i].frame.way, MC_PACKET_DIRECT);
          assert_int_equal(outs[i].frame.pathlen, mc_packet_pathlen(2, 2));
          assert_memory_equal(outs[i].frame.path, path, sizeof(path));

          /* 500 ms, and 6 times its air and 250 ms for each hop and one */

          assert_true(mcb_quiet(b, 500 + 3 * (250 + 6 * 100)));
          mcb_skip(b, 5000);
        }
    }

  assert_int_equal(outs[2].frame.way, MC_PACKET_FLOOD);
  assert_int_equal(outs[2].frame.pathlen, 0);
  assert_memory_not_equal(receipts[0], receipts[1], MC_CRYPT_RECEIPT);
  assert_memory_not_equal(receipts[1], receipts[2], MC_CRYPT_RECEIPT);
  mcb_path(b, A, &pathlen);
  assert_int_equal(pathlen, -1);

  assert_true(mcb_quiet(b, 2000));
  assert_int_equal(b->nreports, 1);
  assert_true(mcb_quiet(b, 20000));
  UNTIL(b, mcb_reported(b, 2, 7, RESULT(FAILED), REASON(NO_ANSWER)));

  assert_true(mcb_quiet(b, 300000));
  mcb_receipt(&p, receipts[1]);
  mcb_hear(b, &p);
  UNTIL(b, mcb_reported(b, 3, 7, RESULT(DELIVERED), 0));
  mcb_receipt(&p, receipts[0]);
  mcb_hear(b, &p);
  assert_true(mcb_quiet(b, 60000));
  assert_int_equal(b->nreports, 3);
}

/****************************************************************************
 * Name: test_say_wrong
 *
 * Description:
 *   What cannot be sent is reported at once, and nothing goes: an id that is
 *   none, our own, one that is no key; a channel that b is not in; a text
 *   that is too long, or that MeshCore's nodes would drop.  The longest go.
 *   A packet that may be from the node that is none is nobody's: the worker
 *   does not look at that id again.
 *
 ****************************************************************************/

static void test_say_wrong(void **state)
{
  FAR struct mcb_s *b = *state;
  char words[MC_TEXT_HEARD + 1];
  uint8_t key[PNUT_ED25519_PUBLIC];
  uint8_t secret[MC_CRYPT_SECRET];
  struct mcb_packet_s out;
  struct mcb_packet_s p;
  struct mc_text_s text;
  int i;

  mcb_begin(b);
  memset(key, 0x31, sizeof(key));
  while (mc_crypt_shared(g_people[B].secret, key, secret) == 0)
    {
      key[1]++;
    }

  mc_node_id(key, g_nobody);
  memset(g_longest, 'x', sizeof(g_longest) - 1);
  for (i = 0; i < (int)(sizeof(g_wrong) / sizeof(g_wrong[0])); i++)
    {
      mcb_text(b, 20 + i, g_wrong[i].peer, g_wrong[i].text);
      UNTIL(b, mcb_reported(b, i + 1, 20 + i, RESULT(FAILED),
                            g_wrong[i].reason));
    }

  assert_true(mcb_quiet(b, 30000));
  mcb_dm(&p, A, T0, 0, "From somebody else");
  p.data[3] = key[0];             /* Its sender, after the receiver */
  mcb_hear(b, &p);
  mcb_pass(b, 20);
  assert_int_equal(b->nreceived, 0);
  assert_false(b->mc.traffic->hear.waits[0]);

  mcb_text(b, 50, g_people[A].id, &g_longest[1]);
  SENT(b, &out);
  mcb_reads(&out, A, &text, words);
  assert_string_equal(words, &g_longest[1]);
  mcb_text(b, 51, g_channels[2].told.id, &g_longest[NAME_ROOM + 1]);
  SENT(b, &out);
  mcb_reads_line(&out, 2, &text, words);
  assert_string_equal(words, &g_longest[NAME_ROOM + 1]);
  assert_int_equal(text.namelen, NAME_ROOM - 2);
  assert_memory_equal(text.text, b->own.name, text.namelen);
}

/****************************************************************************
 * Name: test_say_to_stranger
 *
 * Description:
 *   A DM to a node that nothing was heard of: its id is its key.  The node
 *   is known, and kept, from then on, so that its answer can be read.  Two
 *   to one node go one after another, in their order; one to another node,
 *   and a channel's, do not wait for them.
 *
 ****************************************************************************/

static void test_say_to_stranger(void **state)
{
  FAR struct mcb_s *b = *state;
  char words[MC_TEXT_HEARD + 1];
  uint8_t receipt[MC_CRYPT_RECEIPT];
  struct mcb_packet_s out;
  struct mcb_packet_s p;
  struct mc_text_s text;

  mcb_begin(b);
  assert_null(mc_peers_find(&b->mc.peers, g_people[D].pub));
  mcb_text(b, 1, g_people[D].id, "One");
  mcb_text(b, 2, g_people[D].id, "Two");
  mcb_text(b, 3, g_people[A].id, "Three");
  mcb_text(b, 4, g_channels[2].told.id, "Four");

  /* As many as it takes, and one more than the layer may order */

  mcb_text(b, 5, g_people[A].id, "Five");
  UNTIL(b, b->nreports > 0);
  assert_true(b->mc.peers.table != NULL &&
              mc_peers_find(&b->mc.peers, g_people[D].pub)->kept);

  SENT(b, &out);
  mcb_reads(&out, D, &text, words);
  assert_string_equal(words, "One");
  mcb_receipt_of(&out, D, receipt);
  SENT(b, &out);
  mcb_reads(&out, A, &text, words);
  assert_string_equal(words, "Three");
  SENT(b, &out);
  mcb_reads_line(&out, 2, &text, words);
  assert_string_equal(words, "Four");

  UNTIL(b, mcb_idle(b));
  mcb_receipt(&p, receipt);
  mcb_hear(b, &p);
  SENT(b, &out);
  mcb_reads(&out, D, &text, words);
  assert_string_equal(words, "Two");

  mcb_dm(&p, D, T0, 0, "I read you");
  UNTIL(b, mcb_idle(b));
  mcb_hear(b, &p);
  UNTIL(b, b->nreceived == 1);
  assert_string_equal(b->received[0].peer, g_people[D].id);
}

/****************************************************************************
 * Name: test_say_to_many
 *
 * Description:
 *   Texts to eight strangers, four at a time, with something else that the
 *   worker has to do first: more than there is room for there.  Each goes,
 *   once the secret shared with its node is made.  A fifth at once, which
 *   the layer may not order, fails.
 *
 ****************************************************************************/

static void test_say_to_many(void **state)
{
  FAR struct mcb_s *b = *state;
  char words[MC_TEXT_HEARD + 1];
  struct mcb_packet_s out;
  struct mcb_packet_s p;
  struct mc_text_s text;
  int before;
  int first;
  int i;

  mcb_begin(b);
  for (first = 0; first < 8; first += 4)
    {
      mcb_hold(b);
      mcb_dm(&p, first == 0 ? A : C, T0, 0, "Me too");
      mcb_give(b, p.data, p.len);
      for (i = first; i < first + 4; i++)
        {
          mcb_text(b, 1 + i, g_people[E + i].id, "To you");
        }

      assert_int_equal(b->mc.works[0].count, MC_WORKS);
      before = b->nreports;
      mcb_text(b, 50, g_people[D].id, "One too many");
      UNTIL(b, mcb_reported(b, before + 1, 50, RESULT(FAILED),
                            REASON(RADIO)));
      mcb_let_go(b);
      for (i = first; i < first + 4; i++)
        {
          do
            {
              SENT(b, &out);
            }
          while (out.frame.type != MC_PACKET_TEXT);

          mcb_reads(&out, E + i, &text, words);
          assert_string_equal(words, "To you");
          mcb_give_up(b, 1 + i);
        }

      UNTIL(b, mcb_idle(b));
      assert_int_equal(b->nreceived, first == 0 ? 1 : 2);
    }
}

/****************************************************************************
 * Name: test_say_way_learned
 *
 * Description:
 *   Two tries along a way that brings nothing, and a new way learned after
 *   them.  The third goes to everyone all the same, and the new way stays:
 *   it is not the one that failed.
 *
 ****************************************************************************/

static void test_say_way_learned(void **state)
{
  static const uint8_t path[] =
  {
    0x2f, 0x21, 0x08
  };

  FAR struct mcb_s *b = *state;
  struct mcb_packet_s out;
  int pathlen;
  int i;

  mcb_begin(b);
  mcb_learns(b, A, mc_packet_pathlen(1, 1), path);
  mcb_text(b, 1, g_people[A].id, "Still there?");
  for (i = 0; i < 3; i++)
    {
      SENT(b, &out);
      UNTIL(b, mcb_idle(b));
      assert_int_equal(out.frame.way, i < 2 ? MC_PACKET_DIRECT :
                                              MC_PACKET_FLOOD);
      if (i == 1)
        {
          mcb_learns(b, A, mc_packet_pathlen(2, 1), &path[1]);
        }

      mcb_skip(b, 10000);
    }

  assert_memory_equal(mcb_path(b, A, &pathlen), &path[1], 2);
  assert_int_equal(pathlen, mc_packet_pathlen(2, 1));
}

/****************************************************************************
 * Name: test_say_two_to_new
 *
 * Description:
 *   Two texts at once to a node that has no way to us.  Its receipt for the
 *   first comes to everyone, in a returned path.  Ours goes to it before the
 *   second text does, or that one's receipt would come to everyone too.
 *
 ****************************************************************************/

static void test_say_two_to_new(void **state)
{
  static const uint8_t path[] =
  {
    0x2f
  };

  FAR struct mcb_s *b = *state;
  uint8_t receipt[MC_CRYPT_RECEIPT];
  struct mcb_packet_s out;
  struct mcb_packet_s p;

  mcb_begin(b);
  mcb_text(b, 1, g_people[A].id, "The first");
  mcb_text(b, 2, g_people[A].id, "The second");
  SENT(b, &out);
  UNTIL(b, mcb_idle(b));
  assert_int_equal(out.frame.type, MC_PACKET_TEXT);
  assert_int_equal(out.frame.way, MC_PACKET_FLOOD);
  mcb_receipt_of(&out, A, receipt);
  mcb_returned(&p, A, mc_packet_pathlen(1, 1), path, receipt);
  mcb_hear(b, &p);

  SENT(b, &out);
  assert_int_equal(out.frame.type, MC_PACKET_RETURNED);
  assert_int_equal(out.frame.way, MC_PACKET_DIRECT);
  assert_true(out.at >= p.ended + 500);
  SENT(b, &out);
  assert_int_equal(out.frame.type, MC_PACKET_TEXT);
  assert_int_equal(out.frame.way, MC_PACKET_DIRECT);
  assert_memory_equal(out.frame.path, path, sizeof(path));
}

/****************************************************************************
 * Name: test_say_no_place
 *
 * Description:
 *   A text to one node more than the table has places for, all of them
 *   people that the owner wrote to: it goes, and the layer's nodes are read
 *   again, since somebody lost a place.
 *
 ****************************************************************************/

static void test_say_no_place(void **state)
{
  FAR struct mcb_s *b = *state;
  struct mcb_packet_s out;
  int before;
  int i;

  b->nodes = 3;
  mcb_begin(b);
  before = b->nreadings;
  for (i = 0; i < 4; i++)
    {
      mcb_text(b, 1 + i, g_people[E + i].id, "To you");
      SENT(b, &out);
      assert_true(mcb_opened(&out, E + i, g_plain) > 0);
      UNTIL(b, mcb_idle(b));
      mcb_give_up(b, 1 + i);
      assert_int_equal(b->nreadings, i < 3 ? before : before + 1);
    }

  assert_true(mc_peers_find(&b->mc.peers, g_people[E + 3].pub)->kept);
}

/****************************************************************************
 * Name: test_say_give_up
 *
 * Description:
 *   A text given up: no more tries, no report, and its receipt is nobody's;
 *   also one that waits for its node's secret still.
 *
 ****************************************************************************/

static void test_say_give_up(void **state)
{
  FAR struct mcb_s *b = *state;
  uint8_t receipt[MC_CRYPT_RECEIPT];
  struct mcb_packet_s out;
  struct mcb_packet_s p;

  mcb_begin(b);
  mcb_hold(b);
  mcb_text(b, 1, g_people[C].id, "Not at all");
  mcb_give_up(b, 1);
  mcb_let_go(b);
  assert_true(mcb_quiet(b, 30000));
  assert_int_equal(b->nreports, 0);

  mcb_text(b, 2, g_people[A].id, "Once");
  SENT(b, &out);
  UNTIL(b, mcb_reported(b, 1, 2, RESULT(SENT), 0) && mcb_idle(b));
  mcb_give_up(b, 2);
  mcb_receipt_of(&out, A, receipt);
  mcb_receipt(&p, receipt);
  mcb_hear(b, &p);
  assert_true(mcb_quiet(b, 60000));
  assert_int_equal(b->nreports, 1);
}

/* The time of a text that goes now: into a channel, or, every third, to a
 * node, which is given up once it is on the air
 */

static uint32_t says_at(FAR struct mcb_s *b, uint32_t order)
{
  char words[MC_TEXT_HEARD + 1];
  struct mcb_packet_s out;
  struct mc_text_s text;
  bool node = order % 3 == 0;

  mcb_text(b, order, node ? g_people[A].id : g_channels[2].told.id,
           "What time is it?");
  SENT(b, &out);
  if (node)
    {
      mcb_reads(&out, A, &text, words);
    }
  else
    {
      mcb_reads_line(&out, 2, &text, words);
    }

  UNTIL(b, mcb_idle(b));
  mcb_give_up(b, order);
  return text.time;
}

/****************************************************************************
 * Name: test_say_times
 *
 * Description:
 *   No text has a second that one before it had, over restarts too.  By a
 *   clock that is known: its own, or the second after the last text's, but
 *   where that is more than ten minutes ahead, which was a wrong clock's.
 *   By one that is not: later than all before, and after a restart by the
 *   two minutes in which the layer may not have heard of the last.
 *
 ****************************************************************************/

static void test_say_times(void **state)
{
  FAR struct mcb_s *b = *state;
  int64_t wall;
  uint32_t last;
  uint32_t at;
  int i;

  b->values.advert_hours = 0;
  mcb_begin(b);
  mcb_clock(b, true);
  wall = mcb_wall();
  last = says_at(b, 1);
  assert_in_range(last, wall, wall + 2);
  b->wall -= 5;                   /* The clock put right by a little */
  for (i = 0; i < 3; i++)
    {
      at = says_at(b, 2 + i);
      assert_int_equal(at, last + 1);
      last = at;
    }

  b->wall -= 900;                 /* It was wrong */
  wall = mcb_wall();
  last = says_at(b, 5);
  assert_in_range(last, wall, wall + 2);

  /* Not known: from the last on, whatever the clock says */

  mcb_clock(b, false);
  b->wall -= 5000;
  assert_int_equal(says_at(b, 6), last + 1);
  assert_int_equal(says_at(b, 7), last + 2);
  b->wall += 6000;
  wall = mcb_wall();
  last = says_at(b, 8);
  assert_in_range(last, wall, wall + 2);

  /* The layer has heard of a text less than a minute ago at the latest, and
   * the clock begins somewhere
   */

  at = b->text_last;
  assert_true(at < last);
  b->wall -= 100000;
  mcb_restart(b);
  at = says_at(b, 9);
  assert_int_equal(at, b->mc.text_last);
  assert_true(at > last);
  assert_true(says_at(b, 10) == at + 1);

  /* The layer again, and not the program: nothing was lost */

  last = at + 1;
  b->text_last = 5;
  mcb_layer_goes(b);
  mcb_layer_comes(b);
  assert_int_equal(says_at(b, 11), last + 1);
}

/****************************************************************************
 * Name: test_say_times_again
 *
 * Description:
 *   The same over a restart with a clock that is known, but was put back a
 *   little: texts went with times ahead of it, of which the layer had not
 *   heard.  Two minutes past the last that it had heard of, the clock's time
 *   is good; and so it is far behind it.
 *
 ****************************************************************************/

static void test_say_times_again(void **state)
{
  FAR struct mcb_s *b = *state;
  uint32_t first;
  uint32_t last;
  uint32_t at;

  b->values.advert_hours = 0;
  mcb_begin(b);
  mcb_clock(b, true);
  first    = says_at(b, 1);
  b->wall -= 580;
  assert_int_equal(says_at(b, 2), first + 1);
  last = says_at(b, 3);
  assert_int_equal(last, first + 2);
  assert_int_equal(b->text_last, first);

  mcb_restart(b);
  mcb_clock(b, true);
  at = says_at(b, 4);
  assert_in_range(at, last + 1, first + 121);
  assert_int_equal(says_at(b, 5), at + 1);

  b->wall += at + 125 - mcb_wall();
  mcb_restart(b);
  mcb_clock(b, true);
  last = says_at(b, 6);
  assert_in_range(last, mcb_wall() - 2, mcb_wall());

  b->wall -= 700;
  mcb_restart(b);
  mcb_clock(b, true);
  last = says_at(b, 7);
  assert_in_range(last, mcb_wall() - 2, mcb_wall());
}

/****************************************************************************
 * Name: test_say_leaves_nothing
 *
 * Description:
 *   The owner's text is not left in memory: neither on the stacks it
 *   passed, as it is ordered and as each try of it is made, nor among the
 *   provider's own once it is over.
 *
 ****************************************************************************/

static FAR void *alone(FAR void *arg)
{
  FAR struct alone_s *call = arg;
  volatile uint8_t gap[STACK_GAP];

  gap[0] = 0;
  if (call->text != NULL)
    {
      mc_say_text(call->traffic, call->text);
    }
  else
    {
      call->ret = mc_say_make(call->traffic, 1, 0, false, &call->made);
    }

  gap[STACK_GAP - 1] = gap[0];
  return NULL;
}

/* Whether the call leaves these words on its stack */

static bool leaves(FAR struct alone_s *call, FAR const char *words)
{
  pthread_attr_t attr;
  pthread_t thread;

  memset(g_stack, 0, sizeof(g_stack));
  assert_int_equal(pthread_attr_init(&attr), 0);
  assert_int_equal(pthread_attr_setstack(&attr, g_stack, sizeof(g_stack)),
                   0);
  assert_int_equal(pthread_create(&thread, &attr, alone, call), 0);
  assert_int_equal(pthread_join(thread, NULL), 0);
  pthread_attr_destroy(&attr);
  return memmem(g_stack, sizeof(g_stack), words, strlen(words)) != NULL;
}

static void test_say_leaves_nothing(void **state)
{
  static const char words[] = "Words for one pair of eyes";

  FAR struct mcb_s *b = *state;
  static pnut_mesh_provider_text_t text;
  static struct alone_s call;
  uint8_t receipt[MC_CRYPT_RECEIPT];
  struct mcb_packet_s out;
  struct mcb_packet_s p;

  /* The secret shared with a is there after this */

  mcb_begin(b);
  mcb_dm(&p, A, T0, 0, "Hello");
  mcb_hear(b, &p);
  SENT(b, &out);
  UNTIL(b, mcb_idle(b));

  memset(&call, 0, sizeof(call));
  call.traffic = b->mc.traffic;
  call.text    = &text;
  memset(&text, 0, sizeof(text));
  text.order = 1;
  strcpy(text.peer, g_people[A].id);
  strcpy(text.text, words);
  assert_false(leaves(&call, words));
  assert_true(mcb_has(b, words, strlen(words)));

  call.text = NULL;
  assert_false(leaves(&call, words));
  assert_int_equal(call.ret, 0);

  call.text  = &text;
  text.order = 2;
  text.group = true;
  strcpy(text.peer, g_channels[2].told.id);
  assert_false(leaves(&call, words));

  /* They go, and the receipt of the first comes */

  mcb_skip(b, 1);
  SENT(b, &out);
  assert_int_equal(out.frame.type, MC_PACKET_TEXT);
  mcb_receipt_of(&out, A, receipt);
  SENT(b, &out);
  assert_int_equal(out.frame.type, MC_PACKET_CHANNEL);
  UNTIL(b, mcb_idle(b));
  mcb_receipt(&p, receipt);
  mcb_hear(b, &p);
  UNTIL(b, mcb_reported(b, 3, 1, RESULT(DELIVERED), 0));
  assert_false(mcb_has(b, words, strlen(words)));
}

/* Built with the address sanitizer, a function keeps its own on the stack
 * here too, where what it leaves can be seen
 */

FAR const char *__asan_default_options(void)
{
  return "detect_stack_use_after_return=0";
}

/****************************************************************************
 * Name: test_say_own_node
 *
 * Description:
 *   The layer hears of the last text's time, at most once a minute.
 *
 ****************************************************************************/

static void test_say_own_node(void **state)
{
  FAR struct mcb_s *b = *state;
  uint32_t first;
  uint32_t last;
  int before;

  mcb_begin(b);
  before = b->nowns;
  first  = says_at(b, 1);
  UNTIL(b, b->nowns == before + 1);
  assert_int_equal(b->own.text_last, first);
  says_at(b, 2);
  last = says_at(b, 3);
  assert_true(mcb_quiet(b, 40000));
  assert_int_equal(b->nowns, before + 1);
  assert_true(mcb_quiet(b, 30000));
  assert_int_equal(b->nowns, before + 2);
  assert_int_equal(b->own.text_last, last);
  assert_true(mcb_quiet(b, 200000));
  assert_int_equal(b->nowns, before + 2);
}

/****************************************************************************
 * Name: test_say_refused
 *
 * Description:
 *   What Radio refuses, by its own rules: without a region, in airplane
 *   mode, and with the hour's air time used up, a text fails; while others
 *   send all the time, a DM's first try is used, and its second delivers it.
 *
 ****************************************************************************/

static void test_say_refused(void **state)
{
  FAR struct mcb_s *b = *state;
  char words[MC_TEXT_HEARD + 1];
  uint8_t receipt[MC_CRYPT_RECEIPT];
  struct mcb_packet_s out;
  struct mcb_packet_s p;
  struct mc_text_s text;
  uint32_t minute;
  uint32_t used;
  int band;
  int i;

  strcpy(b->region, "unset");
  b->second = 1000;               /* For Radio's wait of 4 s */
  mcb_begin(b);
  mcb_text(b, 1, g_people[A].id, "No region");
  UNTIL(b, mcb_reported(b, 1, 1, RESULT(FAILED), REASON(NOT_ALLOWED)));
  strcpy(b->region, "EU868");
  mcb_settings(b);
  UNTIL(b, b->mc.allowed);
  mcb_airplane(b, true);
  mcb_text(b, 2, g_channels[0].told.id, "On a plane");
  UNTIL(b, mcb_reported(b, 2, 2, RESULT(FAILED), REASON(NOT_ALLOWED)));
  mcb_airplane(b, false);
  UNTIL(b, b->radio.dev_open && b->radio.job == RADIO_JOB_NONE);
  b->free = mcb_now();

  /* Others, one after another: 0.6 s each */

  memset(&p, 0, sizeof(p));
  p.len = 180;
  memset(p.data, 0xff, p.len);
  for (i = 0; i < 9; i++)
    {
      mcb_air(b, &p);
    }

  mcb_text(b, 3, g_people[A].id, "In a crowd");
  UNTIL(b, b->mc.sending);
  UNTIL(b, !b->mc.sending);
  UNTIL(b, mcb_now() > b->free && mcb_idle(b));
  assert_false(mcb_sent(b, &out));
  assert_int_equal(b->nreports, 2);

  /* After the wait of a try with no air time known */

  mcb_skip(b, 500 + 16 * 1000);
  SENT(b, &out);
  mcb_reads(&out, A, &text, words);
  assert_string_equal(words, "In a crowd");
  assert_int_equal(text.attempt, 1);
  UNTIL(b, mcb_reported(b, 3, 3, RESULT(SENT), 0));
  mcb_receipt_of(&out, A, receipt);
  mcb_receipt(&p, receipt);
  mcb_hear(b, &p);
  UNTIL(b, mcb_reported(b, 4, 3, RESULT(DELIVERED), 0));

  /* All of the hour's share */

  UNTIL(b, mcb_now() > b->free && mcb_idle(b));
  band   = radio_band_of(b->radio.plan, b->radio.lora.freq_hz,
                         b->radio.lora.bw_hz);
  minute = mcb_now() / 60000;
  used   = radio_air_used(&b->radio.air[band], minute);
  radio_air_add(&b->radio.air[band], minute,
                radio_air_budget(&b->radio.plan->bands[band], false) - used);
  mcb_text(b, 4, g_people[A].id, "Too much");
  UNTIL(b, mcb_reported(b, 5, 4, RESULT(FAILED), REASON(AIR_TIME)));
  assert_true(b->reports[4].wait_s > 60 && b->reports[4].wait_s <= 3660);
  assert_true(mcb_quiet(b, 30000));
}

/****************************************************************************
 * Name: test_say_busy
 *
 * Description:
 *   The channel busy each time: a DM and a channel's text are tried three
 *   times, and nothing is told of either before it fails for that.  Two
 *   texts into channels keep their order; one that goes in the end is the
 *   packet it was, with the time it was given.
 *
 ****************************************************************************/

static void test_say_busy(void **state)
{
  FAR struct mcb_s *b = *state;
  char words[MC_TEXT_HEARD + 1];
  struct mcb_packet_s first;
  struct mcb_packet_s out;
  struct mc_text_s text;
  int i;

  mcb_begin(b);
  b->answers = PNUT_RADIO_ERROR_CODE_CHANNEL_BUSY;
  mcb_text(b, 1, g_people[A].id, "Anybody");
  for (i = 0; i < 3; i++)
    {
      assert_int_equal(b->nreports, 0);
      SENT(b, &out);
      mcb_reads(&out, A, &text, words);
      assert_string_equal(words, "Anybody");
      assert_int_equal(text.attempt, i);
      if (i < 2)
        {
          assert_true(mcb_quiet(b, 16000));
          mcb_skip(b, 1000);
        }
    }

  UNTIL(b, mcb_reported(b, 1, 1, RESULT(FAILED), REASON(CHANNEL_BUSY)));
  assert_true(mcb_quiet(b, 60000));
  assert_int_equal(b->nreports, 1);

  mcb_text(b, 2, g_channels[2].told.id, "All of you");
  mcb_text(b, 3, g_channels[1].told.id, "And you");
  SENT(b, &first);
  for (i = 0; i < 2; i++)
    {
      assert_true(mcb_quiet(b, 16000));
      assert_int_equal(b->nreports, 1);
      if (i == 1)
        {
          b->answers = PNUT_RADIO_ERROR_CODE_NONE;
        }

      mcb_skip(b, 1000);
      SENT(b, &out);
      assert_int_equal(out.len, first.len);
      assert_memory_equal(out.data, first.data, first.len);
    }

  UNTIL(b, mcb_reported(b, 2, 2, RESULT(SENT), 0) ||
        mcb_reported(b, 3, 3, RESULT(SENT), 0));
  SENT(b, &out);
  mcb_reads_line(&out, 1, &text, words);
  assert_string_equal(words, "And you");
  UNTIL(b, mcb_reported(b, 3, 3, RESULT(SENT), 0));
  assert_int_equal(b->reports[1].order, 2);

  b->answers = PNUT_RADIO_ERROR_CODE_CHANNEL_BUSY;
  mcb_text(b, 4, g_channels[2].told.id, "Nobody");
  for (i = 0; i < 3; i++)
    {
      SENT(b, &out);
      assert_int_equal(out.frame.type, MC_PACKET_CHANNEL);
      mcb_skip(b, i < 2 ? 17000 : 0);
    }

  UNTIL(b, mcb_reported(b, 4, 4, RESULT(FAILED), REASON(CHANNEL_BUSY)));
  assert_true(mcb_quiet(b, 60000));
  assert_int_equal(b->nreports, 4);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    MCB_TEST(test_say_tries),
    MCB_TEST(test_say_wrong),
    MCB_TEST(test_say_to_stranger),
    MCB_TEST(test_say_to_many),
    MCB_TEST(test_say_way_learned),
    MCB_TEST(test_say_two_to_new),
    MCB_TEST(test_say_no_place),
    MCB_TEST(test_say_give_up),
    MCB_TEST(test_say_times),
    MCB_TEST(test_say_times_again),
    MCB_TEST(test_say_leaves_nothing),
    MCB_TEST(test_say_own_node),
    MCB_TEST(test_say_refused),
    MCB_TEST(test_say_busy),
  };

  mcb_people();
  return cmocka_run_group_tests(tests, NULL, NULL);
}

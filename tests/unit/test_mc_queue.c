/****************************************************************************
 * pnut-os/tests/unit/test_mc_queue.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What the MeshCore provider sends (RFC 0039): the order of the kinds, a
 * direct message's three tries and their waits, to the millisecond, late
 * receipts, and what each of Radio's refusals means.  The clock, Radio and
 * the nodes are the test's.
 *
 * What the queue does is written down as it does it, and each step is
 * compared with what it had to be:
 *
 *   send 7.1 way;       text 7's second try, along the way to its node
 *   send 7.2 all;       its third, to everyone
 *   send ad spare;      another packet, by its content
 *   unroute 3;          the way to node 3 is dropped
 *   7 failed AIR_TIME 90;   what is told of text 7
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <cmocka.h>

#include "pnut/mesh_provider.pb.h"
#include "pnut/radio.pb.h"

#include "mc_queue.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define COUNT(a)    (sizeof(a) / sizeof((a)[0]))

#define MINUTE      60000

#define SENT_OK     PNUT_RADIO_ERROR_CODE_NONE
#define BUSY        PNUT_RADIO_ERROR_CODE_CHANNEL_BUSY
#define AIR_TIME    PNUT_RADIO_ERROR_CODE_AIR_TIME
#define NO_PLAN     PNUT_RADIO_ERROR_CODE_NO_PLAN
#define AIRPLANE    PNUT_RADIO_ERROR_CODE_AIRPLANE
#define SENDING     PNUT_RADIO_ERROR_CODE_SENDING
#define NOT_OPEN    PNUT_RADIO_ERROR_CODE_NOT_OPEN
#define BAND        PNUT_RADIO_ERROR_CODE_BAND
#define POWER       PNUT_RADIO_ERROR_CODE_POWER
#define CONFIG      PNUT_RADIO_ERROR_CODE_CONFIG
#define FAILED      PNUT_RADIO_ERROR_CODE_FAILED
#define SILENT      MC_QUEUE_NO_ANSWER

/* The air time of a text of 1 to 11 bytes at the EU preset, 304.128 ms, and
 * the wait after such a packet to everyone, and to a neighbour
 */

#define AIR_US      304128
#define WAIT_ALL    (500 + 16 * 304)
#define WAIT_NEAR   (500 + 6 * 304 + 250)

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* What Radio says, and what is told then of a packet of each of a test's two
 * kinds
 */

struct refusal_s
{
  int code;
  uint32_t wait_s;
  FAR const char *first;
  FAR const char *second;
};

/* How a packet of a kind goes, and what is told of it in the end */

struct again_s
{
  uint8_t kind;
  FAR const char *send;
  FAR const char *end;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct mc_queue_s g_queue;
static uint64_t g_now;
static uint32_t g_wake;                 /* What the last run answered */
static char g_log[2048];
static int g_hops[256];                 /* The way to each node, -1 none */
static int g_make;                      /* What make() answers */
static int g_send;                      /* What send() answers */
static uint8_t g_receipt;               /* A receipt's bytes, all of them */
static FAR void *g_arg;
static CODE void (*g_told)(FAR const struct mc_queue_told_s *told);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void note(FAR const char *fmt, ...)
{
  size_t len = strlen(g_log);
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(g_log + len, sizeof(g_log) - len, fmt, ap);
  va_end(ap);
  assert_true(strlen(g_log) < sizeof(g_log) - 1);
}

/* A node's id, known by its first byte; texts are numbered by their node:
 * 70 to 79 are for node 7
 */

static FAR const uint8_t *node(uint8_t n)
{
  static uint8_t id[MC_QUEUE_ID];

  memset(id, 0x33, sizeof(id));
  id[0] = n;
  return id;
}

/* A try's receipt, as its node sends it */

static FAR const uint8_t *receipt(uint32_t order, int attempt)
{
  static uint8_t bytes[MC_QUEUE_RECEIPT];

  bytes[0] = (uint8_t)order;
  bytes[1] = (uint8_t)attempt;
  bytes[2] = 0x55;
  bytes[3] = 0xaa;
  if (g_receipt != 0xff)
    {
      memset(bytes, g_receipt, sizeof(bytes));
    }

  return bytes;
}

static int fake_make(FAR void *arg, uint32_t order, int attempt,
                     bool everyone, FAR struct mc_queue_try_s *out)
{
  int hops = everyone ? -1 : g_hops[order / 10];

  assert_ptr_equal(arg, g_arg);
  assert_in_range(attempt, 0, 2);
  if (g_make < 0)
    {
      return g_make;
    }

  out->len  = snprintf((FAR char *)out->data, sizeof(out->data), "%u.%d %s",
                       (unsigned int)order, attempt,
                       hops < 0 ? "all" : "way");
  out->hops = (int8_t)hops;
  memcpy(out->receipt, receipt(order, attempt), MC_QUEUE_RECEIPT);
  return 0;
}

static void fake_unroute(FAR void *arg, FAR const uint8_t *id)
{
  assert_ptr_equal(arg, g_arg);
  assert_memory_equal(id, node(id[0]), MC_QUEUE_ID);
  g_hops[id[0]] = -1;
  note("unroute %d;", id[0]);
}

static int fake_send(FAR void *arg, FAR const uint8_t *data, size_t len,
                     bool spare)
{
  assert_ptr_equal(arg, g_arg);
  note("send %.*s%s;", (int)len, (FAR const char *)data,
       spare ? " spare" : "");
  return g_send;
}

static void fake_told(FAR void *arg, FAR const struct mc_queue_told_s *told)
{
  FAR const char *reason = "?";

  assert_ptr_equal(arg, g_arg);
  switch (told->reason)
    {
      case PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_NONE:
        reason = "NONE";
        break;

      case PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_NO_ANSWER:
        reason = "NO_ANSWER";
        break;

      case PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_CHANNEL_BUSY:
        reason = "CHANNEL_BUSY";
        break;

      case PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_AIR_TIME:
        reason = "AIR_TIME";
        break;

      case PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_NOT_ALLOWED:
        reason = "NOT_ALLOWED";
        break;

      case PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_BAD_PEER:
        reason = "BAD_PEER";
        break;

      case PNUT_MESH_PROVIDER_REPORT_REQUEST_REASON_RADIO:
        reason = "RADIO";
        break;
    }

  note("%u ", (unsigned int)told->number);
  switch (told->result)
    {
      case PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_SENT:
        note("sent");
        break;

      case PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_DELIVERED:
        note("delivered");
        break;

      case PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_FAILED:
        note("failed %s", reason);
        break;

      default:
        note("?");
        break;
    }

  if (told->result != PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_FAILED)
    {
      assert_string_equal(reason, "NONE");
    }

  if (told->wait_s > 0)
    {
      note(" %u", (unsigned int)told->wait_s);
    }

  note(";");
  if (g_told != NULL)
    {
      g_told(told);
    }
}

static const struct mc_queue_ops_s g_ops =
{
  fake_make,
  fake_unroute,
  fake_send,
  fake_told
};

/* Let ms pass, run the queue, and see what it did.  An empty run answers
 * when to call it again, never now.
 */

static void after(uint64_t ms, FAR const char *want)
{
  g_now += ms;
  g_wake = mc_queue_run(&g_queue, g_now);
  assert_string_equal(g_log, want);
  assert_true(g_wake > 0);
  g_log[0] = '\0';
}

/* As the queue asked for: nothing a millisecond earlier, and then what is
 * wanted
 */

static void when_due(uint64_t ms, FAR const char *want)
{
  assert_int_equal(g_wake, ms);
  if (ms > 1)
    {
      after(ms - 1, "");
      assert_int_equal(g_wake, 1);
      after(1, want);
    }
  else
    {
      after(ms, want);
    }
}

/* Radio's answers */

static void sent(uint32_t air_us)
{
  mc_queue_answer(&g_queue, SENT_OK, air_us, 0, g_now);
}

static void refused_for(int code, uint32_t wait_s)
{
  mc_queue_answer(&g_queue, code, 77000, wait_s, g_now);  /* No air's */
}

static void refused(int code)
{
  refused_for(code, 0);
}

static void dm(uint32_t order)
{
  assert_int_equal(mc_queue_dm(&g_queue, order, node(order / 10), g_now), 0);
}

static void packet_at(uint8_t kind, uint32_t number, FAR const char *text,
                      uint64_t when)
{
  assert_int_equal(mc_queue_packet(&g_queue, kind, number,
                                   (FAR const uint8_t *)text, strlen(text),
                                   when, g_now), 0);
}

static void packet(uint8_t kind, uint32_t number, FAR const char *text)
{
  packet_at(kind, number, text, g_now);
}

/* A receipt heard: whether somebody waited for it, and the right node */

static bool heard(uint32_t order, int attempt)
{
  FAR const uint8_t *id;

  id = mc_queue_receipt(&g_queue, receipt(order, attempt), g_now);
  if (id != NULL)
    {
      assert_memory_equal(id, node(order / 10), MC_QUEUE_ID);
    }

  return id != NULL;
}

/* A text through its tries to everyone with no answer, to its failure */

static void fail_dm(uint32_t order)
{
  char want[64];

  dm(order);
  snprintf(want, sizeof(want), "send %u.0 all;", (unsigned int)order);
  after(0, want);
  sent(AIR_US);
  snprintf(want, sizeof(want), "%u sent;", (unsigned int)order);
  after(0, want);
  snprintf(want, sizeof(want), "send %u.1 all;", (unsigned int)order);
  after(WAIT_ALL, want);
  sent(AIR_US);
  after(0, "");
  snprintf(want, sizeof(want), "send %u.2 all;", (unsigned int)order);
  after(WAIT_ALL, want);
  sent(AIR_US);
  after(0, "");
  snprintf(want, sizeof(want), "%u failed NO_ANSWER;", (unsigned int)order);
  after(WAIT_ALL, want);
}

static int setup(void **state)
{
  size_t i;

  for (i = 0; i < COUNT(g_hops); i++)
    {
      g_hops[i] = -1;
    }

  g_now     = 1000000;
  g_make    = 0;
  g_send    = 0;
  g_receipt = 0xff;
  g_told    = NULL;
  g_arg     = &g_wake;
  g_log[0]  = '\0';
  memset(&g_queue, 0xff, sizeof(g_queue));
  mc_queue_init(&g_queue, &g_ops, g_arg);
  mc_queue_radio(&g_queue, true);
  return 0;
}

/****************************************************************************
 * Name: test_queue_order
 *
 * Description:
 *   One packet at a time, whatever came first: receipts and returned paths,
 *   texts to nodes, texts into channels, an advert by hand, an automatic
 *   one, and only that is one that nobody waits for.  Of one kind, the one
 *   due first.
 *
 ****************************************************************************/

static void test_queue_order(void **state)
{
  assert_false(mc_queue_sending(&g_queue));
  after(0, "");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);

  packet(MC_QUEUE_UPKEEP, 5, "auto");
  packet(MC_QUEUE_ADVERT, 4, "hand");
  packet(MC_QUEUE_CHANNEL, 3, "channel");
  dm(70);
  packet_at(MC_QUEUE_REPLY, 1, "path", g_now + 1);
  packet(MC_QUEUE_REPLY, 2, "receipt");

  after(1, "send receipt;");
  assert_true(mc_queue_sending(&g_queue));
  after(100, "");
  sent(1);
  assert_false(mc_queue_sending(&g_queue));
  after(0, "2 sent;send path;");
  sent(1);
  after(0, "1 sent;send 70.0 all;");
  sent(AIR_US);
  after(0, "70 sent;send channel;");
  sent(1);
  after(0, "3 sent;send hand;");
  sent(1);
  after(0, "4 sent;send auto spare;");
  sent(1);
  after(0, "5 sent;");

  /* All that is left is the wait of the text */

  assert_int_equal(g_wake, WAIT_ALL);
}

/****************************************************************************
 * Name: test_queue_when
 *
 * Description:
 *   A packet goes when it is due, and what is due before it is not held
 *   back: a receipt 200 ms after the text, a returned path 500 ms.
 *
 ****************************************************************************/

static void test_queue_when(void **state)
{
  packet_at(MC_QUEUE_REPLY, 1, "path", g_now + 500);
  packet_at(MC_QUEUE_REPLY, 2, "receipt", g_now + 200);
  packet(MC_QUEUE_ADVERT, 3, "hand");
  after(0, "send hand;");
  sent(1);
  after(0, "3 sent;");
  when_due(200, "send receipt;");
  sent(1);
  after(0, "2 sent;");
  when_due(300, "send path;");
  sent(1);
  after(0, "1 sent;");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);
}

/****************************************************************************
 * Name: test_queue_dm_everyone
 *
 * Description:
 *   A text to a node with no way known: three tries to everyone, each 500
 *   ms and 16 times the air after the one before went out, whichever
 *   packet's length that is; SENT told once; then it failed.
 *
 ****************************************************************************/

static void test_queue_dm_everyone(void **state)
{
  dm(70);
  after(0, "send 70.0 all;");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);
  after(2500, "");                /* Radio waited for the channel */
  sent(AIR_US);
  after(0, "70 sent;");
  when_due(5364, "send 70.1 all;");
  sent(1123000);
  after(0, "");
  when_due(500 + 16 * 1123, "send 70.2 all;");
  sent(1123999);
  after(0, "");
  when_due(500 + 16 * 1123, "70 failed NO_ANSWER;");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);
}

/****************************************************************************
 * Name: test_queue_dm_way
 *
 * Description:
 *   With a way known: two tries along it, each waiting for 6 times the air
 *   and 250 ms for each hop and one more, and 500 ms; then the way is
 *   dropped, and the third goes to everyone, with the wait of one to
 *   everyone.
 *
 ****************************************************************************/

static void test_queue_dm_way(void **state)
{
  /* A neighbour: a way of no hops */

  g_hops[7] = 0;
  dm(70);
  after(0, "send 70.0 way;");
  sent(AIR_US);
  after(0, "70 sent;");
  when_due(500 + (6 * 304 + 250), "send 70.1 way;");
  sent(AIR_US);
  after(0, "");
  when_due(2574, "unroute 7;send 70.2 all;");
  sent(AIR_US);
  after(0, "");
  when_due(WAIT_ALL, "70 failed NO_ANSWER;");

  /* The next text knows no way */

  dm(71);
  after(0, "send 71.0 all;");
  sent(AIR_US);
  after(0, "71 sent;");
  mc_queue_give_up(&g_queue, 71);

  /* 2 hops, and the most there are */

  g_hops[8] = 2;
  dm(80);
  after(0, "send 80.0 way;");
  sent(AIR_US);
  after(0, "80 sent;");
  when_due(500 + (6 * 304 + 250) * 3, "send 80.1 way;");
  mc_queue_give_up(&g_queue, 80);
  sent(AIR_US);

  g_hops[9] = 63;
  dm(90);
  after(0, "send 90.0 way;");
  sent(1123000);
  after(0, "90 sent;");
  when_due(500 + (6 * 1123 + 250) * 64, "send 90.1 way;");
}

/****************************************************************************
 * Name: test_queue_route
 *
 * Description:
 *   A way learned while a text waits: its next try goes along it.  One
 *   learned after the way that failed is not dropped with it: the third try
 *   goes to everyone, and the next text along the new way.
 *
 ****************************************************************************/

static void test_queue_route(void **state)
{
  dm(70);
  after(0, "send 70.0 all;");
  sent(AIR_US);
  after(0, "70 sent;");

  g_hops[7] = 1;
  mc_queue_route(&g_queue, node(7));
  after(0, "");
  when_due(WAIT_ALL, "send 70.1 way;");
  sent(AIR_US);
  after(0, "");
  assert_int_equal(g_wake, 500 + (6 * 304 + 250) * 2);

  /* That one failed the text, and is dropped */

  after(g_wake, "unroute 7;send 70.2 all;");
  sent(AIR_US);
  after(0, "");
  after(WAIT_ALL, "70 failed NO_ANSWER;");

  /* The second try's way, and a newer one before the third */

  g_hops[7] = 3;
  dm(71);
  after(0, "send 71.0 way;");
  sent(AIR_US);
  after(0, "71 sent;");
  after(g_wake, "send 71.1 way;");
  sent(AIR_US);
  after(0, "");
  g_hops[7] = 0;
  mc_queue_route(&g_queue, node(8));      /* Another node's */
  mc_queue_route(&g_queue, node(7));
  after(g_wake, "send 71.2 all;");
  sent(AIR_US);
  after(0, "");
  after(g_wake, "71 failed NO_ANSWER;");
  dm(72);
  after(0, "send 72.0 way;");

  /* Another node's way changes nothing here */

  sent(AIR_US);
  after(0, "72 sent;");
  after(g_wake, "send 72.1 way;");
  sent(AIR_US);
  mc_queue_route(&g_queue, node(8));
  after(0, "");
  after(g_wake, "unroute 7;send 72.2 all;");
}

/****************************************************************************
 * Name: test_queue_receipt
 *
 * Description:
 *   A receipt of any of the tries delivers the text, and the rest is not
 *   sent; one that nobody waits for does nothing.
 *
 ****************************************************************************/

static void test_queue_receipt(void **state)
{
  dm(70);
  dm(80);
  after(0, "send 70.0 all;");
  sent(AIR_US);
  after(0, "70 sent;send 80.0 all;");
  sent(AIR_US);
  after(0, "80 sent;");
  assert_false(heard(70, 1));             /* Not sent yet */
  assert_false(heard(90, 0));
  after(0, "");

  /* The first try's, during the wait after the second */

  after(WAIT_ALL, "send 70.1 all;");
  sent(AIR_US);
  after(0, "send 80.1 all;");
  sent(AIR_US);
  after(1000, "");
  assert_true(heard(70, 0));
  assert_false(heard(70, 1));             /* It has one already */
  after(0, "70 delivered;");
  assert_false(heard(70, 0));
  assert_false(heard(70, 1));

  /* The second's, just before the wait ends */

  after(WAIT_ALL - 1001, "");
  assert_true(heard(80, 1));
  after(1, "80 delivered;");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);

  /* The third's */

  dm(90);
  after(0, "send 90.0 all;");
  sent(AIR_US);
  after(0, "90 sent;");
  after(WAIT_ALL, "send 90.1 all;");
  sent(AIR_US);
  after(0, "");
  after(WAIT_ALL, "send 90.2 all;");
  sent(AIR_US);
  after(0, "");
  assert_true(heard(90, 2));
  after(0, "90 delivered;");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);
}

/****************************************************************************
 * Name: test_queue_receipt_early
 *
 * Description:
 *   A receipt that comes before Radio's own answer: the text was sent, then
 *   delivered; and the answer, when it comes, is of nothing any more.  One
 *   for a try on its way leaves the next packet waiting for that answer.
 *
 ****************************************************************************/

static void test_queue_receipt_early(void **state)
{
  dm(70);
  packet(MC_QUEUE_CHANNEL, 3, "channel");
  after(0, "send 70.0 all;");
  assert_true(heard(70, 0));
  after(0, "70 sent;70 delivered;");
  assert_true(mc_queue_sending(&g_queue));
  sent(AIR_US);
  after(0, "send channel;");
  sent(1);
  after(0, "3 sent;");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);

  /* Both before the queue is run: the receipt counts, whatever Radio says */

  dm(71);
  after(0, "send 71.0 all;");
  assert_true(heard(71, 0));
  refused(BUSY);
  after(0, "71 sent;71 delivered;");
}

/****************************************************************************
 * Name: test_queue_receipt_unsent
 *
 * Description:
 *   A receipt of a try that Radio kept back is nobody's, in the wait after
 *   it and once the text failed: only what went out can be answered.  One
 *   that the radio failed on, or that Radio did not answer for, may have
 *   gone out.
 *
 ****************************************************************************/

static void test_queue_receipt_unsent(void **state)
{
  static const int back[] =
  {
    BUSY, AIR_TIME
  };

  static const int gone[] =
  {
    SILENT, FAILED
  };

  size_t i;

  /* Kept back, out, kept back */

  for (i = 0; i < COUNT(back); i++)
    {
      dm(70);
      after(0, "send 70.0 all;");
      refused(BUSY);
      assert_false(heard(70, 0));
      after(0, "");
      after(g_wake, "send 70.1 all;");
      sent(AIR_US);
      after(0, "70 sent;");
      after(WAIT_ALL, "send 70.2 all;");
      refused(back[i]);
      assert_false(heard(70, 0));
      assert_false(heard(70, 2));
      after(0, "");
      after(WAIT_ALL, "70 failed NO_ANSWER;");
      assert_false(heard(70, 0));
      assert_false(heard(70, 2));
      after(0, "");
      assert_true(heard(70, 1));
      after(0, "70 delivered;");
    }

  for (i = 0; i < COUNT(gone); i++)
    {
      dm(71);
      after(0, "send 71.0 all;");
      sent(AIR_US);
      after(0, "71 sent;");
      after(WAIT_ALL, "send 71.1 all;");
      refused(gone[i]);
      after(0, "");
      assert_true(heard(71, 1));
      after(0, "71 delivered;");
    }

  /* The same try again, Radio at work or not open the first time */

  dm(72);
  after(0, "send 72.0 all;");
  refused(SENDING);
  assert_false(heard(72, 0));
  after(200, "send 72.0 all;");
  refused(NOT_OPEN);
  assert_false(heard(72, 0));
  mc_queue_radio(&g_queue, true);
  after(0, "send 72.0 all;");
  sent(AIR_US);
  after(0, "72 sent;");
  assert_true(heard(72, 0));
  after(0, "72 delivered;");
}

/****************************************************************************
 * Name: test_queue_receipt_zeros
 *
 * Description:
 *   Four zeros can be a receipt: they are nobody's as long as no text
 *   waits for them, and a text's when one does.
 *
 ****************************************************************************/

static void test_queue_receipt_zeros(void **state)
{
  static const uint8_t zeros[MC_QUEUE_RECEIPT];

  assert_null(mc_queue_receipt(&g_queue, zeros, g_now));
  dm(70);
  assert_null(mc_queue_receipt(&g_queue, zeros, g_now));
  after(0, "send 70.0 all;");
  sent(AIR_US);
  after(0, "70 sent;");
  assert_null(mc_queue_receipt(&g_queue, zeros, g_now));
  mc_queue_give_up(&g_queue, 70);

  g_receipt = 0;
  fail_dm(70);
  assert_non_null(mc_queue_receipt(&g_queue, zeros, g_now));
  after(0, "70 delivered;");
  assert_null(mc_queue_receipt(&g_queue, zeros, g_now));
}

/****************************************************************************
 * Name: test_queue_late
 *
 * Description:
 *   A receipt that comes after the text failed still delivers it, for 10
 *   minutes, whichever try's it is, and once.
 *
 ****************************************************************************/

static void test_queue_late(void **state)
{
  fail_dm(70);
  after(10 * MINUTE - 1, "");
  assert_true(heard(70, 1));
  assert_false(heard(70, 1));
  after(0, "70 delivered;");
  assert_false(heard(70, 0));
  after(0, "");

  fail_dm(71);
  after(10 * MINUTE, "");
  assert_false(heard(71, 0));
  after(0, "");

  /* Given up since, or all dropped: over for good */

  fail_dm(72);
  mc_queue_give_up(&g_queue, 72);
  assert_false(heard(72, 0));
  fail_dm(73);
  mc_queue_drop(&g_queue);
  assert_false(heard(73, 0));

  /* While another text to the same node is under way */

  fail_dm(74);
  dm(75);
  after(0, "send 75.0 all;");
  assert_true(heard(74, 2));
  after(0, "74 delivered;");
  assert_true(heard(75, 0));
  after(0, "75 sent;75 delivered;");
}

/****************************************************************************
 * Name: test_queue_late_full
 *
 * Description:
 *   The last 16 texts that failed are kept so: a 17th takes the place of
 *   the oldest.
 *
 ****************************************************************************/

static void test_queue_late_full(void **state)
{
  uint32_t order;

  for (order = 10; order < 26; order++)
    {
      fail_dm(order);
    }

  assert_true(heard(10, 0));      /* 10's place is free then */
  after(0, "10 delivered;");
  fail_dm(26);
  assert_true(heard(11, 0));
  after(0, "11 delivered;");
  fail_dm(27);
  fail_dm(28);
  assert_false(heard(12, 0));
  assert_true(heard(13, 0));
  assert_true(heard(28, 0));
}

/****************************************************************************
 * Name: test_queue_one_a_node
 *
 * Description:
 *   One text at a time to a node, in the order they came, and up to four
 *   nodes at once; four texts in all, a channel's among them.
 *
 ****************************************************************************/

static void test_queue_one_a_node(void **state)
{
  dm(70);
  dm(71);
  dm(80);
  dm(72);
  assert_int_equal(mc_queue_dm(&g_queue, 90, node(9), g_now), -ENOSPC);
  assert_int_equal(mc_queue_packet(&g_queue, MC_QUEUE_CHANNEL, 91,
                                   (FAR const uint8_t *)"c", 1, 0, g_now),
                   -ENOSPC);
  packet(MC_QUEUE_REPLY, 1, "receipt");

  after(0, "send receipt;");
  sent(1);
  after(0, "1 sent;send 70.0 all;");
  sent(AIR_US);
  after(0, "70 sent;send 80.0 all;");
  sent(AIR_US);
  after(0, "80 sent;");
  assert_true(heard(80, 0));
  after(0, "80 delivered;");
  assert_int_equal(g_wake, WAIT_ALL);

  /* 71 begins once 70 is over, however that ends; and 72 after it */

  assert_true(heard(70, 0));
  after(0, "70 delivered;send 71.0 all;");
  sent(AIR_US);
  after(0, "71 sent;");
  after(WAIT_ALL, "send 71.1 all;");
  sent(AIR_US);
  after(0, "");
  after(WAIT_ALL, "send 71.2 all;");
  sent(AIR_US);
  after(0, "");
  when_due(WAIT_ALL, "71 failed NO_ANSWER;send 72.0 all;");
  refused(AIR_TIME);
  after(0, "72 failed AIR_TIME;");

  /* Four nodes at once */

  dm(10);
  dm(20);
  dm(30);
  dm(40);
  after(0, "send 10.0 all;");
  sent(AIR_US);
  after(10, "10 sent;send 20.0 all;");
  sent(AIR_US);
  after(10, "20 sent;send 30.0 all;");
  sent(AIR_US);
  after(10, "30 sent;send 40.0 all;");
  sent(AIR_US);
  after(10, "40 sent;");
  when_due(WAIT_ALL - 40, "send 10.1 all;");
  after(20, "");
  sent(AIR_US);

  /* 20, 30 are due by now, the one due first goes first */

  after(0, "send 20.1 all;");
}

/****************************************************************************
 * Name: test_queue_reply_soon
 *
 * Description:
 *   A text to a node lets a reply go first that is due in half a second at
 *   most, its later tries too, and goes right after it.  Not one due later,
 *   and a channel's text waits for none.
 *
 ****************************************************************************/

static void test_queue_reply_soon(void **state)
{
  g_hops[7] = 0;
  dm(70);
  dm(71);
  after(0, "send 70.0 way;");
  sent(AIR_US);
  after(400, "70 sent;");

  /* Its receipt came in a returned path, and ours goes back */

  assert_true(heard(70, 0));
  packet_at(MC_QUEUE_REPLY, 1, "path", g_now + 500);
  after(0, "70 delivered;");
  when_due(500, "send path;");
  sent(AIR_US);
  after(0, "1 sent;send 71.0 way;");
  sent(AIR_US);
  after(0, "71 sent;");

  /* The next try's time comes while one is due soon */

  packet_at(MC_QUEUE_REPLY, 2, "receipt", g_now + WAIT_NEAR + 1);
  packet_at(MC_QUEUE_CHANNEL, 91, "channel", g_now + WAIT_NEAR);
  when_due(WAIT_NEAR, "send channel;");
  sent(1);
  after(0, "91 sent;");
  when_due(1, "send receipt;");
  sent(1);
  after(0, "2 sent;send 71.1 way;");
  sent(AIR_US);
  assert_true(heard(71, 1));

  packet_at(MC_QUEUE_REPLY, 3, "later", g_now + 501);
  dm(72);
  after(0, "71 delivered;send 72.0 way;");
}

/****************************************************************************
 * Name: test_queue_room
 *
 * Description:
 *   Twelve packets of the other kinds, and always room for the texts; the
 *   longest packet Radio takes, and none longer nor empty.
 *
 ****************************************************************************/

static void test_queue_room(void **state)
{
  uint8_t data[MC_QUEUE_DATA + 1];
  int i;

  memset(data, 'x', sizeof(data));
  assert_int_equal(mc_queue_packet(&g_queue, MC_QUEUE_ADVERT, 1, data,
                                   sizeof(data), 0, g_now), -EINVAL);
  assert_int_equal(mc_queue_packet(&g_queue, MC_QUEUE_ADVERT, 1, data, 0, 0,
                                   g_now), -EINVAL);
  assert_int_equal(mc_queue_packet(&g_queue, MC_QUEUE_DM, 1, data, 1, 0,
                                   g_now), -EINVAL);
  assert_int_equal(mc_queue_packet(&g_queue, MC_QUEUE_UPKEEP + 1, 1, data, 1,
                                   0, g_now), -EINVAL);

  for (i = 0; i < MC_QUEUE_PACKETS; i++)
    {
      assert_int_equal(mc_queue_packet(&g_queue, i % 2 == 0 ?
                                       MC_QUEUE_UPKEEP : MC_QUEUE_ADVERT, i,
                                       data, MC_QUEUE_DATA, 0, g_now), 0);
    }

  assert_int_equal(mc_queue_packet(&g_queue, MC_QUEUE_REPLY, 1, data, 1, 0,
                                   g_now), -ENOSPC);
  dm(70);
  dm(71);
  dm(72);
  packet(MC_QUEUE_CHANNEL, 3, "channel");
  assert_int_equal(mc_queue_dm(&g_queue, 80, node(8), g_now), -ENOSPC);

  after(0, "send 70.0 all;");
  sent(AIR_US);
  after(0, "70 sent;send channel;");
  sent(1);
  g_now += 1;
  mc_queue_run(&g_queue, g_now);
  assert_int_equal(strlen(g_log), strlen("3 sent;send ;") + MC_QUEUE_DATA);
}

/****************************************************************************
 * Name: test_queue_refused_text
 *
 * Description:
 *   A DM's first try and a channel's text, refused, but for a busy channel:
 *   failed, and why; a DM that Radio did not answer for may have gone out,
 *   and goes on.
 *
 ****************************************************************************/

static void test_queue_refused_text(void **state)
{
  static const struct refusal_s rows[] =
  {
    { AIR_TIME, 90, "70 failed AIR_TIME 90;", "3 failed AIR_TIME 90;" },
    { AIR_TIME, 0, "70 failed AIR_TIME;", "3 failed AIR_TIME;" },
    { NO_PLAN, 0, "70 failed NOT_ALLOWED;", "3 failed NOT_ALLOWED;" },
    { AIRPLANE, 0, "70 failed NOT_ALLOWED;", "3 failed NOT_ALLOWED;" },
    { SILENT, 0, "70 sent;", "3 failed RADIO;" },
    { BAND, 0, "70 failed RADIO;", "3 failed RADIO;" },
    { POWER, 0, "70 failed RADIO;", "3 failed RADIO;" },
    { CONFIG, 0, "70 failed RADIO;", "3 failed RADIO;" },
    { FAILED, 0, "70 failed RADIO;", "3 failed RADIO;" },
    { 99, 0, "70 failed RADIO;", "3 failed RADIO;" },
  };

  size_t i;

  for (i = 0; i < COUNT(rows); i++)
    {
      dm(70);
      after(0, "send 70.0 all;");
      refused_for(rows[i].code, rows[i].wait_s);
      after(0, rows[i].first);

      /* One that failed so is not waited for */

      assert_int_equal(heard(70, 0), rows[i].code == SILENT);
      after(0, rows[i].code == SILENT ? "70 delivered;" : "");
      assert_int_equal(g_wake, MC_QUEUE_IDLE);

      packet(MC_QUEUE_CHANNEL, 3, "channel");
      after(0, "send channel;");
      refused_for(rows[i].code, rows[i].wait_s);
      after(0, rows[i].second);
      assert_int_equal(g_wake, MC_QUEUE_IDLE);
    }
}

/****************************************************************************
 * Name: test_queue_busy_dm
 *
 * Description:
 *   A DM that finds the channel busy has used a try, and goes again after
 *   the wait of one that went out.  With the channel busy each time it
 *   fails for that, at once: no receipt can come.  One that went out in the
 *   end is told as sent then, and waited for as any other.
 *
 ****************************************************************************/

static void test_queue_busy_dm(void **state)
{
  dm(70);
  dm(71);
  dm(80);
  after(0, "send 70.0 all;");

  /* No packet's air time is known yet: a second */

  refused_for(BUSY, 90);
  after(0, "send 80.0 all;");
  sent(AIR_US);
  after(0, "80 sent;");
  assert_true(heard(80, 0));
  after(0, "80 delivered;");
  when_due(500 + 16 * 1000, "send 70.1 all;");
  refused(BUSY);
  after(0, "");

  /* 80's, then: the last packet that went out */

  when_due(WAIT_ALL, "send 70.2 all;");
  refused(BUSY);
  after(0, "70 failed CHANNEL_BUSY;send 71.0 all;");
  assert_false(heard(70, 0));
  assert_false(heard(70, 2));

  refused(BUSY);
  after(0, "");
  when_due(WAIT_ALL, "send 71.1 all;");
  sent(400000);
  after(0, "71 sent;");
  when_due(500 + 16 * 400, "send 71.2 all;");
  refused(BUSY);
  after(0, "");
  when_due(500 + 16 * 400, "71 failed NO_ANSWER;");
  assert_true(heard(71, 1));
  after(0, "71 delivered;");

  /* Radio still at work for 3 s is as a busy channel, each time anew */

  dm(72);
  after(0, "send 72.0 all;");
  refused(SENDING);
  after(3000, "send 72.0 all;");
  refused(SENDING);
  after(0, "");
  after(500 + 16 * 400, "send 72.1 all;");
  refused(SENDING);
  after(0, "");
  after(3000, "send 72.1 all;");
  sent(AIR_US);
  after(0, "72 sent;");
  assert_true(heard(72, 1));
  after(0, "72 delivered;");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);
}

/****************************************************************************
 * Name: test_queue_busy_then
 *
 * Description:
 *   After a busy channel, a DM of which nothing went out yet is refused for
 *   anything else as at its first try.
 *
 ****************************************************************************/

static void test_queue_busy_then(void **state)
{
  static const struct refusal_s rows[] =
  {
    { AIR_TIME, 90, "70 failed AIR_TIME 90;", "3 failed AIR_TIME 90;" },
    { NO_PLAN, 0, "70 failed NOT_ALLOWED;", "3 failed NOT_ALLOWED;" },
    { AIRPLANE, 0, "70 failed NOT_ALLOWED;", "3 failed NOT_ALLOWED;" },
    { SILENT, 0, "70 sent;", "3 failed RADIO;" },
    { BAND, 0, "70 failed RADIO;", "3 failed RADIO;" },
    { FAILED, 0, "70 failed RADIO;", "3 failed RADIO;" },
  };

  char want[32];
  size_t i;
  int busy;
  int n;

  for (i = 0; i < 2 * COUNT(rows); i++)
    {
      busy = 1 + i % 2;
      dm(70);
      after(0, "send 70.0 all;");
      for (n = 1; n <= busy; n++)
        {
          refused(BUSY);
          after(0, "");
          snprintf(want, sizeof(want), "send 70.%d all;", n);
          after(g_wake, want);
        }

      refused_for(rows[i / 2].code, rows[i / 2].wait_s);
      after(0, rows[i / 2].first);
      mc_queue_give_up(&g_queue, 70);

      packet(MC_QUEUE_CHANNEL, 3, "channel");
      after(0, "send channel;");
      for (n = 1; n <= busy; n++)
        {
          refused(BUSY);
          after(0, "");
          after(g_wake, "send channel;");
        }

      refused_for(rows[i / 2].code, rows[i / 2].wait_s);
      after(0, rows[i / 2].second);
      assert_int_equal(g_wake, MC_QUEUE_IDLE);
    }
}

/****************************************************************************
 * Name: test_queue_busy_way
 *
 * Description:
 *   A busy channel says nothing of the way to the node: the wait is that
 *   way's, and only a way that a try went along is dropped with the third.
 *
 ****************************************************************************/

static void test_queue_busy_way(void **state)
{
  g_hops[7] = 2;
  dm(70);
  after(0, "send 70.0 way;");
  refused(BUSY);
  after(0, "");
  when_due(500 + (6 * 1000 + 250) * 3, "send 70.1 way;");
  refused(BUSY);
  after(0, "");
  when_due(500 + (6 * 1000 + 250) * 3, "send 70.2 all;");
  sent(AIR_US);
  after(0, "70 sent;");
  when_due(WAIT_ALL, "70 failed NO_ANSWER;");

  /* Busy, then along it; and the other way round */

  dm(71);
  after(0, "send 71.0 way;");
  refused(BUSY);
  after(0, "");
  after(g_wake, "send 71.1 way;");
  sent(AIR_US);
  after(0, "71 sent;");
  after(g_wake, "unroute 7;send 71.2 all;");
  mc_queue_give_up(&g_queue, 71);
  sent(AIR_US);

  g_hops[7] = 0;
  dm(72);
  after(0, "send 72.0 way;");
  sent(AIR_US);
  after(0, "72 sent;");
  after(g_wake, "send 72.1 way;");
  refused(BUSY);
  after(0, "");
  after(g_wake, "unroute 7;send 72.2 all;");
  mc_queue_give_up(&g_queue, 72);
  sent(AIR_US);

  /* A way learned while Radio has the try that goes along the old one */

  g_hops[7] = 1;
  dm(73);
  after(0, "send 73.0 way;");
  refused(BUSY);
  after(0, "");
  after(g_wake, "send 73.1 way;");
  g_hops[7] = 0;
  mc_queue_route(&g_queue, node(7));
  sent(AIR_US);
  after(0, "73 sent;");
  after(g_wake, "send 73.2 all;");
}

/****************************************************************************
 * Name: test_queue_busy_channel
 *
 * Description:
 *   A text into a channel that finds the channel busy goes again too, three
 *   times in all, after the waits of a DM to everyone.  The texts into
 *   channels stay in their order; all else goes meanwhile.
 *
 ****************************************************************************/

static void test_queue_busy_channel(void **state)
{
  packet(MC_QUEUE_CHANNEL, 3, "one");
  packet(MC_QUEUE_CHANNEL, 4, "two");
  packet(MC_QUEUE_CHANNEL, 5, "three");
  packet(MC_QUEUE_ADVERT, 9, "hand");
  after(0, "send one;");
  refused(BUSY);
  after(0, "send hand;");
  sent(AIR_US);
  dm(70);
  after(0, "9 sent;send 70.0 all;");
  sent(AIR_US);
  after(0, "70 sent;");
  assert_true(heard(70, 0));
  after(0, "70 delivered;");
  when_due(500 + 16 * 1000, "send one;");
  sent(AIR_US);
  after(0, "3 sent;send two;");
  refused(BUSY);
  after(0, "");
  when_due(WAIT_ALL, "send two;");
  refused(BUSY);
  after(0, "");
  when_due(WAIT_ALL, "send two;");
  refused(BUSY);
  after(0, "4 failed CHANNEL_BUSY;send three;");

  /* Given up in its wait, and the next one begins */

  refused(BUSY);
  packet(MC_QUEUE_CHANNEL, 6, "four");
  after(0, "");
  after(1000, "");
  mc_queue_give_up(&g_queue, 5);
  after(0, "send four;");

  /* The radio away: the wait runs on */

  refused(BUSY);
  mc_queue_radio(&g_queue, false);
  after(WAIT_ALL, "");
  mc_queue_radio(&g_queue, true);
  after(0, "send four;");
  sent(1);
  after(0, "6 sent;");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);
}

/****************************************************************************
 * Name: test_queue_refused_try
 *
 * Description:
 *   A DM's second and third try, refused: used, and waited for as if it had
 *   gone out, with the air time of the one before; but for want of a region
 *   or in airplane mode it is over.
 *
 ****************************************************************************/

static void test_queue_refused_try(void **state)
{
  static const int used[] =
  {
    BUSY, AIR_TIME, SILENT, BAND, POWER, CONFIG, FAILED
  };

  static const int over[] =
  {
    NO_PLAN, AIRPLANE
  };

  size_t i;

  for (i = 0; i < COUNT(used); i++)
    {
      g_hops[7] = 1;
      dm(70);
      after(0, "send 70.0 way;");
      sent(AIR_US);
      after(0, "70 sent;");

      /* Another packet's air time is not its own */

      packet(MC_QUEUE_REPLY, 1, "receipt");
      after(0, "send receipt;");
      sent(242000);
      after(0, "1 sent;");

      after(500 + (6 * 304 + 250) * 2, "send 70.1 way;");
      after(3000, "");
      refused_for(used[i], 60);
      after(0, "");
      when_due(500 + (6 * 304 + 250) * 2, "unroute 7;send 70.2 all;");
      refused_for(used[i], 60);
      after(0, "");
      when_due(WAIT_ALL, "70 failed NO_ANSWER;");
      assert_true(heard(70, 0));
      after(0, "70 delivered;");
    }

  for (i = 0; i < 2 * COUNT(over); i++)
    {
      dm(70);
      after(0, "send 70.0 all;");
      sent(AIR_US);
      after(0, "70 sent;");
      after(WAIT_ALL, "send 70.1 all;");
      if (i >= COUNT(over))
        {
          sent(AIR_US);
          after(0, "");
          after(WAIT_ALL, "send 70.2 all;");
        }

      refused(over[i % COUNT(over)]);
      after(0, "70 failed NOT_ALLOWED;");
      assert_false(heard(70, 0));
      assert_int_equal(g_wake, MC_QUEUE_IDLE);
    }
}

/****************************************************************************
 * Name: test_queue_refused_packet
 *
 * Description:
 *   A receipt refused is dropped, whatever for; an advert by hand has
 *   failed, and why.
 *
 ****************************************************************************/

static void test_queue_refused_packet(void **state)
{
  static const struct refusal_s rows[] =
  {
    { BUSY, 0, "1 failed CHANNEL_BUSY;", "2 failed CHANNEL_BUSY;" },
    { AIR_TIME, 90, "1 failed AIR_TIME 90;", "2 failed AIR_TIME 90;" },
    { NO_PLAN, 0, "1 failed NOT_ALLOWED;", "2 failed NOT_ALLOWED;" },
    { AIRPLANE, 0, "1 failed NOT_ALLOWED;", "2 failed NOT_ALLOWED;" },
    { SILENT, 0, "1 failed RADIO;", "2 failed RADIO;" },
    { CONFIG, 0, "1 failed RADIO;", "2 failed RADIO;" },
  };

  size_t i;

  for (i = 0; i < COUNT(rows); i++)
    {
      packet(MC_QUEUE_ADVERT, 2, "hand");
      packet(MC_QUEUE_REPLY, 1, "receipt");
      after(0, "send receipt;");
      refused_for(rows[i].code, rows[i].wait_s);
      mc_queue_run(&g_queue, g_now);
      assert_int_equal(strncmp(g_log, rows[i].first,
                               strlen(rows[i].first)), 0);
      assert_string_equal(g_log + strlen(rows[i].first), "send hand;");
      g_log[0] = '\0';
      refused_for(rows[i].code, rows[i].wait_s);
      after(0, rows[i].second);
      assert_int_equal(g_wake, MC_QUEUE_IDLE);
    }
}

/****************************************************************************
 * Name: test_queue_upkeep_busy
 *
 * Description:
 *   An automatic advert that finds the channel busy goes again in a
 *   minute, five times at most, then not before it is next due.
 *
 ****************************************************************************/

static void test_queue_upkeep_busy(void **state)
{
  int i;

  packet(MC_QUEUE_UPKEEP, 5, "auto");
  after(0, "send auto spare;");
  for (i = 0; i < 5; i++)
    {
      refused(BUSY);
      after(0, "");
      when_due(MINUTE, "send auto spare;");
    }

  refused(BUSY);
  after(0, "5 failed CHANNEL_BUSY;");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);

  /* And one that finds it clear in the end */

  packet(MC_QUEUE_UPKEEP, 6, "auto");
  after(0, "send auto spare;");
  refused(BUSY);
  after(0, "");
  after(MINUTE, "send auto spare;");
  sent(1);
  after(0, "6 sent;");
}

/****************************************************************************
 * Name: test_queue_upkeep_air
 *
 * Description:
 *   One with no air time left goes when it fits, however often that is put
 *   off; one that never fits, or that the radio fails, is over.
 *
 ****************************************************************************/

static void test_queue_upkeep_air(void **state)
{
  int i;

  packet(MC_QUEUE_UPKEEP, 5, "auto");
  after(0, "send auto spare;");
  for (i = 0; i < 8; i++)
    {
      refused_for(AIR_TIME, 1200);
      after(0, "");
      when_due(20 * MINUTE, "send auto spare;");
    }

  refused_for(AIR_TIME, 0);
  after(0, "5 failed AIR_TIME;");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);

  packet(MC_QUEUE_UPKEEP, 6, "auto");
  after(0, "send auto spare;");
  refused(SILENT);
  after(0, "6 failed RADIO;");

  packet(MC_QUEUE_UPKEEP, 7, "auto");
  after(0, "send auto spare;");
  refused(POWER);
  after(0, "7 failed RADIO;");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);
}

/****************************************************************************
 * Name: test_queue_upkeep_not_allowed
 *
 * Description:
 *   In airplane mode, or with no region, an automatic advert waits until
 *   the topic says that it is over, and nothing else waits for it.
 *
 ****************************************************************************/

static void test_queue_upkeep_not_allowed(void **state)
{
  packet(MC_QUEUE_UPKEEP, 5, "auto");
  after(0, "send auto spare;");
  refused(AIRPLANE);
  after(0, "");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);
  after(60 * MINUTE, "");

  packet(MC_QUEUE_ADVERT, 4, "hand");
  after(0, "send hand;");
  sent(1);
  after(0, "4 sent;");

  mc_queue_allowed(&g_queue);
  after(0, "send auto spare;");
  refused(NO_PLAN);
  after(0, "");
  mc_queue_allowed(&g_queue);
  after(0, "send auto spare;");
  sent(1);
  after(0, "5 sent;");
}

/****************************************************************************
 * Name: test_queue_sending
 *
 * Description:
 *   Radio still at work on a send or its set-up: the same again after 200
 *   ms, for 3 s, then as on a busy channel (a DM and a channel's text:
 *   test_queue_busy_dm); and what is more urgent goes first meanwhile.
 *
 ****************************************************************************/

static void test_queue_sending(void **state)
{
  static const struct again_s rows[] =
  {
    { MC_QUEUE_REPLY, "send p;", "1 failed CHANNEL_BUSY;" },
    { MC_QUEUE_ADVERT, "send p;", "1 failed CHANNEL_BUSY;" },
    { MC_QUEUE_UPKEEP, "send p spare;", "" },
  };

  size_t i;
  int n;

  for (i = 0; i < COUNT(rows); i++)
    {
      packet(rows[i].kind, 1, "p");
      after(0, rows[i].send);
      for (n = 0; n < 15; n++)
        {
          refused(SENDING);
          after(0, "");
          when_due(200, rows[i].send);
        }

      refused(SENDING);           /* 3 s after the first */
      after(0, rows[i].end);
      after(200, "");
    }

  /* The automatic one, as on a busy channel: a minute later, with 3 s more
   * of its own
   */

  when_due(MINUTE - 200, "send p spare;");
  refused(SENDING);
  after(0, "");
  when_due(200, "send p spare;");
  sent(1);
  after(0, "1 sent;");

  /* A DM's first try, and its second: used */

  dm(70);
  after(0, "send 70.0 all;");
  refused(SENDING);
  after(0, "");
  after(3000, "send 70.0 all;");
  refused(SENDING);
  after(0, "");
  mc_queue_give_up(&g_queue, 70);
  dm(71);
  after(0, "");                   /* Radio is at work still */
  when_due(200, "send 71.0 all;");
  refused(SENDING);
  after(0, "");
  after(200, "send 71.0 all;");
  sent(AIR_US);
  after(0, "71 sent;");
  after(WAIT_ALL, "send 71.1 all;");
  refused(SENDING);
  after(0, "");
  after(2999, "send 71.1 all;");
  refused(SENDING);
  after(0, "");
  after(200, "send 71.1 all;");
  refused(SENDING);
  after(0, "");
  after(200, "");
  when_due(WAIT_ALL - 200, "send 71.2 all;");
  mc_queue_drop(&g_queue);
  sent(1);

  /* A receipt that is due meanwhile goes before the text */

  dm(72);
  after(0, "send 72.0 all;");
  refused(SENDING);
  packet_at(MC_QUEUE_REPLY, 1, "receipt", g_now + 150);
  after(150, "");
  after(50, "send receipt;");
  sent(1);
  after(0, "1 sent;send 72.0 all;");
}

/****************************************************************************
 * Name: test_queue_sending_anew
 *
 * Description:
 *   The 3 s are of one stretch of Radio's work.  Once the radio was away, or
 *   another packet had another answer, they count anew; that the radio is
 *   open, said again, begins none.
 *
 ****************************************************************************/

static void test_queue_sending_anew(void **state)
{
  static const struct again_s rows[] =
  {
    { MC_QUEUE_REPLY, "send p;", "1 failed CHANNEL_BUSY;" },
    { MC_QUEUE_CHANNEL, "send p;", "" },
    { MC_QUEUE_ADVERT, "send p;", "1 failed CHANNEL_BUSY;" },
    { MC_QUEUE_DM, "send 70.0 all;", "" },
  };

  char want[64];
  size_t i;
  int way;

  /* Three ways past it: Radio says that the radio is not open, its stream
   * ends, a receipt goes out first, which it does not before another one
   */

  for (i = 0; i < COUNT(rows); i++)
    {
      for (way = 0; way < (rows[i].kind == MC_QUEUE_REPLY ? 2 : 3); way++)
        {
          if (rows[i].kind == MC_QUEUE_DM)
            {
              dm(70);
            }
          else
            {
              packet(rows[i].kind, 1, "p");
            }

          after(0, rows[i].send);
          refused(SENDING);
          after(0, "");
          if (way == 0)
            {
              after(200, rows[i].send);
              refused(NOT_OPEN);
            }
          else if (way == 1)
            {
              mc_queue_radio(&g_queue, false);
            }
          else
            {
              packet(MC_QUEUE_REPLY, 2, "receipt");
              after(200, "send receipt;");
            }

          after(4000, "");
          if (way < 2)
            {
              mc_queue_radio(&g_queue, true);
              after(0, rows[i].send);
            }
          else
            {
              sent(1);
              snprintf(want, sizeof(want), "2 sent;%s", rows[i].send);
              after(0, want);
            }

          refused(SENDING);
          after(0, "");
          when_due(200, rows[i].send);
          refused(SENDING);
          mc_queue_radio(&g_queue, true);
          after(2799, rows[i].send);
          refused(SENDING);
          after(0, "");
          mc_queue_radio(&g_queue, true);
          after(200, rows[i].send);
          refused(SENDING);
          after(0, rows[i].end);
          after(200, "");
          mc_queue_drop(&g_queue);
        }
    }
}

/****************************************************************************
 * Name: test_queue_send_fails
 *
 * Description:
 *   A call to Radio that could not be made is as Radio still at work.
 *
 ****************************************************************************/

static void test_queue_send_fails(void **state)
{
  g_send = -EBUSY;
  packet(MC_QUEUE_CHANNEL, 3, "channel");
  after(0, "send channel;");
  assert_false(mc_queue_sending(&g_queue));
  when_due(200, "send channel;");
  g_send = 0;
  when_due(200, "send channel;");
  sent(1);
  after(0, "3 sent;");

  g_send = -ENOTCONN;
  packet(MC_QUEUE_CHANNEL, 4, "channel");
  after(0, "send channel;");
  after(3000, "send channel;");
  assert_int_equal(g_wake, 500);
  mc_queue_give_up(&g_queue, 4);

  packet(MC_QUEUE_ADVERT, 5, "hand");
  after(500, "send hand;");
  after(3000, "send hand;5 failed CHANNEL_BUSY;");
}

/****************************************************************************
 * Name: test_queue_make_fails
 *
 * Description:
 *   A text whose packet cannot be made any more fails, and the next one
 *   goes.  After a try that went out too: no receipt of it is taken then,
 *   and no way is dropped of a node that has gone.
 *
 ****************************************************************************/

static void test_queue_make_fails(void **state)
{
  int tries;

  dm(70);
  packet(MC_QUEUE_CHANNEL, 3, "channel");
  g_make = -ENOENT;
  after(0, "70 failed BAD_PEER;send channel;");
  assert_false(heard(70, 0));
  sent(1);
  after(0, "3 sent;");

  /* Before the second try, and before the third */

  for (tries = 1; tries < MC_QUEUE_TRIES; tries++)
    {
      g_make    = 0;
      g_hops[7] = 0;
      dm(71);
      dm(72);
      after(0, "send 71.0 way;");
      sent(AIR_US);
      after(0, "71 sent;");
      if (tries == 2)
        {
          after(g_wake, "send 71.1 way;");
          sent(AIR_US);
          after(0, "");
        }

      g_make = -ENOENT;
      after(g_wake, "71 failed BAD_PEER;72 failed BAD_PEER;");
      assert_false(heard(71, 0));
      after(0, "");
      assert_int_equal(g_wake, MC_QUEUE_IDLE);
    }
}

/****************************************************************************
 * Name: test_queue_radio_away
 *
 * Description:
 *   The radio not open: nothing goes, the waits run on, and what waits goes
 *   when it is open again; but a receipt that has waited 10 s is dropped.
 *
 ****************************************************************************/

static void test_queue_radio_away(void **state)
{
  dm(70);
  after(0, "send 70.0 all;");
  sent(AIR_US);
  after(0, "70 sent;");

  /* Away in the middle of the wait, which ends meanwhile */

  mc_queue_radio(&g_queue, false);
  after(1000, "");
  packet(MC_QUEUE_CHANNEL, 3, "channel");
  packet(MC_QUEUE_ADVERT, 4, "hand");
  packet(MC_QUEUE_UPKEEP, 5, "auto");
  packet_at(MC_QUEUE_REPLY, 1, "receipt", g_now + 200);
  after(0, "");
  when_due(10200, "1 failed RADIO;");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);
  after(60 * MINUTE, "");

  packet(MC_QUEUE_REPLY, 2, "receipt");
  after(9999, "");
  mc_queue_radio(&g_queue, true);
  after(0, "send receipt;");
  sent(1);
  after(0, "2 sent;send 70.1 all;");

  /* Away in the middle of a send: Radio says so, and the try is not used */

  mc_queue_radio(&g_queue, false);
  after(100, "");
  refused(NOT_OPEN);
  after(0, "");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);
  mc_queue_radio(&g_queue, true);
  after(0, "send 70.1 all;");

  /* Radio's word comes before its stream's end */

  refused(NOT_OPEN);
  after(60 * MINUTE, "");
  mc_queue_radio(&g_queue, true);
  after(0, "send 70.1 all;");
  sent(AIR_US);
  after(0, "send channel;");

  /* It may have gone out: failed for a channel's; the wait of the text goes
   * on meanwhile, through the last one too
   */

  mc_queue_radio(&g_queue, false);
  refused(SILENT);
  after(0, "3 failed RADIO;");
  mc_queue_radio(&g_queue, true);
  after(0, "send hand;");
  sent(1);
  after(0, "4 sent;send auto spare;");
  sent(1);
  after(0, "5 sent;");
  after(WAIT_ALL, "send 70.2 all;");
  sent(AIR_US);
  mc_queue_radio(&g_queue, false);
  after(0, "");
  when_due(WAIT_ALL, "70 failed NO_ANSWER;");
}

/****************************************************************************
 * Name: test_queue_not_open
 *
 * Description:
 *   Every refusal that says the caller has not the radio waits for it, for
 *   a DM's first try and an advert too.
 *
 ****************************************************************************/

static void test_queue_not_open(void **state)
{
  static const int codes[] =
  {
    NOT_OPEN, PNUT_RADIO_ERROR_CODE_NO_RADIO, PNUT_RADIO_ERROR_CODE_BUSY,
    PNUT_RADIO_ERROR_CODE_OFF, PNUT_RADIO_ERROR_CODE_PERMISSION,
    PNUT_RADIO_ERROR_CODE_NOT_YET
  };

  size_t i;

  for (i = 0; i < COUNT(codes); i++)
    {
      dm(70);
      after(0, "send 70.0 all;");
      refused(codes[i]);
      after(MINUTE, "");
      mc_queue_radio(&g_queue, true);
      after(0, "send 70.0 all;");
      sent(AIR_US);
      after(0, "70 sent;");
      mc_queue_give_up(&g_queue, 70);

      packet(MC_QUEUE_UPKEEP, 5, "auto");
      after(0, "send auto spare;");
      refused(codes[i]);
      after(MINUTE, "");
      mc_queue_radio(&g_queue, true);
      after(0, "send auto spare;");
      sent(1);
      after(0, "5 sent;");
    }
}

/****************************************************************************
 * Name: test_queue_reply_late
 *
 * Description:
 *   A receipt that waits behind another packet for 10 s is dropped too, but
 *   not one that Radio has.
 *
 ****************************************************************************/

static void test_queue_reply_late(void **state)
{
  packet(MC_QUEUE_REPLY, 1, "receipt");
  after(0, "send receipt;");
  packet(MC_QUEUE_REPLY, 2, "path");
  after(0, "");
  when_due(10000, "2 failed RADIO;");
  after(5000, "");
  sent(1);
  after(0, "1 sent;");
}

/****************************************************************************
 * Name: test_queue_reply_past
 *
 * Description:
 *   A receipt whose time had passed before it was queued, its text long in
 *   the store: it goes at once, and its 10 s are from now.
 *
 ****************************************************************************/

static void test_queue_reply_past(void **state)
{
  packet_at(MC_QUEUE_REPLY, 1, "receipt", g_now - MINUTE);
  after(0, "send receipt;");
  sent(1);
  after(0, "1 sent;");

  mc_queue_radio(&g_queue, false);
  packet_at(MC_QUEUE_REPLY, 2, "receipt", 0);
  packet_at(MC_QUEUE_REPLY, 3, "path", g_now + 500);
  after(0, "");
  when_due(10000, "2 failed RADIO;");
  when_due(500, "3 failed RADIO;");
}

/****************************************************************************
 * Name: test_queue_no_answer
 *
 * Description:
 *   A first try that Radio did not answer for counts as sent, and waits
 *   with the last air time there was, another packet's here; without any,
 *   with a second.
 *
 ****************************************************************************/

static void test_queue_no_answer(void **state)
{
  dm(70);
  after(0, "send 70.0 all;");
  refused(SILENT);
  after(0, "70 sent;");
  when_due(500 + 16 * 1000, "send 70.1 all;");
  sent(400000);
  after(0, "");
  mc_queue_give_up(&g_queue, 70);

  dm(71);
  after(0, "send 71.0 all;");
  refused(SILENT);
  after(0, "71 sent;");
  when_due(500 + 16 * 400, "send 71.1 all;");
}

/****************************************************************************
 * Name: test_queue_give_up
 *
 * Description:
 *   A text given up, in its wait, on its way to Radio, or not begun: no
 *   more of it goes, nothing is told, and the next one to that node begins.
 *
 ****************************************************************************/

static void test_queue_give_up(void **state)
{
  dm(70);
  dm(71);
  dm(72);
  packet(MC_QUEUE_CHANNEL, 3, "channel");
  after(0, "send 70.0 all;");
  sent(AIR_US);
  after(0, "70 sent;send channel;");
  mc_queue_give_up(&g_queue, 3);
  mc_queue_give_up(&g_queue, 72);
  mc_queue_give_up(&g_queue, 99);         /* Nobody's */
  after(0, "");
  mc_queue_give_up(&g_queue, 70);
  assert_false(heard(70, 0));
  after(0, "");                           /* The channel's is with Radio */
  sent(1);
  after(0, "send 71.0 all;");

  /* On its way: what Radio says of it is nobody's, nor is it the next
   * one's
   */

  mc_queue_give_up(&g_queue, 71);
  dm(73);
  after(0, "");
  refused(BUSY);
  after(0, "send 73.0 all;");
  sent(AIR_US);
  after(0, "73 sent;");

  /* A receipt has come, not told yet */

  assert_true(heard(73, 0));
  mc_queue_give_up(&g_queue, 73);
  after(0, "");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);

  /* A packet of the caller's own numbering is no text */

  packet_at(MC_QUEUE_REPLY, 70, "receipt", g_now + 200);
  mc_queue_give_up(&g_queue, 70);
  after(200, "send receipt;");
}

/****************************************************************************
 * Name: test_queue_drop
 *
 * Description:
 *   Everything dropped: nothing is told or sent of it, and what comes after
 *   waits only for Radio's answer to the send under way.
 *
 ****************************************************************************/

static void test_queue_drop(void **state)
{
  dm(70);
  dm(80);
  packet(MC_QUEUE_CHANNEL, 3, "channel");
  packet(MC_QUEUE_REPLY, 1, "receipt");
  packet(MC_QUEUE_UPKEEP, 5, "auto");
  packet(MC_QUEUE_ADVERT, 4, "hand");
  after(0, "send receipt;");
  mc_queue_drop(&g_queue);
  after(MINUTE, "");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);

  dm(90);
  after(0, "");
  assert_true(mc_queue_sending(&g_queue));
  sent(1);
  after(0, "send 90.0 all;");
  sent(AIR_US);
  after(0, "90 sent;");

  /* An answer to nothing changes nothing */

  refused(NOT_OPEN);
  after(0, "");
  assert_int_equal(g_wake, WAIT_ALL);
  dm(91);
  dm(80);
  after(0, "send 80.0 all;");
}

/****************************************************************************
 * Name: test_queue_place_again
 *
 * Description:
 *   A text given up while Radio has it, and another in its place, the only
 *   one there was: Radio's answer is not taken for the new one's.
 *
 ****************************************************************************/

static void test_queue_place_again(void **state)
{
  int i;

  for (i = 0; i < MC_QUEUE_PACKETS; i++)
    {
      packet_at(MC_QUEUE_ADVERT, i, "hand", g_now + MINUTE);
    }

  dm(70);
  dm(71);
  dm(72);
  dm(80);
  after(0, "send 70.0 all;");
  mc_queue_give_up(&g_queue, 70);
  dm(90);
  refused(FAILED);
  after(0, "send 71.0 all;");
  refused(FAILED);
  after(0, "71 failed RADIO;send 72.0 all;");
  mc_queue_give_up(&g_queue, 72);
  mc_queue_give_up(&g_queue, 80);
  mc_queue_give_up(&g_queue, 90);
  packet(MC_QUEUE_CHANNEL, 3, "c");
  packet(MC_QUEUE_CHANNEL, 4, "d");
  packet(MC_QUEUE_CHANNEL, 5, "e");
  packet(MC_QUEUE_CHANNEL, 6, "f");
  sent(1);
  after(0, "send c;");
}

/****************************************************************************
 * Name: test_queue_call_back
 *
 * Description:
 *   What is told may be answered at once with another call: a text given
 *   up, everything dropped, a new text.
 *
 ****************************************************************************/

static void told_next(FAR const struct mc_queue_told_s *told)
{
  if (told->number == 70)
    {
      dm(71);
      mc_queue_give_up(&g_queue, 80);
    }
  else if (told->number == 71 &&
           told->result == PNUT_MESH_PROVIDER_REPORT_REQUEST_RESULT_FAILED)
    {
      mc_queue_drop(&g_queue);
    }
}

static void test_queue_call_back(void **state)
{
  g_told = told_next;
  packet(MC_QUEUE_CHANNEL, 70, "channel");
  dm(80);
  after(0, "send 80.0 all;");
  refused(NOT_OPEN);
  mc_queue_give_up(&g_queue, 80);
  mc_queue_radio(&g_queue, true);
  after(0, "send channel;");
  dm(80);
  sent(1);
  after(0, "70 sent;send 71.0 all;");
  packet(MC_QUEUE_ADVERT, 4, "hand");
  refused(AIR_TIME);
  after(0, "71 failed AIR_TIME;");
  assert_int_equal(g_wake, MC_QUEUE_IDLE);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test_setup(test_queue_order, setup),
    cmocka_unit_test_setup(test_queue_when, setup),
    cmocka_unit_test_setup(test_queue_dm_everyone, setup),
    cmocka_unit_test_setup(test_queue_dm_way, setup),
    cmocka_unit_test_setup(test_queue_route, setup),
    cmocka_unit_test_setup(test_queue_receipt, setup),
    cmocka_unit_test_setup(test_queue_receipt_early, setup),
    cmocka_unit_test_setup(test_queue_receipt_unsent, setup),
    cmocka_unit_test_setup(test_queue_receipt_zeros, setup),
    cmocka_unit_test_setup(test_queue_late, setup),
    cmocka_unit_test_setup(test_queue_late_full, setup),
    cmocka_unit_test_setup(test_queue_one_a_node, setup),
    cmocka_unit_test_setup(test_queue_reply_soon, setup),
    cmocka_unit_test_setup(test_queue_room, setup),
    cmocka_unit_test_setup(test_queue_refused_text, setup),
    cmocka_unit_test_setup(test_queue_busy_dm, setup),
    cmocka_unit_test_setup(test_queue_busy_then, setup),
    cmocka_unit_test_setup(test_queue_busy_way, setup),
    cmocka_unit_test_setup(test_queue_busy_channel, setup),
    cmocka_unit_test_setup(test_queue_refused_try, setup),
    cmocka_unit_test_setup(test_queue_refused_packet, setup),
    cmocka_unit_test_setup(test_queue_upkeep_busy, setup),
    cmocka_unit_test_setup(test_queue_upkeep_air, setup),
    cmocka_unit_test_setup(test_queue_upkeep_not_allowed, setup),
    cmocka_unit_test_setup(test_queue_sending, setup),
    cmocka_unit_test_setup(test_queue_sending_anew, setup),
    cmocka_unit_test_setup(test_queue_send_fails, setup),
    cmocka_unit_test_setup(test_queue_make_fails, setup),
    cmocka_unit_test_setup(test_queue_radio_away, setup),
    cmocka_unit_test_setup(test_queue_not_open, setup),
    cmocka_unit_test_setup(test_queue_reply_late, setup),
    cmocka_unit_test_setup(test_queue_reply_past, setup),
    cmocka_unit_test_setup(test_queue_no_answer, setup),
    cmocka_unit_test_setup(test_queue_give_up, setup),
    cmocka_unit_test_setup(test_queue_drop, setup),
    cmocka_unit_test_setup(test_queue_place_again, setup),
    cmocka_unit_test_setup(test_queue_call_back, setup),
  };

  return cmocka_run_group_tests(tests, NULL, NULL);
}

/****************************************************************************
 * pnut-os/tests/unit/test_mc_traffic.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What the MeshCore provider hears and sends (RFC 0039), all of it together,
 * on the bench of mc_bench.h: every packet of the vectors; all of it
 * stopped, and the layer or Radio gone; packets broken on purpose; and what
 * the log says.  The rest is in test_mc_hear.c, test_mc_say.c and
 * test_mc_announce.c, one for each source.  The texts and names here are
 * made up.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

/* memmem(), strcasestr() */

#ifndef _GNU_SOURCE
#  define _GNU_SOURCE
#endif

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "mc_bench.h"
#include "mc_broken.h"
#include "mc_crypt.h"
#include "mc_text.h"
#include "mc_utf8.h"
#include "mc_vectors.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define T0          1800003000u   /* A sender's time, as good as any */

/* As assert_true(), with the vector it failed at */

#define check(condition) \
  do \
    { \
      if (!(condition)) \
        { \
          print_error("%s, packet %d\n", g_name, g_nth); \
          assert_true(condition); \
        } \
    } \
  while (0)

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct mcv_s g_v;
static FAR const char *g_name = "";
static int g_nth;
static FILE *g_log;               /* The log, while a test keeps it, */
static int g_stderr;              /* in the place of this */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/****************************************************************************
 * Name: log_begin, log_end, log_lines, teardown
 *
 * Description:
 *   The log kept, and the lines of it with some words in them, or all.  A
 *   test that fails in between has its own words printed after all.
 *
 ****************************************************************************/

static void log_begin(void)
{
  g_log = tmpfile();
  assert_non_null(g_log);
  fflush(stderr);
  g_stderr = dup(STDERR_FILENO);
  dup2(fileno(g_log), STDERR_FILENO);
}

static void log_end(void)
{
  fflush(stderr);
  dup2(g_stderr, STDERR_FILENO);
  close(g_stderr);
}

static int log_lines(FAR const char *words)
{
  char line[512];
  int lines = 0;

  rewind(g_log);
  while (fgets(line, sizeof(line), g_log) != NULL)
    {
      lines += strcasestr(line, words) != NULL;
    }

  return lines;
}

static int teardown(void **state)
{
  char line[512];

  if (g_log != NULL)
    {
      log_end();
      rewind(g_log);
      while (fgets(line, sizeof(line), g_log) != NULL)
        {
          fputs(line, stderr);
        }

      fclose(g_log);
      g_log = NULL;
    }

  return mcb_teardown(state);
}

/****************************************************************************
 * Name: vector_line
 *
 * Description:
 *   What MeshCore did with the nth packet of a vector: its line that begins
 *   so, or NULL.
 *
 ****************************************************************************/

static FAR const char *vector_line(int nth, FAR const char *what)
{
  int packet = -1;
  int i;

  for (i = 0; i < g_v.nfields; i++)
    {
      if (strcmp(g_v.fields[i].text, "packet") == 0)
        {
          packet++;
        }
      else if (packet == nth &&
               strcmp(g_v.fields[i].text, "meshcore") == 0 &&
               strncmp(g_v.fields[i].value, what, strlen(what)) == 0)
        {
          return g_v.fields[i].value + strlen(what);
        }
    }

  return NULL;
}

/* A word of such a line, as bytes put right for the screen, or a number */

static void line_text(FAR const char *line, FAR const char *word, bool lines,
                      FAR char *out, size_t size)
{
  char value[2 * MC_TEXT_HEARD + 8];
  uint8_t bytes[MCV_BYTES];
  int len;

  line = strstr(line, word);
  check(line != NULL);
  assert_int_equal(sscanf(line + strlen(word), "%349s", value), 1);
  len = mcv_hex(value, bytes, sizeof(bytes));
  check(len >= 0);
  mc_text_clean(bytes, len, lines, out, size);
}

static int64_t line_number(FAR const char *line, FAR const char *word)
{
  line = strstr(line, word);
  check(line != NULL);
  return strtoll(line + strlen(word), NULL, 10);
}

/****************************************************************************
 * Name: replies_as
 *
 * Description:
 *   The provider's packet against MeshCore's own for the same: the frame,
 *   and what counts of the inside.  The two bytes after a receipt are each
 *   one's own.
 *
 ****************************************************************************/

static void replies_as(FAR struct mcb_packet_s *p, FAR const char *hex)
{
  struct mcb_packet_s theirs;
  struct mc_packet_returned_s ours_r;
  struct mc_packet_returned_s theirs_r;
  uint8_t ours[MC_PACKET_PLAIN];
  uint8_t plain[MC_PACKET_PLAIN];
  int path;

  memset(&theirs, 0, sizeof(theirs));
  theirs.len = mcv_hex(hex, theirs.data, sizeof(theirs.data));
  check(mc_packet_read(theirs.data, theirs.len, &theirs.frame) == 0);
  check(p->len == theirs.len && p->data[0] == theirs.data[0]);
  check(p->frame.pathlen == theirs.frame.pathlen);
  path = mc_packet_path_bytes(p->frame.pathlen);
  check(memcmp(p->frame.path, theirs.frame.path, path) == 0);
  if (p->frame.type == MC_PACKET_ACK)
    {
      check(memcmp(p->frame.payload, theirs.frame.payload,
                   MC_PACKET_RECEIPT) == 0);
      return;
    }

  check(mcb_opened(p, A, ours) == mcb_opened(&theirs, A, plain));
  check(mc_packet_returned_read(ours, sizeof(ours), &ours_r) == 0);
  check(mc_packet_returned_read(plain, sizeof(plain), &theirs_r) == 0);
  path = mc_packet_path_bytes(ours_r.pathlen);
  check(ours_r.pathlen == theirs_r.pathlen);
  check(ours_r.extra == theirs_r.extra);
  check(memcmp(ours_r.path, theirs_r.path, path) == 0);
  check(memcmp(ours_r.bytes, theirs_r.bytes, MC_PACKET_RECEIPT) == 0);
}

/****************************************************************************
 * Name: vector_text, vector_line_text, vector_node, vector_way
 *
 * Description:
 *   What is to be seen for the nth packet, by its want.
 *
 ****************************************************************************/

static void vector_text(FAR struct mcb_s *b, FAR struct mcb_packet_s *p)
{
  FAR pnut_mesh_provider_received_request_t *r;
  FAR const char *line = vector_line(g_nth, "text ");
  FAR const char *sends = vector_line(g_nth, "sends ");
  struct mc_packet_s frame;
  struct mcb_packet_s out;
  char words[MC_TEXT_SHOWN];

  r = &b->received[b->nreceived - 1];
  check(!r->group && strcmp(r->peer, g_people[A].id) == 0);
  check(r->sent == line_number(line, "time="));
  line_text(line, "text=", true, words, sizeof(words));
  check(strcmp(r->text, words) == 0);
  check(mc_packet_read(p->data, p->len, &frame) == 0);
  check(r->has_hops == mc_packet_flooded(&frame));
  check(!r->has_hops || r->hops == line_number(line, "hops="));
  check(r->has_rssi_dbm && r->rssi_dbm < -50 && r->has_snr_cdb);

  /* Its receipt, 200 ms after it at the soonest */

  SENT(b, &out);
  check(out.at >= p->ended + 200 && out.at < p->ended + 5000);
  if (strspn(sends, "0123456789abcdef") == strlen(sends))
    {
      replies_as(&out, sends);
    }
  else
    {
      check(out.frame.type == MC_PACKET_RETURNED);
    }

  UNTIL(b, mcb_idle(b));
}

static void vector_line_text(FAR struct mcb_s *b, FAR struct mcb_packet_s *p)
{
  FAR pnut_mesh_provider_received_request_t *r;
  FAR const char *line = vector_line(g_nth, "channel-text ");
  char words[MC_TEXT_SHOWN];
  char whole[MC_TEXT_SHOWN + MC_TEXT_SENDER];

  r = &b->received[b->nreceived - 1];
  check(r->group && strcmp(r->peer, g_channels[0].told.id) == 0);
  check(r->sent == line_number(line, "time="));
  check(r->has_hops && r->hops == 0);
  line_text(line, "text=", true, words, sizeof(words));
  snprintf(whole, sizeof(whole), "%s%s%s", r->sender,
           r->sender[0] != '\0' ? ": " : "", r->text);
  check(strcmp(whole, words) == 0);
  check((strcmp(g_name, "odd-channel-no-name") == 0) ==
        (r->sender[0] == '\0') ||
        strcmp(g_name, "odd-channel-171") == 0);
}

static void vector_node(FAR struct mcb_s *b, FAR struct mcb_packet_s *p)
{
  FAR pnut_mesh_provider_heard_request_t *r = &b->told[b->ntold - 1];
  FAR const char *line = vector_line(g_nth, "advert ");
  char words[MC_ADVERT_NAME];
  int kind = line_number(line, "type=");

  check(strcmp(r->id, g_people[D].id) == 0);
  check(r->announced == line_number(line, "time="));
  line_text(line, "name=", false, words, sizeof(words));
  check(strcmp(r->name, words) == 0);
  check(r->kind == (kind <= 4 ? kind : 0));
  check(r->has_hops && r->hops == 0 && r->has_rssi_dbm && r->has_snr_cdb);
}

static void vector_way(FAR struct mcb_s *b, FAR struct mcb_packet_s *p)
{
  FAR pnut_mesh_provider_heard_request_t *r = &b->told[b->ntold - 1];
  FAR const char *line = vector_line(g_nth, "route ");
  FAR const char *back = mcv_field(&g_v, "back");
  FAR const char *sends = vector_line(g_nth, "sends ");
  struct mc_packet_s frame;
  struct mcb_packet_s out;
  uint8_t bytes[MCV_BYTES];
  FAR const uint8_t *path;
  char word[2 * MC_PACKET_PATH + 2];
  int64_t after;
  int pathlen;
  int len;

  check(strcmp(r->id, g_people[A].id) == 0 && r->name[0] == '\0');
  check(r->announced == 0);
  check(mc_packet_read(p->data, p->len, &frame) == 0);
  check(r->has_hops == mc_packet_flooded(&frame));
  check(!r->has_hops || r->hops == mc_packet_hops(frame.pathlen));

  path = mcb_path(b, A, &pathlen);
  check(pathlen == strtol(strstr(line, "len=") + 4, NULL, 16));
  assert_int_equal(sscanf(strstr(line, "path="), "path=%129s", word), 1);
  len = mcv_hex(word, bytes, sizeof(bytes));
  check(len == mc_packet_path_bytes(pathlen));
  check(memcmp(path, bytes, len) == 0);

  if (back != NULL && strcmp(back, "-") != 0)
    {
      len = mcv_hex(back, bytes, sizeof(bytes));
      assert_int_equal(mcv_number(&g_v, "back-after", &after), 0);
      SENT(b, &out);
      check(out.len == len && memcmp(out.data, bytes, len) == 0);
      check(out.at >= p->ended + after && out.at < p->ended + after + 5000);
    }
  else if (sends != NULL)
    {
      SENT(b, &out);
      replies_as(&out, sends);
      check(out.at >= p->ended + 500);
    }

  UNTIL(b, mcb_idle(b));
}

/* The provider waits for the receipt 11223344: a DM of its own is under way,
 * whose receipt is made that one
 */

static void waits_for_one(FAR struct mcb_s *b)
{
  static const uint8_t receipt[] =
  {
    0x11, 0x22, 0x33, 0x44
  };

  FAR struct mc_queue_s *queue = &b->mc.traffic->queue;
  struct mcb_packet_s out;
  int found = 0;
  int i;

  mcb_text(b, 1, g_people[A].id, "Under way");
  SENT(b, &out);
  UNTIL(b, mcb_reported(b, 1, 1, RESULT(SENT), 0) && mcb_idle(b));
  for (i = 0; i < MC_QUEUE_TEXTS + MC_QUEUE_PACKETS; i++)
    {
      if (queue->items[i].taken && queue->items[i].kind == MC_QUEUE_DM)
        {
          memcpy(queue->items[i].u.dm.receipts[0], receipt, 4);
          found++;
        }
    }

  assert_int_equal(found, 1);
}

/****************************************************************************
 * Name: test_vectors
 *
 * Description:
 *   Every packet of the vectors, each vector heard by a provider that is as
 *   theirs: it knows a and c, has three channels, and waits for a receipt.
 *
 ****************************************************************************/

static void test_vectors(void **state)
{
  static FAR const char * const words[] =
  {
    "drop", "text", "receipt-only", "channel-text", "advert", "receipt",
    "route"
  };

  FAR struct mcb_s *b;
  struct mcb_packet_s p;
  struct mcb_packet_s out;
  char wants[128];
  FAR char *want;
  FAR char *save;
  FAR const char *kind;
  int seen[7];
  int before[3];
  int w;
  int n;

  memset(seen, 0, sizeof(seen));
  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  while ((n = mcv_next(&g_v)) > 0)
    {
      kind = mcv_field(&g_v, "kind");
      if (strcmp(kind, "heard") != 0 && strcmp(kind, "sequence") != 0)
        {
          continue;
        }

      g_name = mcv_field(&g_v, "vector");
      g_nth  = 0;
      b = mcb_new();
      mcb_begin(b);
      if (strstr(g_name, "ack") != NULL || strstr(g_name, "route") != NULL ||
          strstr(g_name, "path") != NULL)
        {
          waits_for_one(b);
        }

      strlcpy(wants, mcv_field(&g_v, "want"), sizeof(wants));
      for (want = strtok_r(wants, " ", &save); want != NULL;
           want = strtok_r(NULL, " ", &save), g_nth++)
        {
          for (w = 0; w < 7 && strcmp(words[w], want) != 0; w++);
          check(w < 7);
          seen[w]++;
          before[0] = b->nreceived;
          before[1] = b->ntold;
          before[2] = b->nreports;

          memset(&p, 0, sizeof(p));
          p.len = mcv_hex(mcv_nth(&g_v, "packet", g_nth), p.data,
                          sizeof(p.data));
          mcb_hear(b, &p);
          if (w == 0)
            {
              mcb_pass(b, 10);
            }

          check(b->nreceived - before[0] == (w == 1 || w == 2 || w == 3));
          check(b->ntold - before[1] == (w == 4 || w == 6));
          if (w == 1 || w == 2)
            {
              vector_text(b, &p);
            }
          else if (w == 3)
            {
              vector_line_text(b, &p);
            }
          else if (w == 4)
            {
              vector_node(b, &p);
            }
          else if (w == 6)
            {
              vector_way(b, &p);
            }

          /* The receipt it waits for, once */

          if (w == 5 || (w == 6 && vector_line(g_nth, "receipt ") != NULL))
            {
              check(mcb_reported(b, 2, 1, RESULT(DELIVERED), 0));
            }
          else
            {
              check(b->nreports == before[2]);
            }
        }

      check(mcv_nth(&g_v, "packet", g_nth) == NULL);
      check(!mcb_sent(b, &out));
      mcb_end(b);
    }

  assert_int_equal(n, 0);
  mcv_close(&g_v);
  for (w = 0; w < 7; w++)
    {
      assert_true(seen[w] >= 2);
    }
}

/****************************************************************************
 * Name: test_stop
 *
 * Description:
 *   The order to stop, with everything under way: a DM and one that waits
 *   for a secret, a text the layer has not stored and one that could not be
 *   read yet, an advert.  Nothing of it is reported, nothing goes any more,
 *   and no timer runs.  Ordered to run again, it begins anew; and each of
 *   the two texts is taken from another copy, its receipt sent.
 *
 ****************************************************************************/

static void test_stop(void **state)
{
  FAR struct mcb_s *b = *state;
  struct mcb_packet_s p;
  struct mcb_packet_s q;
  struct mcb_packet_s out;

  b->stores = false;
  mcb_begin(b);
  mcb_text(b, 1, g_people[A].id, "Under way");
  SENT(b, &out);
  UNTIL(b, mcb_reported(b, 1, 1, RESULT(SENT), 0) && mcb_idle(b));
  mcb_dm(&p, A, T0, 0, "Not stored");
  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, 1);
  mcb_clock(b, true);
  mcb_hold(b);
  mcb_text(b, 2, g_people[C].id, "Waiting for a secret");
  mcb_dm(&q, C, T0, 0, "Waiting for it too");
  mcb_give(b, q.data, q.len);
  mcb_advertise(b, 3, false);
  mcb_run(b, false);
  assert_null(b->mc.traffic->timer);
  mcb_let_go(b);
  UNTIL(b, mcb_idle(b) && !b->mc.traffic->on);
  mcb_stored(b, b->received[0].key, true);
  mcb_text(b, 4, g_people[A].id, "Nothing is sent now");
  UNTIL(b, mcb_reported(b, 2, 4, RESULT(FAILED), REASON(NOT_ALLOWED)));
  mcb_advertise(b, 5, true);
  UNTIL(b, mcb_reported(b, 3, 5, RESULT(FAILED), REASON(NOT_ALLOWED)));
  assert_true(mcb_quiet(b, 100000));
  assert_null(b->mc.traffic->timer);
  assert_int_equal(b->nreports, 3);

  mcb_clock(b, false);
  mcb_run(b, true);
  UNTIL(b, b->mc.traffic->on);
  b->free = b->sim.ear.since_ms + 1;
  mcb_skip(b, 1000);
  assert_true(mcb_quiet(b, 60000));
  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, 2);
  mcb_stored(b, b->received[1].key, true);
  SENT(b, &out);
  assert_int_equal(out.frame.type, MC_PACKET_RETURNED);

  /* What was asked of the worker before is asked again */

  UNTIL(b, mcb_idle(b));
  mcb_hear(b, &q);
  UNTIL(b, b->nreceived == 3);
  assert_string_equal(b->received[2].peer, g_people[C].id);
  mcb_clock(b, true);
  mcb_advertise(b, 6, false);
  SENT(b, &out);
  UNTIL(b, mcb_reported(b, 4, 6, RESULT(DONE), 0));
}

/****************************************************************************
 * Name: test_layer_gone
 *
 * Description:
 *   The layer gone in the middle, its answers owed: all of it is over, and
 *   no text and no secret stays.  When it is back all goes on, with the
 *   packets known that were heard before.
 *
 ****************************************************************************/

static void test_layer_gone(void **state)
{
  static const char words[] = "Words that go with the layer";

  FAR struct mcb_s *b = *state;
  uint8_t secret[MC_CRYPT_SECRET];
  struct mcb_packet_s p;
  struct mcb_packet_s out;
  int before;

  mcb_begin(b);
  mcb_dm(&p, A, T0, 0, "Before");
  mcb_hear(b, &p);
  SENT(b, &out);
  UNTIL(b, mcb_idle(b));
  mcb_text(b, 1, g_people[A].id, words);
  SENT(b, &out);
  UNTIL(b, mcb_reported(b, 1, 1, RESULT(SENT), 0) && mcb_idle(b));
  assert_true(mcb_has(b, words, strlen(words)));
  assert_int_equal(mc_crypt_shared(g_people[A].secret, g_people[B].pub,
                                   secret), 0);
  assert_non_null(memmem(b->mc.table, MCB_NODES * sizeof(b->mc.table[0]),
                         secret, sizeof(secret)));

  b->received_how = MCB_SILENT;
  mcb_line(&out, 0, T0, "Ann", "Not answered");
  before = b->nheard;
  mcb_air(b, &out);
  UNTIL(b, b->nheard > before);
  mcb_layer_goes(b);
  assert_false(mcb_has(b, words, strlen(words)));
  assert_false(mcb_has(b, secret, sizeof(secret)));
  assert_null(memmem(b->mc.table, MCB_NODES * sizeof(b->mc.table[0]),
                     secret, sizeof(secret)));
  assert_null(b->mc.traffic->timer);

  b->received_how = MCB_TAKES;
  mcb_layer_comes(b);
  before = b->nreceived;
  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, before);
  mcb_hear(b, &out);
  assert_int_equal(b->nreceived, before + 1);
  mcb_text(b, 1, g_people[A].id, "After");
  SENT(b, &out);
  UNTIL(b, mcb_reported(b, 2, 1, RESULT(SENT), 0));
}

/****************************************************************************
 * Name: test_radio_gone
 *
 * Description:
 *   Radio's stream ended in the middle of a DM: the next try waits until it
 *   is open again, and a receipt that waited too long is dropped.
 *
 ****************************************************************************/

static void test_radio_gone(void **state)
{
  FAR struct mcb_s *b = *state;
  struct mcb_packet_s out;
  struct mcb_packet_s p;

  b->stores = false;
  mcb_begin(b);
  mcb_text(b, 1, g_people[A].id, "Try again");
  SENT(b, &out);
  UNTIL(b, mcb_reported(b, 1, 1, RESULT(SENT), 0) && mcb_idle(b));
  mcb_dm(&p, A, T0, 0, "Too late");
  mcb_hear(b, &p);

  g_mc_traffic.radio(b->mc.traffic, false);
  mcb_stored(b, b->received[0].key, true);
  assert_true(mcb_quiet(b, 11000));
  g_mc_traffic.radio(b->mc.traffic, true);
  SENT(b, &out);
  assert_int_equal(out.frame.type, MC_PACKET_TEXT);
  assert_true(mcb_quiet(b, 1000));
}

/****************************************************************************
 * Name: test_radio_refuses
 *
 * Description:
 *   Radio says that it cannot send with these settings, or that it failed: a
 *   text fails, and an advert by hand, and the log has one warning of it,
 *   until the radio is set up anew.
 *
 ****************************************************************************/

static void test_radio_refuses(void **state)
{
  static const int codes[] =
  {
    PNUT_RADIO_ERROR_CODE_BAND, PNUT_RADIO_ERROR_CODE_POWER,
    PNUT_RADIO_ERROR_CODE_CONFIG, PNUT_RADIO_ERROR_CODE_FAILED
  };

  FAR struct mcb_s *b = *state;
  struct mcb_packet_s out;
  int warned[6];
  int i;

  b->values.advert_hours = 0;
  mcb_begin(b);
  log_begin();
  for (i = 0; i < 4; i++)
    {
      g_mc_traffic.radio(b->mc.traffic, true);
      b->answers = codes[i];
      mcb_text(b, 1 + i, g_channels[2].told.id, "Not with these");
      SENT(b, &out);
      UNTIL(b, mcb_reported(b, 1 + i, 1 + i, RESULT(FAILED),
                            REASON(RADIO)) && mcb_idle(b));
      warned[i] = log_lines("settings do not fit");
    }

  /* The same again, and what is no fault of the settings: no word of it */

  mcb_text(b, 5, g_people[A].id, "Nor this");
  SENT(b, &out);
  UNTIL(b, mcb_reported(b, 5, 5, RESULT(FAILED), REASON(RADIO)) &&
        mcb_idle(b));
  g_mc_traffic.radio(b->mc.traffic, true);
  b->answers = PNUT_RADIO_ERROR_CODE_CHANNEL_BUSY;
  mcb_text(b, 6, g_people[A].id, "Nor this");
  for (i = 0; i < 3; i++)
    {
      SENT(b, &out);
      UNTIL(b, mcb_idle(b));
      mcb_skip(b, i < 2 ? 17000 : 0);
    }

  UNTIL(b, mcb_reported(b, 6, 6, RESULT(FAILED), REASON(CHANNEL_BUSY)) &&
        mcb_idle(b));
  warned[4] = log_lines("settings do not fit");

  b->answers = PNUT_RADIO_ERROR_CODE_FAILED;
  mcb_clock(b, true);
  mcb_advertise(b, 7, false);
  SENT(b, &out);
  assert_int_equal(out.frame.type, MC_PACKET_ADVERT);
  UNTIL(b, mcb_reported(b, 7, 7, RESULT(FAILED), REASON(RADIO)));
  warned[5] = log_lines("settings do not fit");
  log_end();
  fclose(g_log);
  g_log = NULL;
  for (i = 0; i < 6; i++)
    {
      assert_int_equal(warned[i], i < 4 ? i + 1 : i);
    }
}

/****************************************************************************
 * Name: test_broken_packets
 *
 * Description:
 *   Broken packets, 40,000 of them, given to the running program, those that
 *   its channels open among them; and after them all goes on.
 *
 ****************************************************************************/

static void test_broken_packets(void **state)
{
  FAR struct mcb_s *b = *state;
  struct mc_packet_sealed_s sealed;
  struct mc_packet_s packet;
  struct mcb_bytes_s bytes;
  struct mcb_packet_s out;
  struct mcb_packet_s p;
  uint8_t payload[MC_PACKET_PAYLOAD];
  uint8_t raw[MC_PACKET_SEALED];
  int before;
  int len;
  int i;

  mcb_broken_open();
  mcb_begin(b);
  for (i = 0; i < 40000; i++)
    {
      mcb_broken_packet(&bytes);
      if (i % 4 == 0)
        {
          mcb_broken_inside(&bytes);
          len = mc_crypt_seal(g_channels[i % 3].secret, bytes.bytes,
                              bytes.len, raw, sizeof(raw));
          if (len < 0)
            {
              continue;
            }

          sealed.to     = g_channels[i % 3].hash;
          sealed.from   = 0;
          sealed.len    = len;
          sealed.sealed = raw;
          memset(&packet, 0, sizeof(packet));
          packet.way     = MC_PACKET_FLOOD;
          packet.type    = MC_PACKET_CHANNEL;
          packet.payload = payload;
          packet.len     = mc_packet_sealed_write(MC_PACKET_CHANNEL, &sealed,
                                                  payload, sizeof(payload));
          len = mc_packet_write(&packet, bytes.bytes, sizeof(bytes.bytes));
          assert_true(len > 0);
          bytes.len = len;
        }

      mcb_give(b, bytes.bytes, bytes.len);
      if (i % 4 == 3)
        {
          mcb_turn(b);
        }
    }

  assert_true(b->nreceived > 1000 && b->ntold > 0);
  for (i = 0; i < b->nreceived && i < MCB_CALLS; i++)
    {
      assert_int_equal(mc_utf8_prefix(b->received[i].text,
                                      sizeof(b->received[i].text)),
                       strlen(b->received[i].text));
      assert_true(b->received[i].key[0] != '\0');
    }

  /* What it answered of them has gone, or was dropped */

  UNTIL(b, mcb_idle(b));
  while (!mcb_quiet(b, 20000))
    {
    }

  b->free = mcb_now();
  before  = b->nreceived;
  mcb_dm(&p, A, T0 + 77, 0, "Still there?");
  mcb_hear(b, &p);
  assert_int_equal(b->nreceived, before + 1);
  assert_string_equal(b->received[before % MCB_CALLS].text, "Still there?");
  SENT(b, &out);
  mcb_text(b, 1, g_people[C].id, "Still here");
  SENT(b, &out);
}

/****************************************************************************
 * Name: test_log
 *
 * Description:
 *   What the log says at the levels that are on, info and above, of texts
 *   both ways and of nodes: neither a word of them, nor whose they are.
 *
 ****************************************************************************/

static void test_log(void **state)
{
  FAR struct mcb_s *b = *state;
  struct mcb_packet_s p;
  struct mcb_packet_s out;
  FAR const char *private[8];
  int found = 0;
  int lines;
  int i;

  log_begin();
  mcb_begin(b);
  mcb_dm(&p, A, T0, 0, "Secret words");
  mcb_hear(b, &p);
  SENT(b, &out);
  mcb_line(&p, 2, T0, "Annabel", "Secret words");
  mcb_hear(b, &p);
  mcb_advert(&p, D, T0, "Dorothea");
  mcb_hear(b, &p);
  mcb_text(b, 1, g_people[A].id, "Secret words");
  SENT(b, &out);
  UNTIL(b, mcb_idle(b));
  mcb_text(b, 2, "nobody", "Secret words");
  UNTIL(b, b->nreports == 2);
  mcb_give_up(b, 1);
  mcb_clock(b, true);
  mcb_advert_within(b, 40000, true);

  log_end();
  g_people[A].id[8] = '\0';
  g_people[D].id[8] = '\0';
  private[0] = "ecret";
  private[1] = "Annabel";
  private[2] = "Dorothea";
  private[3] = g_people[A].id;
  private[4] = g_people[D].id;
  private[5] = "pnut-example";
  private[6] = b->own.name;
  private[7] = g_channels[2].told.id;
  for (i = 0; i < 8; i++)
    {
      found += log_lines(private[i]);
    }

  lines = log_lines("");
  fclose(g_log);
  g_log = NULL;
  mcb_people();
  assert_int_equal(found, 0);
  assert_true(lines >= 5);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
#define BENCH(test) \
  cmocka_unit_test_setup_teardown(test, mcb_setup, teardown)
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_vectors),
    BENCH(test_stop),
    BENCH(test_layer_gone),
    BENCH(test_radio_gone),
    BENCH(test_radio_refuses),
    BENCH(test_broken_packets),
    BENCH(test_log),
  };

  mcb_people();
  return cmocka_run_group_tests(tests, NULL, NULL);
}

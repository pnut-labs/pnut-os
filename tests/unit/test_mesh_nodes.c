/****************************************************************************
 * pnut-os/tests/unit/test_mesh_nodes.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The nodes kept of a mesh (RFC 0039): what a node heard changes, who goes
 * when the table is full and who never does, strangers held off, the pages
 * for a screen and for a provider while nodes come and go, and when the
 * file is written.  The nodes are made up: their ids are numbers.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cmocka.h>

#include "mesh_nodes.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define PERSON    PNUT_MESH_NODE_KIND_MESH_NODE_PERSON
#define REPEATER  PNUT_MESH_NODE_KIND_MESH_NODE_REPEATER
#define UNKNOWN   PNUT_MESH_NODE_KIND_MESH_NODE_UNKNOWN

#define NEW       MESH_NODES_NEW
#define CHANGED   MESH_NODES_CHANGED
#define SIGNAL    MESH_NODES_SIGNAL
#define GONE      MESH_NODES_GONE

#define SECOND    UINT64_C(1000)
#define MINUTE    (60 * SECOND)
#define HOUR      (60 * MINUTE)

#define START     1800000000      /* The device's clock when a test begins */
#define NODES     1000            /* The highest number of a node, and one */

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct table_s
{
  struct mesh_nodes_s nodes;
  struct mesh_when_s when;
  int given[NODES];               /* How often each node was in a page */
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR const char *id_of(int n)
{
  static char id[4][PNUT_NODE_ID_MAX];
  static int at;

  at = (at + 1) % 4;
  snprintf(id[at], sizeof(id[at]), "%064x", n);
  return id[at];
}

static int number_of(FAR const char *id)
{
  int n = (int)strtol(id + 32, NULL, 16);

  assert_string_equal(id, id_of(n));
  assert_in_range(n, 1, NODES - 1);
  return n;
}

static void later(FAR struct table_s *t, uint64_t ms)
{
  t->when.ms    += ms;
  t->when.clock  = START + (int64_t)(t->when.ms / SECOND);
}

/* A node's advert, with nothing in it but who it is; a second later */

static int hear(FAR struct table_s *t, int n)
{
  pnut_mesh_provider_heard_request_t heard;

  memset(&heard, 0, sizeof(heard));
  strcpy(heard.id, id_of(n));
  later(t, SECOND);
  return mesh_nodes_heard(&t->nodes, &heard, &t->when);
}

static int wrote(FAR struct table_s *t, int n)
{
  pnut_mesh_provider_heard_request_t heard;

  memset(&heard, 0, sizeof(heard));
  strcpy(heard.id, id_of(n));
  later(t, SECOND);
  return mesh_nodes_wrote(&t->nodes, &heard, &t->when);
}

static int talk(FAR struct table_s *t, int n)
{
  later(t, SECOND);
  return mesh_nodes_talked(&t->nodes, id_of(n), &t->when);
}

static int contact(FAR struct table_s *t, int n, bool on)
{
  later(t, SECOND);
  return mesh_nodes_contact(&t->nodes, id_of(n), on, &t->when);
}

static FAR const pnut_mesh_node_record_t *find(FAR struct table_s *t, int n)
{
  return mesh_nodes_find(&t->nodes, id_of(n));
}

static bool there(FAR struct table_s *t, int n)
{
  return find(t, n) != NULL;
}

/* A table of size nodes, 1 to size heard in that order */

static void fill(FAR struct table_s *t, int size)
{
  int n;

  mesh_nodes_free(&t->nodes);
  assert_int_equal(mesh_nodes_init(&t->nodes, size), 0);
  for (n = 1; n <= size; n++)
    {
      assert_int_equal(hear(t, n), NEW);
    }

  assert_int_equal(t->nodes.count, size);
}

static int nodes_setup(void **state)
{
  FAR struct table_s *t = calloc(1, sizeof(*t));

  assert_non_null(t);
  later(t, HOUR);
  assert_int_equal(mesh_nodes_init(&t->nodes, 8), 0);
  *state = t;
  return 0;
}

static int nodes_teardown(void **state)
{
  FAR struct table_s *t = *state;

  mesh_nodes_free(&t->nodes);
  free(t);
  return 0;
}

/****************************************************************************
 * Name: test_nodes_heard
 *
 * Description:
 *   A node heard is kept with all it said; heard again, what it leaves out
 *   stays, and what it says is changed; a node of a kind the phone does not
 *   know is a node too.
 *
 ****************************************************************************/

static void test_nodes_heard(void **state)
{
  FAR struct table_s *t = *state;
  FAR const pnut_mesh_node_record_t *r;
  pnut_mesh_provider_heard_request_t heard;
  int64_t first;

  memset(&heard, 0, sizeof(heard));
  strcpy(heard.id, id_of(7));
  strcpy(heard.name, "Made up");
  heard.kind         = PERSON;
  heard.announced    = 1700000000;
  heard.has_hops     = true;
  heard.hops         = 2;
  heard.has_rssi_dbm = true;
  heard.rssi_dbm     = -101;
  heard.has_snr_cdb  = true;
  heard.snr_cdb      = -525;
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), NEW);
  assert_int_equal(t->nodes.count, 1);
  first = t->when.clock;

  r = find(t, 7);
  assert_non_null(r);
  assert_true(r->has_node);
  assert_string_equal(r->node.id, id_of(7));
  assert_string_equal(r->node.name, "Made up");
  assert_int_equal(r->node.kind, PERSON);
  assert_int_equal(r->node.heard, first);
  assert_true(r->node.has_hops);
  assert_int_equal(r->node.hops, 2);
  assert_true(r->node.has_rssi_dbm);
  assert_int_equal(r->node.rssi_dbm, -101);
  assert_true(r->node.has_snr_cdb);
  assert_int_equal(r->node.snr_cdb, -525);
  assert_false(r->node.contact);
  assert_false(r->node.key_changed);
  assert_int_equal(r->announced, 1700000000);
  assert_int_equal(r->talked, 0);

  /* Nothing but that it is there: the time alone */

  assert_int_equal(hear(t, 7), 0);
  r = find(t, 7);
  assert_string_equal(r->node.name, "Made up");
  assert_int_equal(r->node.kind, PERSON);
  assert_int_equal(r->node.heard, first + 1);
  assert_true(r->node.has_hops);
  assert_int_equal(r->node.hops, 2);
  assert_int_equal(r->node.rssi_dbm, -101);
  assert_int_equal(r->node.snr_cdb, -525);
  assert_int_equal(r->announced, 1700000000);

  /* The same again: nothing new, its advert's time apart */

  heard.announced++;
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), 0);
  assert_int_equal(find(t, 7)->announced, 1700000001);

  /* Each by itself */

  heard.hops = 0;
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), SIGNAL);
  assert_true(find(t, 7)->node.has_hops);
  assert_int_equal(find(t, 7)->node.hops, 0);
  heard.rssi_dbm = -90;
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), SIGNAL);
  assert_int_equal(find(t, 7)->node.rssi_dbm, -90);
  heard.snr_cdb = 300;
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), SIGNAL);
  assert_int_equal(find(t, 7)->node.snr_cdb, 300);
  strcpy(heard.name, "Another");
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), CHANGED);
  assert_string_equal(find(t, 7)->node.name, "Another");
  heard.kind = REPEATER;
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), CHANGED);
  assert_int_equal(find(t, 7)->node.kind, REPEATER);

  /* Zero hops are not the same as none told */

  assert_int_equal(hear(t, 8), NEW);
  assert_false(find(t, 8)->node.has_hops);
  strcpy(heard.id, id_of(8));
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when),
                   CHANGED | SIGNAL);
  assert_true(find(t, 8)->node.has_hops);

  strcpy(heard.id, id_of(9));
  heard.kind = (pnut_mesh_node_kind_t)9;
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), NEW);
  assert_int_equal(find(t, 9)->node.kind, 9);

  heard.id[0] = '\0';
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), -EINVAL);
  assert_int_equal(t->nodes.count, 3);
}

/****************************************************************************
 * Name: test_nodes_no_clock
 *
 * Description:
 *   A node heard while the clock stands at zero, or before it, is heard all
 *   the same: zero is never.
 *
 ****************************************************************************/

static void test_nodes_no_clock(void **state)
{
  FAR struct table_s *t = *state;
  pnut_mesh_provider_heard_request_t heard;

  memset(&heard, 0, sizeof(heard));
  strcpy(heard.id, id_of(1));
  t->when.clock = 0;
  assert_int_equal(mesh_nodes_wrote(&t->nodes, &heard, &t->when),
                   NEW | CHANGED);
  assert_true(find(t, 1)->node.heard > 0);
  assert_true(find(t, 1)->talked > 0);

  strcpy(heard.id, id_of(2));
  t->when.clock = -5;
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), NEW);
  assert_true(find(t, 2)->node.heard > 0);
}

/****************************************************************************
 * Name: test_nodes_key_changed
 *
 * Description:
 *   Another key for a node known: it is marked, and takes nothing of what
 *   came with that key.  For one not known there is nothing to mark.
 *
 ****************************************************************************/

static void test_nodes_key_changed(void **state)
{
  FAR struct table_s *t = *state;
  FAR const pnut_mesh_node_record_t *r;
  pnut_mesh_provider_heard_request_t heard;
  int64_t before;

  assert_int_equal(hear(t, 1), NEW);
  before = find(t, 1)->node.heard;

  memset(&heard, 0, sizeof(heard));
  strcpy(heard.id, id_of(1));
  strcpy(heard.name, "Somebody else");
  heard.kind        = REPEATER;
  heard.announced   = 1700000000;
  heard.has_hops    = true;
  heard.key_changed = true;
  later(t, MINUTE);
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), CHANGED);

  r = find(t, 1);
  assert_true(r->node.key_changed);
  assert_string_equal(r->node.name, "");
  assert_int_equal(r->node.kind, UNKNOWN);
  assert_false(r->node.has_hops);
  assert_int_equal(r->node.heard, before);
  assert_int_equal(r->announced, 0);
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), 0);

  /* Heard with its own key again: the mark stays, for the owner to see */

  assert_int_equal(hear(t, 1), 0);
  assert_true(find(t, 1)->node.key_changed);

  strcpy(heard.id, id_of(2));
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), -ENOENT);
  assert_int_equal(t->nodes.count, 1);
}

/****************************************************************************
 * Name: test_nodes_marks
 *
 * Description:
 *   A contact's node, or one written to, is there before it was ever heard,
 *   and a node goes with its last mark if it never was.  The count of the
 *   nodes heard leaves out all that never were.
 *
 ****************************************************************************/

static void test_nodes_marks(void **state)
{
  FAR struct table_s *t = *state;
  pnut_mesh_nodes_t page;

  assert_int_equal(contact(t, 1, true), NEW | CHANGED);
  assert_true(find(t, 1)->node.contact);
  assert_int_equal(find(t, 1)->node.heard, 0);
  assert_int_equal(mesh_nodes_count_heard(&t->nodes), 0);
  assert_int_equal(contact(t, 1, true), 0);

  /* Heard for the first time: the count moves */

  assert_int_equal(hear(t, 1), CHANGED);
  assert_int_equal(mesh_nodes_count_heard(&t->nodes), 1);
  assert_int_equal(hear(t, 1), 0);

  /* Heard, it stays without the mark */

  assert_int_equal(contact(t, 1, false), CHANGED);
  assert_true(there(t, 1));
  assert_false(find(t, 1)->node.contact);
  assert_int_equal(contact(t, 1, false), 0);

  /* Never heard, it goes with it */

  assert_int_equal(contact(t, 2, true), NEW | CHANGED);
  assert_int_equal(contact(t, 2, false), CHANGED | GONE);
  assert_false(there(t, 2));
  assert_int_equal(t->nodes.count, 1);

  /* A text went to it: it stays */

  assert_int_equal(contact(t, 3, true), NEW | CHANGED);
  assert_int_equal(talk(t, 3), CHANGED);
  assert_int_equal(find(t, 3)->talked, t->when.clock);
  assert_int_equal(contact(t, 3, false), CHANGED);
  assert_true(there(t, 3));
  assert_int_equal(find(t, 3)->node.heard, 0);

  /* Another text moves the time alone */

  assert_int_equal(talk(t, 3), 0);
  assert_int_equal(find(t, 3)->talked, t->when.clock);

  assert_int_equal(mesh_nodes_count_heard(&t->nodes), 1);
  assert_int_equal(talk(t, 4), NEW | CHANGED);
  assert_int_equal(find(t, 4)->node.heard, 0);
  assert_int_equal(mesh_nodes_count_heard(&t->nodes), 1);

  /* One that wrote is heard too */

  assert_int_equal(wrote(t, 5), NEW | CHANGED);
  assert_int_equal(find(t, 5)->node.heard, t->when.clock);
  assert_int_equal(find(t, 5)->talked, t->when.clock);
  assert_int_equal(wrote(t, 5), 0);

  /* Heard: 1 and 5; not 3 and 4, only written to, nor 6, only a contact's.
   * A page tells both counts.
   */

  assert_int_equal(contact(t, 6, true), NEW | CHANGED);
  assert_int_equal(t->nodes.count, 5);
  assert_int_equal(mesh_nodes_count_heard(&t->nodes), 2);
  mesh_nodes_list(&t->nodes, 0, &page);
  assert_int_equal(page.nodes_count, 5);
  assert_int_equal(page.count, 5);
  assert_int_equal(page.heard, 2);

  /* 4 answers: heard from then on */

  assert_int_equal(hear(t, 4), CHANGED);
  assert_int_equal(mesh_nodes_count_heard(&t->nodes), 3);

  assert_int_equal(contact(t, 7, false), 0);
  assert_false(there(t, 7));
  assert_int_equal(mesh_nodes_talked(&t->nodes, "", &t->when), -EINVAL);
  assert_int_equal(mesh_nodes_contact(&t->nodes, "", true, &t->when),
                   -EINVAL);
}

/****************************************************************************
 * Name: test_nodes_full
 *
 * Description:
 *   Who makes room in a full table, one after another: those with no mark,
 *   the one heard longest ago first; those talked with, the one whose last
 *   text is oldest first; a contact's never, heard or not.  Once all are
 *   contacts', nobody comes in, whoever it is.
 *
 ****************************************************************************/

static void test_nodes_full(void **state)
{
  FAR struct table_s *t = *state;
  int n;

  fill(t, 8);

  /* 1 and 2 are heard again; 3 and 4 talked with, 4 before 3, and neither
   * heard since; 5 is a contact's
   */

  assert_int_equal(hear(t, 1), 0);
  assert_int_equal(hear(t, 2), 0);
  assert_int_equal(talk(t, 4), CHANGED);
  assert_int_equal(talk(t, 3), CHANGED);
  assert_int_equal(contact(t, 5, true), CHANGED);

  assert_int_equal(contact(t, 11, true), NEW | CHANGED | GONE);
  assert_false(there(t, 6));
  assert_int_equal(contact(t, 12, true), NEW | CHANGED | GONE);
  assert_false(there(t, 7));
  assert_int_equal(contact(t, 13, true), NEW | CHANGED | GONE);
  assert_false(there(t, 8));
  assert_int_equal(contact(t, 14, true), NEW | CHANGED | GONE);
  assert_false(there(t, 1));
  assert_int_equal(contact(t, 15, true), NEW | CHANGED | GONE);
  assert_false(there(t, 2));
  assert_int_equal(contact(t, 16, true), NEW | CHANGED | GONE);
  assert_false(there(t, 4));
  assert_int_equal(contact(t, 17, true), NEW | CHANGED | GONE);
  assert_false(there(t, 3));
  assert_int_equal(t->nodes.count, 8);

  assert_int_equal(hear(t, 21), -ENOSPC);
  assert_int_equal(wrote(t, 21), -ENOSPC);
  assert_int_equal(talk(t, 21), -ENOSPC);
  assert_int_equal(contact(t, 21, true), -ENOSPC);
  assert_true(there(t, 5));
  for (n = 11; n <= 17; n++)
    {
      assert_true(there(t, n));
    }

  assert_int_equal(t->nodes.count, 8);

  /* A table for no node at all is none */

  mesh_nodes_free(&t->nodes);
  assert_int_equal(mesh_nodes_init(&t->nodes, 0), -EINVAL);
}

/****************************************************************************
 * Name: test_nodes_full_clock_back
 *
 * Description:
 *   The device's clock goes back a year, as it may when it is set: the one
 *   heard longest ago is still the one heard before the others.
 *
 ****************************************************************************/

static void test_nodes_full_clock_back(void **state)
{
  FAR struct table_s *t = *state;
  pnut_mesh_provider_heard_request_t heard;

  fill(t, 8);
  memset(&heard, 0, sizeof(heard));
  strcpy(heard.id, id_of(1));
  t->when.clock -= 365 * 24 * 3600;
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), 0);
  assert_int_equal(talk(t, 11), NEW | CHANGED | GONE);
  assert_true(there(t, 1));
  assert_false(there(t, 2));
}

/****************************************************************************
 * Name: test_nodes_talked_clock_back
 *
 * Description:
 *   The same for those talked with, whose last text says who goes: a text
 *   after the clock was set back, or while it stands at zero, is still
 *   later than those before it.  So it is after a table came from the file.
 *
 ****************************************************************************/

static void test_nodes_talked_clock_back(void **state)
{
  FAR struct table_s *t = *state;
  pnut_mesh_provider_heard_request_t heard;
  pnut_mesh_node_record_t records[8];
  uint32_t place = 0;
  int64_t last;
  int n;

  fill(t, 8);
  for (n = 1; n <= 8; n++)
    {
      assert_int_equal(talk(t, n), CHANGED);
    }

  last = t->when.clock;
  t->when.clock -= 365 * 24 * 3600;
  assert_int_equal(mesh_nodes_talked(&t->nodes, id_of(1), &t->when), 0);
  assert_true(find(t, 1)->talked > last);
  assert_int_equal(mesh_nodes_talked(&t->nodes, id_of(11), &t->when),
                   NEW | CHANGED | GONE);
  assert_false(there(t, 2));

  memset(&heard, 0, sizeof(heard));
  strcpy(heard.id, id_of(3));
  t->when.clock = 0;
  assert_int_equal(mesh_nodes_wrote(&t->nodes, &heard, &t->when), 0);
  assert_int_equal(mesh_nodes_talked(&t->nodes, id_of(12), &t->when),
                   NEW | CHANGED | GONE);
  assert_false(there(t, 4));

  assert_int_equal(mesh_nodes_records(&t->nodes, &place, records, 8), 8);
  mesh_nodes_free(&t->nodes);
  assert_int_equal(mesh_nodes_init(&t->nodes, 8), 0);
  for (n = 0; n < 8; n++)
    {
      assert_int_equal(mesh_nodes_load(&t->nodes, &records[n]), 0);
    }

  t->when.clock = START;
  assert_int_equal(mesh_nodes_talked(&t->nodes, id_of(5), &t->when), 0);
  for (n = 13; n <= 19; n++)
    {
      assert_int_equal(mesh_nodes_talked(&t->nodes, id_of(n), &t->when),
                       NEW | CHANGED | GONE);
      assert_true(there(t, 5));
    }

  /* All others went first: 6, 7, 8, 1, 11, 3 and 12, in that order */

  assert_int_equal(mesh_nodes_talked(&t->nodes, id_of(20), &t->when),
                   NEW | CHANGED | GONE);
  assert_false(there(t, 5));
  assert_true(there(t, 13));
}

/****************************************************************************
 * Name: test_nodes_strangers
 *
 * Description:
 *   Into a full table 20 new nodes an hour come by an advert alone; the
 *   21st is not kept, but one that writes is, and one written to, and one
 *   that becomes a contact's.  Each has its place back an hour later, not
 *   before.
 *
 ****************************************************************************/

static void test_nodes_strangers(void **state)
{
  FAR struct table_s *t = *state;
  uint64_t first;
  int n;

  fill(t, 50);

  /* A second between them: the 20th comes 19 s after the first */

  for (n = 101; n <= 120; n++)
    {
      assert_int_equal(hear(t, n), NEW | GONE);
      assert_false(there(t, n - 100));
    }

  first = t->when.ms - 19 * SECOND;
  assert_int_equal(hear(t, 121), -ENOSPC);
  assert_false(there(t, 121));
  assert_true(there(t, 21));
  assert_int_equal(t->nodes.count, 50);

  /* Those in the table are heard as before */

  assert_int_equal(hear(t, 50), 0);
  assert_int_equal(hear(t, 120), 0);

  assert_int_equal(wrote(t, 121), NEW | CHANGED | GONE);
  assert_int_equal(talk(t, 122), NEW | CHANGED | GONE);
  assert_int_equal(contact(t, 123, true), NEW | CHANGED | GONE);
  assert_true(there(t, 121));
  assert_true(there(t, 122));
  assert_true(there(t, 123));

  /* A second short of an hour after the first of them, and at the hour;
   * then a millisecond short of the second's, and past it
   */

  later(t, first + HOUR - 2 * SECOND - t->when.ms);
  assert_int_equal(hear(t, 124), -ENOSPC);
  assert_int_equal(hear(t, 124), NEW | GONE);
  t->when.ms--;
  later(t, 0);
  assert_int_equal(hear(t, 125), -ENOSPC);
  assert_int_equal(hear(t, 125), NEW | GONE);
}

/****************************************************************************
 * Name: test_nodes_strangers_room
 *
 * Description:
 *   A table with room takes any number of them, and one that pushed nobody
 *   out counts for nothing later.
 *
 ****************************************************************************/

static void test_nodes_strangers_room(void **state)
{
  FAR struct table_s *t = *state;
  int n;

  fill(t, 60);
  for (n = 101; n <= 120; n++)
    {
      assert_int_equal(hear(t, n), NEW | GONE);
    }

  assert_int_equal(hear(t, 121), -ENOSPC);

  /* A place free again, a contact's that was never heard: no push */

  assert_int_equal(contact(t, 130, true), NEW | CHANGED | GONE);
  assert_int_equal(contact(t, 130, false), CHANGED | GONE);
  assert_int_equal(hear(t, 121), NEW);
}

/****************************************************************************
 * Name: test_nodes_by_place
 *
 * Description:
 *   A provider's pages while nodes come, go and are heard: every node that
 *   stays is given once, and what each page says of it is right.
 *
 ****************************************************************************/

static void test_nodes_by_place(void **state)
{
  FAR struct table_s *t = *state;
  pnut_mesh_provider_known_nodes_t page;
  pnut_mesh_provider_heard_request_t heard;
  FAR const pnut_mesh_node_record_t *r;
  uint32_t from = 0;
  int pages = 0;
  int n;
  int i;

  fill(t, 100);
  assert_int_equal(contact(t, 40, true), CHANGED);
  assert_int_equal(talk(t, 90), CHANGED);

  memset(&heard, 0, sizeof(heard));
  strcpy(heard.id, id_of(60));
  heard.kind      = REPEATER;
  heard.announced = 1700000000;
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), CHANGED);

  do
    {
      mesh_nodes_known(&t->nodes, from, &page);
      assert_in_range(page.nodes_count, 1, 32);
      for (i = 0; i < page.nodes_count; i++)
        {
          n = number_of(page.nodes[i].id);
          t->given[n]++;
          r = find(t, n);
          assert_int_equal(page.nodes[i].kind, r->node.kind);
          assert_int_equal(page.nodes[i].announced, r->announced);
          assert_int_equal(page.nodes[i].kept, n == 40 || n == 90);
        }

      from = page.next;
      pages++;

      /* Between two pages: three new nodes push out the three heard longest
       * ago, some of them given already and some not; others move up
       */

      if (pages == 1)
        {
          assert_int_equal(hear(t, 1), 0);
          assert_int_equal(hear(t, 2), 0);
          assert_int_equal(hear(t, 201), NEW | GONE);
          assert_int_equal(hear(t, 99), 0);
        }
      else if (pages == 2)
        {
          for (n = 4; n < 80; n++)
            {
              if (n != 40)
                {
                  assert_int_equal(hear(t, n), 0);
                }
            }

          assert_int_equal(hear(t, 202), NEW | GONE);
          assert_int_equal(hear(t, 203), NEW | GONE);
        }
    }
  while (from != 0);

  assert_int_equal(pages, 4);
  assert_false(there(t, 3));
  assert_false(there(t, 80));
  assert_false(there(t, 81));
  for (n = 1; n <= 100; n++)
    {
      if (there(t, n))
        {
          assert_int_equal(t->given[n], 1);
        }
    }

  /* A page that ends with the last node is the last page */

  fill(t, 32);
  mesh_nodes_known(&t->nodes, 0, &page);
  assert_int_equal(page.nodes_count, 32);
  assert_int_equal(page.next, 0);
}

/****************************************************************************
 * Name: test_nodes_by_order
 *
 * Description:
 *   A screen's pages: the one heard last first, those never heard at the
 *   end.  Nodes heard between two pages move to the top, and the pages
 *   after stay whole: nothing twice, and nothing left out but what moved.
 *
 ****************************************************************************/

static void test_nodes_by_order(void **state)
{
  FAR struct table_s *t = *state;
  pnut_mesh_nodes_t page;
  uint32_t after = 0;
  int last = 0;
  int rows = 0;
  int n;
  int i;

  fill(t, 60);
  assert_int_equal(contact(t, 61, true), NEW | CHANGED | GONE);
  assert_int_equal(contact(t, 62, true), NEW | CHANGED | GONE);

  mesh_nodes_list(&t->nodes, 0, &page);
  assert_int_equal(page.nodes_count, 16);
  assert_int_equal(page.count, 60);
  assert_true(page.more);
  for (i = 0; i < 16; i++)
    {
      assert_int_equal(number_of(page.nodes[i].id), 60 - i);
      assert_memory_equal(&page.nodes[i], &find(t, 60 - i)->node,
                          sizeof(page.nodes[i]));
      t->given[60 - i]++;
    }

  /* One of the first page and two of later ones are heard */

  assert_int_equal(hear(t, 50), 0);
  assert_int_equal(hear(t, 30), 0);
  assert_int_equal(hear(t, 10), 0);
  rows  = 16;
  after = page.nodes[15].order;
  last  = 45;
  while (page.more)
    {
      mesh_nodes_list(&t->nodes, after, &page);
      assert_true(page.nodes_count > 0);
      for (i = 0; i < page.nodes_count; i++)
        {
          assert_true(page.nodes[i].order < after);
          after = page.nodes[i].order;
          n     = number_of(page.nodes[i].id);
          t->given[n]++;
          rows++;
          if (n <= 60)
            {
              assert_true(n < last);
              last = n;
            }
          else
            {
              /* Never heard: after the longest ago, which is 3 now */

              assert_int_equal(last, 3);
              assert_int_equal(page.nodes[i].heard, 0);
            }
        }
    }

  assert_int_equal(rows, 58);
  for (n = 3; n <= 62; n++)
    {
      assert_int_equal(t->given[n], n == 30 || n == 10 ? 0 : 1);
    }

  /* From the top again: those three first */

  mesh_nodes_list(&t->nodes, 0, &page);
  assert_int_equal(number_of(page.nodes[0].id), 10);
  assert_int_equal(number_of(page.nodes[1].id), 30);
  assert_int_equal(number_of(page.nodes[2].id), 50);
  assert_int_equal(number_of(page.nodes[3].id), 60);

  /* A page that ends with the last node is the last page; an empty table */

  fill(t, 16);
  mesh_nodes_list(&t->nodes, 0, &page);
  assert_int_equal(page.nodes_count, 16);
  assert_false(page.more);

  mesh_nodes_free(&t->nodes);
  assert_int_equal(mesh_nodes_init(&t->nodes, 4), 0);
  mesh_nodes_list(&t->nodes, 0, &page);
  assert_int_equal(page.nodes_count, 0);
  assert_int_equal(page.count, 0);
  assert_false(page.more);
}

/****************************************************************************
 * Name: test_nodes_load
 *
 * Description:
 *   A table to the file and back: every node with its marks, its times and
 *   its order, and what is heard next comes on top.  Nothing of it is due
 *   to be written again.
 *
 ****************************************************************************/

static void test_nodes_load(void **state)
{
  FAR struct table_s *t = *state;
  FAR pnut_mesh_node_record_t *records;
  FAR const pnut_mesh_node_record_t *r;
  pnut_mesh_nodes_t page;
  uint32_t place = 0;
  size_t got;
  size_t n = 0;
  size_t i;

  fill(t, 40);
  assert_int_equal(talk(t, 5), CHANGED);
  assert_int_equal(contact(t, 6, true), CHANGED);
  assert_int_equal(contact(t, 41, true), NEW | CHANGED | GONE);
  assert_int_equal(contact(t, 41, false), CHANGED | GONE);
  assert_int_equal(contact(t, 42, true), NEW | CHANGED);
  assert_int_equal(hear(t, 9), 0);

  records = calloc(50, sizeof(*records));
  assert_non_null(records);
  while ((got = mesh_nodes_records(&t->nodes, &place, records + n, 7)) > 0)
    {
      assert_true(got == 7 || n + got == 40);
      n += got;
    }

  assert_int_equal(n, 40);
  mesh_nodes_free(&t->nodes);
  assert_int_equal(mesh_nodes_init(&t->nodes, 50), 0);
  for (i = 0; i < n; i++)
    {
      assert_int_equal(mesh_nodes_load(&t->nodes, &records[i]), 0);
    }

  assert_int_equal(t->nodes.count, 40);
  for (i = 0; i < n; i++)
    {
      r = mesh_nodes_find(&t->nodes, records[i].node.id);
      assert_non_null(r);
      assert_memory_equal(r, &records[i], sizeof(*r));
    }

  assert_true(find(t, 6)->node.contact);
  assert_true(find(t, 5)->talked > 0);
  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), -1);

  assert_int_equal(hear(t, 20), 0);
  assert_int_equal(contact(t, 43, true), NEW | CHANGED);
  mesh_nodes_list(&t->nodes, 0, &page);
  assert_int_equal(number_of(page.nodes[0].id), 20);
  assert_int_equal(number_of(page.nodes[1].id), 9);
  assert_int_equal(number_of(page.nodes[2].id), 40);

  records[0].node.id[0] = '\0';
  assert_int_equal(mesh_nodes_load(&t->nodes, &records[0]), -EINVAL);
  records[1].has_node = false;
  assert_int_equal(mesh_nodes_load(&t->nodes, &records[1]), -EINVAL);
  assert_int_equal(t->nodes.count, 41);
  free(records);
}

/****************************************************************************
 * Name: test_nodes_load_more
 *
 * Description:
 *   A file with more nodes than there is room for, in whatever order: those
 *   stay that a full table would have kept.  A node that is in it twice is
 *   kept as it was heard later.
 *
 ****************************************************************************/

static void test_nodes_load_more(void **state)
{
  FAR struct table_s *t = *state;
  pnut_mesh_node_record_t records[8];
  uint32_t place = 0;
  int n;

  fill(t, 8);
  assert_int_equal(contact(t, 1, true), CHANGED);
  assert_int_equal(talk(t, 2), CHANGED);
  assert_int_equal(talk(t, 3), CHANGED);
  assert_int_equal(mesh_nodes_records(&t->nodes, &place, records, 8), 8);

  mesh_nodes_free(&t->nodes);
  assert_int_equal(mesh_nodes_init(&t->nodes, 4), 0);
  for (n = 0; n < 8; n++)
    {
      mesh_nodes_load(&t->nodes, &records[n]);
    }

  assert_int_equal(t->nodes.count, 4);
  assert_true(there(t, 1) && there(t, 2) && there(t, 3) && there(t, 8));

  mesh_nodes_free(&t->nodes);
  assert_int_equal(mesh_nodes_init(&t->nodes, 4), 0);
  for (n = 7; n >= 4; n--)
    {
      assert_int_equal(mesh_nodes_load(&t->nodes, &records[n]), 0);
    }

  assert_int_equal(mesh_nodes_load(&t->nodes, &records[3]), -ENOSPC);
  assert_int_equal(mesh_nodes_load(&t->nodes, &records[2]), 0);
  assert_int_equal(mesh_nodes_load(&t->nodes, &records[1]), 0);
  assert_int_equal(mesh_nodes_load(&t->nodes, &records[0]), 0);
  assert_true(there(t, 1) && there(t, 2) && there(t, 3) && there(t, 8));

  /* All contacts': no room for one more */

  mesh_nodes_free(&t->nodes);
  assert_int_equal(mesh_nodes_init(&t->nodes, 1), 0);
  assert_int_equal(mesh_nodes_load(&t->nodes, &records[0]), 0);
  records[1].node.contact = true;
  assert_int_equal(mesh_nodes_load(&t->nodes, &records[1]), -ENOSPC);

  strcpy(records[1].node.id, records[0].node.id);
  records[0].node.order--;
  strcpy(records[1].node.name, "Later");
  assert_int_equal(mesh_nodes_load(&t->nodes, &records[1]), 0);
  assert_int_equal(mesh_nodes_load(&t->nodes, &records[0]), 0);
  assert_int_equal(t->nodes.count, 1);
  assert_string_equal(find(t, 1)->node.name, "Later");
}

/****************************************************************************
 * Name: test_nodes_load_twice
 *
 * Description:
 *   A node that was pushed out and came again while the table was written
 *   is in the file twice: whichever is read first, it is as it was heard
 *   later, and keeps the marks of both.
 *
 ****************************************************************************/

static void test_nodes_load_twice(void **state)
{
  FAR struct table_s *t = *state;
  pnut_mesh_node_record_t records[8];
  uint32_t place = 0;
  int64_t talked;
  int64_t first;
  int back;
  int n;

  /* 1 and then 5 were heard longest ago.  Half of the table is written, 1
   * makes room for another, and is written to: it has 5's place now.
   */

  fill(t, 8);
  first = find(t, 1)->node.heard;
  for (n = 2; n <= 4; n++)
    {
      assert_int_equal(hear(t, n), 0);
    }

  assert_int_equal(mesh_nodes_records(&t->nodes, &place, records, 4), 4);
  assert_int_equal(hear(t, 11), NEW | GONE);
  assert_int_equal(talk(t, 1), NEW | CHANGED | GONE);
  assert_false(there(t, 5));
  talked = find(t, 1)->talked;
  assert_int_equal(mesh_nodes_records(&t->nodes, &place, records + 4, 4),
                   4);
  assert_string_equal(records[0].node.id, records[4].node.id);
  records[4].node.contact = true;

  for (back = 0; back < 2; back++)
    {
      mesh_nodes_free(&t->nodes);
      assert_int_equal(mesh_nodes_init(&t->nodes, 8), 0);
      for (n = 0; n < 8; n++)
        {
          assert_int_equal(mesh_nodes_load(&t->nodes,
                                           &records[back ? 7 - n : n]), 0);
        }

      assert_int_equal(t->nodes.count, 7);
      assert_int_equal(find(t, 1)->node.heard, first);
      assert_int_equal(find(t, 1)->talked, talked);
      assert_true(find(t, 1)->node.contact);
    }
}

/****************************************************************************
 * Name: test_nodes_load_strange
 *
 * Description:
 *   A record with an order that no table gives is not taken: the next node
 *   heard would come below all others, and a screen's pages begin again.
 *   The latest time there is, for a last text, is no harm to the next one.
 *
 ****************************************************************************/

static void test_nodes_load_strange(void **state)
{
  FAR struct table_s *t = *state;
  pnut_mesh_node_record_t record;

  memset(&record, 0, sizeof(record));
  record.has_node = true;
  strcpy(record.node.id, id_of(1));
  assert_int_equal(mesh_nodes_load(&t->nodes, &record), -EINVAL);
  record.node.order = UINT32_MAX;
  assert_int_equal(mesh_nodes_load(&t->nodes, &record), -EINVAL);
  record.node.order = 0x80000000;
  assert_int_equal(mesh_nodes_load(&t->nodes, &record), -EINVAL);
  assert_int_equal(t->nodes.count, 0);

  record.node.order = 0x7fffffff;
  record.talked     = INT64_MAX;
  assert_int_equal(mesh_nodes_load(&t->nodes, &record), 0);
  assert_int_equal(hear(t, 2), NEW);
  assert_true(find(t, 2)->node.order > find(t, 1)->node.order);
  assert_int_equal(talk(t, 2), CHANGED);
  assert_int_equal(find(t, 2)->talked, t->when.clock);
}

/****************************************************************************
 * Name: test_nodes_contacts
 *
 * Description:
 *   The contacts' nodes, whole: those new are marked and added, those no
 *   longer among them lose the mark, and go if they were never heard; that
 *   first, so that the new ones have their places.
 *
 ****************************************************************************/

static void test_nodes_contacts(void **state)
{
  FAR struct table_s *t = *state;
  char ids[10][PNUT_NODE_ID_MAX];
  int n;

  for (n = 0; n < 10; n++)
    {
      strcpy(ids[n], id_of(n + 1));
    }

  assert_int_equal(hear(t, 2), NEW);
  assert_int_equal(mesh_nodes_contacts(&t->nodes, ids, 3, &t->when),
                   NEW | CHANGED);
  assert_int_equal(t->nodes.count, 3);
  assert_true(find(t, 1)->node.contact);
  assert_true(find(t, 2)->node.contact);
  assert_true(find(t, 3)->node.contact);
  assert_int_equal(mesh_nodes_contacts(&t->nodes, ids, 3, &t->when), 0);

  /* 1 and 2 are nobody's now: 1 was never heard */

  assert_int_equal(mesh_nodes_contacts(&t->nodes, ids + 2, 1, &t->when),
                   CHANGED | GONE);
  assert_false(there(t, 1));
  assert_false(find(t, 2)->node.contact);
  assert_true(find(t, 3)->node.contact);

  /* More than the table holds, 1 again and an empty one among them: a
   * full table of contacts', and those that were in it stay
   */

  ids[4][0] = '\0';
  assert_int_equal(mesh_nodes_contacts(&t->nodes, ids, 10, &t->when),
                   NEW | CHANGED);
  assert_int_equal(t->nodes.count, 8);
  for (n = 1; n <= 9; n++)
    {
      assert_int_equal(there(t, n), n != 5);
    }

  assert_int_equal(mesh_nodes_contacts(&t->nodes, ids + 5, 5, &t->when),
                   NEW | CHANGED | GONE);
  assert_int_equal(t->nodes.count, 6);
  assert_true(there(t, 10));

  assert_int_equal(mesh_nodes_contacts(&t->nodes, NULL, 0, &t->when),
                   CHANGED | GONE);
  assert_int_equal(t->nodes.count, 1);
  assert_true(there(t, 2));
}

/****************************************************************************
 * Name: test_nodes_contacts_full
 *
 * Description:
 *   A contact's node to add to a full table, and after it in the list one
 *   that is there and would be the next to go: that one stays as it was
 *   heard, and one node alone makes room.
 *
 ****************************************************************************/

static void test_nodes_contacts_full(void **state)
{
  FAR struct table_s *t = *state;
  pnut_mesh_provider_heard_request_t heard;
  char ids[2][PNUT_NODE_ID_MAX];
  int64_t first;
  int n;

  memset(&heard, 0, sizeof(heard));
  strcpy(heard.id, id_of(1));
  strcpy(heard.name, "Made up");
  heard.announced = 1700000000;
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), NEW);
  first = t->when.clock;
  for (n = 2; n <= 8; n++)
    {
      assert_int_equal(hear(t, n), NEW);
    }

  strcpy(ids[0], id_of(11));
  strcpy(ids[1], id_of(1));
  assert_int_equal(mesh_nodes_contacts(&t->nodes, ids, 2, &t->when),
                   NEW | CHANGED | GONE);
  assert_true(find(t, 1)->node.contact);
  assert_string_equal(find(t, 1)->node.name, "Made up");
  assert_int_equal(find(t, 1)->node.heard, first);
  assert_int_equal(find(t, 1)->announced, 1700000000);
  assert_true(find(t, 11)->node.contact);
  assert_false(there(t, 2));
  for (n = 3; n <= 8; n++)
    {
      assert_true(there(t, n));
    }
}

/****************************************************************************
 * Name: test_nodes_due
 *
 * Description:
 *   When the file is written: a minute after a change, 10 minutes after the
 *   last write at the earliest, an hour after a time alone; again what
 *   changed while it was written, and what could not be.
 *
 ****************************************************************************/

static void test_nodes_due(void **state)
{
  FAR struct table_s *t = *state;
  pnut_mesh_provider_heard_request_t heard;
  uint64_t began;

  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), -1);

  /* A new node; more of them do not put it off */

  assert_int_equal(hear(t, 1), NEW);
  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), MINUTE);
  later(t, 39 * SECOND);
  assert_int_equal(hear(t, 2), NEW);
  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), 20 * SECOND);
  later(t, 20 * SECOND);
  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), 0);
  later(t, 5 * SECOND);
  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), 0);

  mesh_nodes_saving(&t->nodes, t->when.ms);
  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), -1);

  /* The time alone: an hour from the first */

  assert_int_equal(hear(t, 1), 0);
  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), HOUR);
  later(t, MINUTE - SECOND);
  assert_int_equal(hear(t, 2), 0);
  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), HOUR - MINUTE);

  /* The signal alone is no reason for more */

  memset(&heard, 0, sizeof(heard));
  strcpy(heard.id, id_of(1));
  heard.has_rssi_dbm = true;
  heard.rssi_dbm     = -80;
  assert_int_equal(mesh_nodes_heard(&t->nodes, &heard, &t->when), SIGNAL);
  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), HOUR - MINUTE);

  /* A mark, 2 minutes after the last write: 10 minutes after it */

  later(t, MINUTE - 2 * SECOND);
  assert_int_equal(talk(t, 1), CHANGED);
  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), 8 * MINUTE);
  later(t, 8 * MINUTE);
  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), 0);

  /* It takes the times with it; it fails: again 10 minutes after */

  began = t->when.ms;
  mesh_nodes_saving(&t->nodes, began);
  assert_int_equal(mesh_nodes_due(&t->nodes, began), -1);
  later(t, 3 * SECOND);
  mesh_nodes_unsaved(&t->nodes, t->when.ms);
  assert_int_equal(mesh_nodes_due(&t->nodes, began), 10 * MINUTE);

  /* A change while it is written is not in it */

  later(t, 10 * MINUTE);
  began = t->when.ms;
  mesh_nodes_saving(&t->nodes, began);
  assert_int_equal(contact(t, 1, true), CHANGED);
  assert_int_equal(mesh_nodes_due(&t->nodes, began), 10 * MINUTE);

  /* An hour after a time alone, whatever came later: long after a write */

  later(t, HOUR);
  mesh_nodes_saving(&t->nodes, t->when.ms);
  later(t, 3 * HOUR);
  assert_int_equal(hear(t, 1), 0);
  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), HOUR);
  later(t, 59 * MINUTE + 30 * SECOND);
  assert_int_equal(talk(t, 2), CHANGED);
  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), 29 * SECOND);

  /* One that went is no more in the file */

  mesh_nodes_saving(&t->nodes, t->when.ms);
  later(t, HOUR);
  assert_int_equal(contact(t, 3, true), NEW | CHANGED);
  mesh_nodes_saving(&t->nodes, t->when.ms);
  later(t, HOUR);
  assert_int_equal(contact(t, 3, false), CHANGED | GONE);
  assert_int_equal(mesh_nodes_due(&t->nodes, t->when.ms), MINUTE);
}

/****************************************************************************
 * Name: test_nodes_flood
 *
 * Description:
 *   A stranger's flood, a made-up node every second for three hours, into a
 *   table with room for 350: nobody with a mark goes, and the file is
 *   written every 10 minutes at most.
 *
 ****************************************************************************/

static void test_nodes_flood(void **state)
{
  FAR struct table_s *t = *state;
  pnut_mesh_provider_heard_request_t heard;
  uint64_t end;
  uint64_t last = 0;
  int writes = 0;
  int pushed = 0;
  int ret;
  int n = 2 * NODES;

  fill(t, 350);
  assert_int_equal(talk(t, 1), CHANGED);
  assert_int_equal(contact(t, 2, true), CHANGED);

  memset(&heard, 0, sizeof(heard));
  end = t->when.ms + 3 * HOUR;
  while (t->when.ms < end)
    {
      strcpy(heard.id, id_of(n++));
      later(t, SECOND);
      ret = mesh_nodes_heard(&t->nodes, &heard, &t->when);
      assert_true(ret == (NEW | GONE) || ret == -ENOSPC);
      pushed += ret > 0;

      if (mesh_nodes_due(&t->nodes, t->when.ms) == 0)
        {
          assert_true(writes == 0 || t->when.ms - last >= 10 * MINUTE);
          mesh_nodes_saving(&t->nodes, t->when.ms);
          last = t->when.ms;
          writes++;
        }
    }

  assert_in_range(pushed, 60, 80);
  assert_in_range(writes, 3, 18);
  assert_true(there(t, 1));
  assert_true(there(t, 2));
  assert_int_equal(t->nodes.count, 350);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
#define NODES_TEST(name) \
  cmocka_unit_test_setup_teardown(name, nodes_setup, nodes_teardown)

  const struct CMUnitTest tests[] =
  {
    NODES_TEST(test_nodes_heard),
    NODES_TEST(test_nodes_no_clock),
    NODES_TEST(test_nodes_key_changed),
    NODES_TEST(test_nodes_marks),
    NODES_TEST(test_nodes_full),
    NODES_TEST(test_nodes_full_clock_back),
    NODES_TEST(test_nodes_talked_clock_back),
    NODES_TEST(test_nodes_strangers),
    NODES_TEST(test_nodes_strangers_room),
    NODES_TEST(test_nodes_by_place),
    NODES_TEST(test_nodes_by_order),
    NODES_TEST(test_nodes_load),
    NODES_TEST(test_nodes_load_more),
    NODES_TEST(test_nodes_load_twice),
    NODES_TEST(test_nodes_load_strange),
    NODES_TEST(test_nodes_contacts),
    NODES_TEST(test_nodes_contacts_full),
    NODES_TEST(test_nodes_due),
    NODES_TEST(test_nodes_flood),
  };

  return cmocka_run_group_tests_name("mesh_nodes", tests, NULL, NULL);
}

/****************************************************************************
 * pnut-os/tests/unit/test_mc_advert.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What a MeshCore node tells of itself (RFC 0039): an advert's data, read
 * and written against the vectors; names cut at whole characters, and put
 * right; the owner's node named by its key.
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

#include <pnut/crypto.h>

#include "mc_advert.h"
#include "mc_packet.h"
#include "mc_vectors.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define BROKEN "\xef\xbf\xbd"     /* U+FFFD */

/* An advert's flags: a position, two fields for later, a name */

#define POSITION 0x10
#define LATER1   0x20
#define LATER2   0x40
#define NAME     0x80

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct position_s
{
  int32_t lat;
  int32_t lon;
  bool there;                     /* On Earth */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct mcv_s g_v;

/* Names that would be put right where they are heard */

static const char *const g_wrong_names[] =
{
  "", "\xffnode", "no\xff" "de", "node\xc4", "a\tb", "a\nb", "ring\a",
  "a\x7f", "a\xc2\x80" "b", "a\xed\xa0\x80", "ab\xff\xff\xff", "a\xef\xbf",
  "a name whose thirty-second byte\xff is bad"
};

static const struct position_s g_positions[] =
{
  { 0, 0, true },
  { 90000000, 180000000, true },
  { -90000000, -180000000, true },
  { 90000001, 0, false },
  { -90000001, 0, false },
  { 0, 180000001, false },
  { 0, -180000001, false },
  { INT32_MIN, INT32_MAX, false },
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The packet's advert as a node takes it: its signature right, over the key,
 * the time and the data; then the data
 */

static bool heard(FAR const uint8_t *raw, int len, FAR uint8_t *key,
                  FAR struct mc_advert_s *advert)
{
  struct mc_packet_s packet;
  struct mc_packet_advert_s a;
  uint8_t covered[36 + MC_PACKET_APP];

  if (mc_packet_read(raw, len, &packet) != OK ||
      mc_packet_advert_read(&packet, &a) != OK)
    {
      return false;
    }

  memcpy(key, a.key, PNUT_ED25519_PUBLIC);
  memcpy(covered, packet.payload, 36);
  memcpy(covered + 36, a.app, a.len);
  return pnut_ed25519_verify(a.key, covered, 36 + a.len,
                             a.signature) == OK &&
         mc_advert_read(a.app, a.len, advert) == OK;
}

/* The data of a name, given in a string, and what is read of it */

static int read_name(FAR const char *name, FAR struct mc_advert_s *advert)
{
  uint8_t app[MC_PACKET_APP];
  size_t len = strlen(name);

  assert_true(len < sizeof(app));
  app[0] = NAME | 1;
  memcpy(app + 1, name, len);
  return mc_advert_read(app, 1 + len, advert);
}

/****************************************************************************
 * Name: test_advert_vectors
 *
 * Description:
 *   Every advert of the vectors, read, and written to the same bytes, its
 *   name as the owner typed it and cut where MeshCore cuts it; but the one
 *   with the fields for later, which are skipped, and which ours never have.
 *
 ****************************************************************************/

static void test_advert_vectors(void **state)
{
  struct mc_advert_s advert;
  uint8_t app[MCV_BYTES];
  uint8_t out[MCV_BYTES];
  char name[MCV_BYTES];
  int64_t number;
  bool later;
  int count = 0;
  int cut = 0;
  int len;
  int ret;
  int n;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  while ((ret = mcv_next(&g_v)) > 0)
    {
      if (strcmp(mcv_field(&g_v, "kind"), "advert") != 0)
        {
          continue;
        }

      len = mcv_bytes(&g_v, "app", app, sizeof(app));
      assert_int_equal(mc_advert_read(app, len, &advert), OK);
      assert_int_equal(mcv_number(&g_v, "type", &number), 0);
      assert_int_equal(advert.kind, number);
      assert_int_equal(advert.position, mcv_field(&g_v, "lat") != NULL);
      if (advert.position)
        {
          assert_int_equal(mcv_number(&g_v, "lat", &number), 0);
          assert_int_equal(advert.lat, number);
          assert_int_equal(mcv_number(&g_v, "lon", &number), 0);
          assert_int_equal(advert.lon, number);
        }

      n = mcv_bytes(&g_v, "name", (FAR uint8_t *)name, sizeof(name) - 1);
      name[n] = '\0';
      assert_string_equal(advert.name, name);

      n = mcv_bytes(&g_v, "asked-name", (FAR uint8_t *)name,
                    sizeof(name) - 1);
      name[n] = '\0';
      if (strlen(name) < sizeof(advert.name))
        {
          cut += strcmp(name, advert.name) != 0;
          strcpy(advert.name, name);
        }

      later = (app[0] & (LATER1 | LATER2)) != 0;
      assert_int_equal(later, mcv_field(&g_v, "feature1") != NULL);
      n = mc_advert_write(&advert, out, MC_PACKET_APP);
      assert_int_equal(n, later ? len - 4 : len);
      if (!later)
        {
          assert_memory_equal(out, app, len);
          assert_int_equal(mc_advert_write(&advert, out, len - 1), -E2BIG);
        }

      count++;
    }

  assert_int_equal(ret, 0);
  mcv_close(&g_v);
  assert_true(count > 7 && cut > 0);
}

/****************************************************************************
 * Name: test_advert_heard
 *
 * Description:
 *   Each advert that the vectors' node b hears: a node, or dropped, as the
 *   vector wants it; but one of its own and one that is not newer, which
 *   are not told here.  A name, a kind or a position that cannot be leave
 *   the node one.
 *
 ****************************************************************************/

static void test_advert_heard(void **state)
{
  struct mc_advert_s advert;
  struct mc_packet_s packet;
  uint8_t raw[MCV_BYTES];
  uint8_t key[PNUT_ED25519_PUBLIC];
  uint8_t own[PNUT_ED25519_PUBLIC];
  FAR const char *name;
  bool node;
  int nodes = 0;
  int count = 0;
  int len;
  int ret;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  assert_int_equal(mcv_find(&g_v, "identity-b"), 1);
  assert_int_equal(mcv_bytes(&g_v, "public", own, sizeof(own)),
                   sizeof(own));

  while ((ret = mcv_next(&g_v)) > 0)
    {
      len = mcv_bytes(&g_v, "packet", raw, sizeof(raw));
      if (strcmp(mcv_field(&g_v, "kind"), "heard") != 0 ||
          mc_packet_read(raw, len, &packet) != OK ||
          packet.type != MC_PACKET_ADVERT)
        {
          continue;
        }

      name = mcv_field(&g_v, "vector");
      node = heard(raw, len, key, &advert) &&
             memcmp(key, own, sizeof(own)) != 0;
      if (node != (strcmp(mcv_field(&g_v, "want"), "advert") == 0))
        {
          fail_msg("%s: %s", name, node ? "a node" : "dropped");
        }

      if (strcmp(name, "odd-advert-name-not-utf-8") == 0)
        {
          assert_string_equal(advert.name, "a" BROKEN "(" BROKEN);
          assert_int_equal(advert.kind, 1);
        }
      else if (strcmp(name, "odd-advert-name-zero") == 0)
        {
          assert_string_equal(advert.name, "ab");
        }
      else if (strcmp(name, "odd-advert-position-wrong") == 0)
        {
          assert_string_equal(advert.name, "Far");
          assert_false(advert.position);
        }
      else if (strcmp(name, "odd-advert-type-9") == 0)
        {
          assert_string_equal(advert.name, "Ninth");
          assert_int_equal(advert.kind, 0);
        }
      else if (strcmp(name, "odd-advert-long") == 0)
        {
          assert_int_equal(strlen(advert.name), 31);
        }

      nodes += node;
      count++;
    }

  assert_int_equal(ret, 0);
  mcv_close(&g_v);
  assert_true(nodes > 5 && count - nodes > 6);
}

/****************************************************************************
 * Name: test_advert_lengths
 *
 * Description:
 *   Data of every length, for every set of flags: read when all that the
 *   flags promise is there, and at least one byte of a name after it.
 *
 ****************************************************************************/

static void test_advert_lengths(void **state)
{
  struct mc_advert_s advert;
  uint8_t app[MC_PACKET_APP];
  bool right;
  int flags;
  int head;
  int len;

  for (flags = 0; flags < 256; flags++)
    {
      memset(app, 'n', sizeof(app));
      app[0] = flags;
      memset(app + 1, 1, 8);
      head = 1 + ((flags & POSITION) != 0 ? 8 : 0) +
             ((flags & LATER1) != 0 ? 2 : 0) +
             ((flags & LATER2) != 0 ? 2 : 0);
      memset(app + head, 'n', sizeof(app) - head);

      for (len = 0; len <= (int)sizeof(app); len++)
        {
          right = (flags & NAME) != 0 && len > head;
          assert_int_equal(mc_advert_read(app, len, &advert),
                           right ? OK : -EBADMSG);
          if (right)
            {
              assert_int_equal(strlen(advert.name), len - head);
              assert_int_equal(advert.name[0], 'n');
              assert_int_equal(advert.position, (flags & POSITION) != 0);
              assert_int_equal(advert.lat,
                               advert.position ? 0x01010101 : 0);
              assert_int_equal(advert.lon,
                               advert.position ? 0x01010101 : 0);
              assert_int_equal(advert.kind,
                               (flags & 15) < 5 ? flags & 15 : 0);
            }
        }

      if ((flags & NAME) != 0)
        {
          app[head] = 0;
          assert_int_equal(mc_advert_read(app, sizeof(app), &advert),
                           -EBADMSG);
        }
    }
}

/****************************************************************************
 * Name: test_advert_names
 *
 * Description:
 *   A name heard is one line of valid text, cut at a whole character where
 *   it grew past its room.
 *
 ****************************************************************************/

static void test_advert_names(void **state)
{
  struct mc_advert_s advert;
  char name[MC_PACKET_APP];
  int i;

  assert_int_equal(read_name("Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87", &advert),
                   OK);
  assert_string_equal(advert.name, "Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87");
  assert_int_equal(read_name("a\tb\r\nc\x1b", &advert), OK);
  assert_string_equal(advert.name, "a" BROKEN "b" BROKEN "c" BROKEN);
  assert_int_equal(read_name("\xff", &advert), OK);
  assert_string_equal(advert.name, BROKEN);

  /* 31 bytes, every second one broken: 63, and 40 are kept */

  for (i = 0; i < 31; i++)
    {
      name[i] = i % 2 == 0 ? 0xff : 'x';
    }

  name[31] = '\0';
  assert_int_equal(read_name(name, &advert), OK);
  assert_int_equal(strlen(advert.name), 40);
  assert_string_equal(advert.name + 36, BROKEN "x");

  name[0] = 'x';
  assert_int_equal(read_name(name, &advert), OK);
  assert_int_equal(strlen(advert.name), 38);
}

/****************************************************************************
 * Name: test_advert_names_cut
 *
 * Description:
 *   A name of ours is cut at a whole character: 31 bytes, 23 beside a
 *   position, for characters of 2, 3 and 4 bytes over the edge.
 *
 ****************************************************************************/

static void test_advert_names_cut(void **state)
{
  static const char *const over[] =
    {
      "\xc5\xbc", "\xe2\x82\xac", "\xf0\x9f\x99\x83"
    };

  struct mc_advert_s advert;
  struct mc_advert_s again;
  uint8_t app[MC_PACKET_APP];
  int room;
  int len;
  int i;
  int k;

  memset(&advert, 0, sizeof(advert));
  advert.kind = 1;
  advert.lat  = 45000000;
  advert.lon  = -45000000;
  for (room = 31; room >= 23; room -= 8)
    {
      advert.position = room == 23;
      for (i = 0; i < 3; i++)
        {
          len = strlen(over[i]);
          for (k = 0; k <= len; k++)
            {
              memset(advert.name, 'n', room - k);
              strcpy(advert.name + room - k, over[i]);
              assert_int_equal(mc_advert_write(&advert, app, sizeof(app)),
                               32 - (k == len ? 0 : k));
              assert_int_equal(mc_advert_read(app,
                                              32 - (k == len ? 0 : k),
                                              &again), OK);
              assert_int_equal(strlen(again.name),
                               room - (k == len ? 0 : k));
              assert_int_equal(again.position, advert.position);
              assert_int_equal(again.lon,
                               advert.position ? -45000000 : 0);
            }
        }
    }
}

/****************************************************************************
 * Name: test_advert_refused
 *
 * Description:
 *   What a node that hears it would leave out or put right is not written:
 *   a kind that has no meaning, or none; a name that is empty, broken in
 *   any place, or has a control character; one with no end.
 *
 ****************************************************************************/

static void test_advert_refused(void **state)
{
  struct mc_advert_s advert;
  uint8_t app[MC_PACKET_APP];
  int kind;
  int i;

  memset(&advert, 0, sizeof(advert));
  advert.position = true;
  strcpy(advert.name, "node");
  for (kind = 0; kind < 256; kind++)
    {
      advert.kind = kind;
      if (kind >= 1 && kind <= 4)
        {
          assert_int_equal(mc_advert_write(&advert, app, sizeof(app)), 13);
          assert_int_equal(app[0], NAME | POSITION | kind);
        }
      else
        {
          assert_int_equal(mc_advert_write(&advert, app, sizeof(app)),
                           -EINVAL);
        }
    }

  advert.kind = 1;
  for (i = 0; i < (int)(sizeof(g_wrong_names) / sizeof(g_wrong_names[0]));
       i++)
    {
      assert_true(strlen(g_wrong_names[i]) < sizeof(advert.name));
      strcpy(advert.name, g_wrong_names[i]);
      assert_int_equal(mc_advert_write(&advert, app, sizeof(app)), -EINVAL);
    }

  memset(advert.name, 'n', sizeof(advert.name));
  assert_int_equal(mc_advert_write(&advert, app, sizeof(app)), -EINVAL);
  advert.name[sizeof(advert.name) - 1] = '\0';
  assert_int_equal(mc_advert_write(&advert, app, sizeof(app)), 32);

  /* The one that stands for what is broken is a character as any other */

  strcpy(advert.name, "a" BROKEN);
  assert_int_equal(mc_advert_write(&advert, app, sizeof(app)), 13);
}

/****************************************************************************
 * Name: test_advert_positions
 *
 * Description:
 *   A position at the edges of the Earth is one, a millionth of a degree
 *   further is none: left out of one heard, and not written.
 *
 ****************************************************************************/

static void test_advert_positions(void **state)
{
  struct mc_advert_s advert;
  struct mc_advert_s again;
  uint8_t app[12] =
    {
      NAME | POSITION | 1, 0, 0, 0, 0, 0, 0, 0, 0, 'F', 'a', 'r'
    };

  uint8_t out[MC_PACKET_APP];
  bool there;
  int i;
  int k;

  memset(&advert, 0, sizeof(advert));
  advert.kind     = 1;
  advert.position = true;
  strcpy(advert.name, "Far");
  for (i = 0; i < (int)(sizeof(g_positions) / sizeof(g_positions[0])); i++)
    {
      there      = g_positions[i].there;
      advert.lat = g_positions[i].lat;
      advert.lon = g_positions[i].lon;
      for (k = 0; k < 4; k++)
        {
          app[1 + k] = (uint32_t)advert.lat >> 8 * k;
          app[5 + k] = (uint32_t)advert.lon >> 8 * k;
        }

      assert_int_equal(mc_advert_read(app, sizeof(app), &again), OK);
      assert_int_equal(again.position, there);
      assert_int_equal(again.lat, there ? advert.lat : 0);
      assert_int_equal(again.lon, there ? advert.lon : 0);
      assert_string_equal(again.name, "Far");

      assert_int_equal(mc_advert_write(&advert, out, sizeof(out)),
                       there ? (int)sizeof(app) : -EINVAL);
      if (there)
        {
          assert_memory_equal(out, app, sizeof(app));
        }
    }

  /* Where it does not go, it does not matter */

  advert.position = false;
  assert_int_equal(mc_advert_write(&advert, out, sizeof(out)), 4);
}

/****************************************************************************
 * Name: test_advert_key_name
 *
 * Description:
 *   The name made from a key: its first four digits, in capitals.
 *
 ****************************************************************************/

static void test_advert_key_name(void **state)
{
  uint8_t key[PNUT_ED25519_PUBLIC];
  char name[MC_ADVERT_KEY_NAME];

  memset(key, 0xee, sizeof(key));
  key[0] = 0x7f;
  key[1] = 0x3a;
  mc_advert_key_name(key, name);
  assert_string_equal(name, "M-7F3A");

  key[0] = 0x01;
  key[1] = 0x00;
  mc_advert_key_name(key, name);
  assert_string_equal(name, "M-0100");
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
    {
      cmocka_unit_test(test_advert_vectors),
      cmocka_unit_test(test_advert_heard),
      cmocka_unit_test(test_advert_lengths),
      cmocka_unit_test(test_advert_names),
      cmocka_unit_test(test_advert_names_cut),
      cmocka_unit_test(test_advert_refused),
      cmocka_unit_test(test_advert_positions),
      cmocka_unit_test(test_advert_key_name),
    };

  return cmocka_run_group_tests(tests, NULL, NULL);
}

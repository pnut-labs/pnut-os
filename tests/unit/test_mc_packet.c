/****************************************************************************
 * pnut-os/tests/unit/test_mc_packet.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The MeshCore provider's packets (RFC 0039): the frame and the payloads,
 * read and written against the packets of vectors/meshcore, at every length
 * there is, and at their limits.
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

#include "mc_packet.h"
#include "mc_vectors.h"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct mcv_s g_v;

/* What the frame refuses, of the vectors */

static FAR const char *const g_no_frame[] =
{
  "bad-one-byte", "bad-region-cut", "bad-version", "bad-hash-size-4",
  "bad-path-past-end", "bad-path-66", "bad-payload-185", "bad-payload-0",
  NULL
};

/* ... and the payload: another type, or a length that is not right */

static FAR const char *const g_not_whole[] =
{
  "bad-type-12", "bad-request", "bad-trace-short", "bad-control", "bad-raw",
  "bad-channel-data", "bad-dm-no-text", "bad-dm-15", "bad-ack-3",
  "bad-multi-type", "bad-multi-short", "bad-channel-short",
  "bad-advert-short", "bad-advert-no-app", NULL
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static bool named(FAR const char *const *list, FAR const char *name)
{
  for (; *list != NULL; list++)
    {
      if (strcmp(*list, name) == 0)
        {
          return true;
        }
    }

  return false;
}

/* A field of the vector read last has these bytes */

static void check_field(FAR const char *name, FAR const uint8_t *bytes,
                        size_t len)
{
  uint8_t want[MCV_BYTES];

  assert_int_equal(mcv_bytes(&g_v, name, want, sizeof(want)), len);
  if (len > 0)
    {
      assert_memory_equal(bytes, want, len);
    }
}

static void check_number(FAR const char *name, int64_t is)
{
  int64_t want;

  assert_int_equal(mcv_number(&g_v, name, &want), 0);
  assert_int_equal(is, want);
}

/* The payload put together from what was read of it is the same */

static void check_payload(FAR const struct mc_packet_s *packet,
                          FAR const uint8_t *payload, int len)
{
  assert_int_equal(len, packet->len);
  assert_memory_equal(payload, packet->payload, len);
}

/****************************************************************************
 * Name: check_vector
 *
 * Description:
 *   A packet that MeshCore made: each field is read as the vector has it,
 *   and written back to the same bytes.
 *
 ****************************************************************************/

static void check_vector(FAR const char *kind)
{
  struct mc_packet_s packet;
  struct mc_packet_sealed_s sealed;
  struct mc_packet_advert_s advert;
  struct mc_packet_returned_s returned;
  uint8_t raw[MCV_BYTES];
  uint8_t out[MCV_BYTES];
  uint8_t plain[MC_PACKET_PLAIN];
  FAR const uint8_t *receipt;
  bool dm = strcmp(kind, "dm") == 0;
  int len;
  int n;

  len = mcv_bytes(&g_v, "packet", raw, sizeof(raw));
  assert_int_equal(mc_packet_read(raw, len, &packet), OK);
  assert_true(mc_packet_whole(&packet));
  assert_int_equal(mc_packet_write(&packet, out, sizeof(out)), len);
  assert_memory_equal(out, raw, len);

  mc_packet_id(&packet, out);
  check_field("hash", out, MC_PACKET_ID);

  if (strcmp(kind, "advert") == 0)
    {
      assert_int_equal(packet.type, MC_PACKET_ADVERT);
      assert_int_equal(mc_packet_advert_read(&packet, &advert), OK);
      check_number("time", advert.time);
      check_field("app", advert.app, advert.len);
      check_field("signature", advert.signature, PNUT_ED25519_SIGNATURE);
      assert_int_equal(mcv_bytes(&g_v, "signed", out, sizeof(out)),
                       36 + advert.len);
      assert_memory_equal(advert.key, out, PNUT_ED25519_PUBLIC);
      n = mc_packet_advert_write(&advert, out, sizeof(out));
      check_payload(&packet, out, n);
      assert_int_equal(mc_packet_sealed_read(&packet, &sealed), -EBADMSG);
      assert_null(mc_packet_receipt(&packet));
    }
  else if (dm || strcmp(kind, "path") == 0)
    {
      assert_int_equal(packet.type, dm ? MC_PACKET_TEXT :
                                         MC_PACKET_RETURNED);
      assert_int_equal(mc_packet_sealed_read(&packet, &sealed), OK);
      assert_int_equal(sealed.to, packet.payload[0]);
      assert_int_equal(sealed.from, packet.payload[1]);
      n = mc_packet_sealed_write(packet.type, &sealed, out, sizeof(out));
      check_payload(&packet, out, n);
      assert_int_equal(mc_packet_advert_read(&packet, &advert), -EBADMSG);
      assert_null(mc_packet_receipt(&packet));

      memset(plain, 0, sizeof(plain));
      n = mcv_bytes(&g_v, "plain", plain, sizeof(plain));
      assert_int_equal((n + MC_PACKET_BLOCK - 1) / MC_PACKET_BLOCK *
                       MC_PACKET_BLOCK, sealed.len - MC_PACKET_CHECK);
      if (!dm)
        {
          assert_int_equal(mc_packet_returned_read(plain,
                                                   sealed.len -
                                                   MC_PACKET_CHECK,
                                                   &returned), OK);
          check_field("path-len", &returned.pathlen, 1);
          check_field("path", returned.path,
                      mc_packet_path_bytes(returned.pathlen));
          mcv_bytes(&g_v, "extra-type", out, 1);
          assert_int_equal(returned.extra, out[0] & 0x0f);
          returned.len = mcv_bytes(&g_v, "extra", out, sizeof(out));
          assert_memory_equal(returned.bytes, out, returned.len);
          if (returned.extra == MC_PACKET_EXTRA_RECEIPT)
            {
              check_field("receipt", returned.bytes, MC_PACKET_RECEIPT);
            }

          assert_int_equal(mc_packet_returned_write(&returned, out, n), n);
          check_field("plain", out, n);
          assert_int_equal(mc_packet_returned_write(&returned, out, n - 1),
                           -E2BIG);
        }
    }
  else if (strcmp(kind, "channel-text") == 0)
    {
      assert_int_equal(packet.type, MC_PACKET_CHANNEL);
      assert_int_equal(mc_packet_sealed_read(&packet, &sealed), OK);
      assert_int_equal(sealed.to, packet.payload[0]);
      assert_int_equal(sealed.from, 0);
      n = mc_packet_sealed_write(packet.type, &sealed, out, sizeof(out));
      check_payload(&packet, out, n);
    }
  else if (strcmp(kind, "ack") == 0 || strcmp(kind, "multi-ack") == 0)
    {
      assert_int_equal(packet.type, kind[0] == 'a' ? MC_PACKET_ACK :
                                                     MC_PACKET_MULTI);
      receipt = mc_packet_receipt(&packet);
      assert_non_null(receipt);
      check_field("receipt", receipt, MC_PACKET_RECEIPT);
      assert_int_equal(mc_packet_sealed_read(&packet, &sealed), -EBADMSG);
    }
  else
    {
      assert_string_equal(kind, "region");
      check_field("code", packet.codes, 2);
      assert_true(mc_packet_flooded(&packet));
    }
}

/****************************************************************************
 * Name: check_heard
 *
 * Description:
 *   A packet that a node hears is refused by the frame, or as not whole,
 *   exactly when the lists above have it.
 *
 ****************************************************************************/

static void check_heard(void)
{
  FAR const char *name = mcv_field(&g_v, "vector");
  FAR const char *value;
  struct mc_packet_s packet;
  struct mc_packet_sealed_s sealed;
  struct mc_packet_advert_s advert;
  uint8_t raw[MCV_BYTES];
  uint8_t out[MCV_BYTES];
  bool whole;
  int len;
  int i;

  for (i = 0; (value = mcv_nth(&g_v, "packet", i)) != NULL; i++)
    {
      len = mcv_hex(value, raw, sizeof(raw));
      assert_true(len > 0);
      if (named(g_no_frame, name))
        {
          assert_int_equal(mc_packet_read(raw, len, &packet), -EBADMSG);
          assert_string_equal(mcv_field(&g_v, "want"), "drop");
          continue;
        }

      assert_int_equal(mc_packet_read(raw, len, &packet), OK);
      assert_int_equal(mc_packet_write(&packet, out, sizeof(out)), len);
      assert_memory_equal(out, raw, len);

      whole = mc_packet_whole(&packet);
      assert_int_equal(whole, !named(g_not_whole, name));
      if (!whole)
        {
          assert_string_equal(mcv_field(&g_v, "want"), "drop");
        }

      /* One reader takes what is whole, and none what is not */

      assert_int_equal((mc_packet_sealed_read(&packet, &sealed) == OK) +
                       (mc_packet_advert_read(&packet, &advert) == OK) +
                       (mc_packet_receipt(&packet) != NULL), whole);
    }
}

/* The first packet of a vector, in raw */

static void read_named(FAR const char *name, FAR uint8_t *raw,
                       FAR struct mc_packet_s *packet)
{
  int len;

  assert_int_equal(mcv_find(&g_v, name), 1);
  len = mcv_bytes(&g_v, "packet", raw, MCV_BYTES);
  assert_int_equal(mc_packet_read(raw, len, packet), OK);
}

/****************************************************************************
 * Name: test_packet_vectors
 *
 * Description:
 *   Every packet of the vectors, read and written back.
 *
 ****************************************************************************/

static void test_packet_vectors(void **state)
{
  FAR const char *kind;
  int checked = 0;
  int heard = 0;
  int ret;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  while ((ret = mcv_next(&g_v)) > 0)
    {
      kind = mcv_field(&g_v, "kind");
      if (strcmp(kind, "heard") == 0 || strcmp(kind, "sequence") == 0)
        {
          check_heard();
          heard++;
        }
      else if (mcv_field(&g_v, "packet") != NULL)
        {
          check_vector(kind);
          checked++;
        }
    }

  assert_int_equal(ret, 0);
  mcv_close(&g_v);
  assert_true(checked > 30 && heard > 90);
}

/****************************************************************************
 * Name: test_packet_ways
 *
 * Description:
 *   How a packet came: by everyone, with or without region codes, its hops
 *   counted whatever the size of their hashes; direct and arrived, or with
 *   repeaters still to pass it on; an advert that another node shared.
 *
 ****************************************************************************/

static void test_packet_ways(void **state)
{
  struct mc_packet_s packet;
  uint8_t raw[MCV_BYTES];

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);

  read_named("dm-heard-2-hops", raw, &packet);
  assert_int_equal(packet.way, MC_PACKET_FLOOD);
  assert_true(mc_packet_flooded(&packet));
  assert_false(mc_packet_on_its_way(&packet));
  assert_int_equal(mc_packet_hops(packet.pathlen), 2);
  assert_int_equal(mc_packet_hash_size(packet.pathlen), 1);

  read_named("dm-heard-size-3", raw, &packet);
  assert_int_equal(packet.pathlen, 0x82);
  assert_int_equal(mc_packet_hops(packet.pathlen), 2);
  assert_int_equal(mc_packet_hash_size(packet.pathlen), 3);
  assert_int_equal(mc_packet_path_bytes(packet.pathlen), 6);

  read_named("dm-heard-region", raw, &packet);
  assert_int_equal(packet.way, MC_PACKET_FLOOD_CODES);
  assert_true(mc_packet_flooded(&packet));
  assert_false(mc_packet_shared(&packet));

  read_named("dm-heard-direct-size-2", raw, &packet);
  assert_int_equal(packet.way, MC_PACKET_DIRECT);
  assert_int_equal(packet.pathlen, 0x40);
  assert_false(mc_packet_flooded(&packet));
  assert_false(mc_packet_on_its_way(&packet));
  assert_false(mc_packet_shared(&packet));

  read_named("bad-dm-on-its-way", raw, &packet);
  assert_false(mc_packet_flooded(&packet));
  assert_true(mc_packet_on_its_way(&packet));
  packet.way = MC_PACKET_DIRECT_CODES;
  assert_false(mc_packet_flooded(&packet));
  assert_true(mc_packet_on_its_way(&packet));

  read_named("advert-shared", raw, &packet);
  assert_int_equal(packet.way, MC_PACKET_DIRECT_CODES);
  assert_true(mc_packet_shared(&packet));
  packet.codes[3] = 1;
  assert_false(mc_packet_shared(&packet));
  packet.way = MC_PACKET_FLOOD_CODES;
  packet.codes[3] = 0;
  assert_false(mc_packet_shared(&packet));

  mcv_close(&g_v);
}

/****************************************************************************
 * Name: test_packet_identity
 *
 * Description:
 *   A packet is the same whichever way it comes; another type or another
 *   payload makes another, the longest payload too.  Of one that is longer
 *   than a packet holds, only what a packet holds is read.
 *
 ****************************************************************************/

static void test_packet_identity(void **state)
{
  struct mc_packet_s packet;
  uint8_t payload[MC_PACKET_PAYLOAD];
  uint8_t over[UINT8_MAX];
  uint8_t path[2] =
    {
      1, 2
    };

  uint8_t first[MC_PACKET_ID];
  uint8_t id[MC_PACKET_ID];

  memset(payload, 0x5a, sizeof(payload));
  memset(&packet, 0, sizeof(packet));
  packet.way     = MC_PACKET_FLOOD;
  packet.type    = MC_PACKET_TEXT;
  packet.payload = payload;
  packet.len     = sizeof(payload);
  mc_packet_id(&packet, first);

  packet.way      = MC_PACKET_DIRECT_CODES;
  packet.codes[0] = 7;
  packet.pathlen  = 2;
  packet.path     = path;
  mc_packet_id(&packet, id);
  assert_memory_equal(id, first, sizeof(id));

  packet.type = MC_PACKET_RETURNED;
  mc_packet_id(&packet, id);
  assert_memory_not_equal(id, first, sizeof(id));

  packet.type = MC_PACKET_TEXT;
  payload[sizeof(payload) - 1] ^= 1;
  mc_packet_id(&packet, id);
  assert_memory_not_equal(id, first, sizeof(id));

  payload[sizeof(payload) - 1] ^= 1;
  packet.len--;
  mc_packet_id(&packet, id);
  assert_memory_not_equal(id, first, sizeof(id));

  memset(over, 0x5a, sizeof(over));
  packet.payload = over;
  packet.len     = sizeof(over);
  mc_packet_id(&packet, id);
  assert_memory_equal(id, first, sizeof(id));
}

/****************************************************************************
 * Name: test_packet_paths
 *
 * Description:
 *   Every path length byte there is: which are a path's, and how long each
 *   is.  One made for a size that no hash has is no path's.
 *
 ****************************************************************************/

static void test_packet_paths(void **state)
{
  static const uint8_t sizes[] =
    {
      0, 4, 5, 128, 255
    };

  int bytes;
  int size;
  int hops;
  int b;

  for (b = 0; b < 256; b++)
    {
      size  = b / 64 + 1;
      hops  = b % 64;
      bytes = size * hops;
      assert_int_equal(mc_packet_hops(b), hops);
      assert_int_equal(mc_packet_hash_size(b), size);
      assert_int_equal(mc_packet_pathlen(hops, size), b);
      assert_int_equal(mc_packet_path_bytes(b),
                       size > 3 || bytes > 64 ? -EINVAL : bytes);
    }

  /* The longest of each size: 63 hops, 32 and 21 */

  assert_int_equal(mc_packet_path_bytes(0x3f), 63);
  assert_int_equal(mc_packet_path_bytes(0x60), 64);
  assert_int_equal(mc_packet_path_bytes(0x95), 63);

  for (size = 0; size < (int)sizeof(sizes); size++)
    {
      for (hops = 0; hops < 64; hops++)
        {
          b = mc_packet_pathlen(hops, sizes[size]);
          assert_int_equal(mc_packet_path_bytes(b), -EINVAL);
        }
    }
}

/****************************************************************************
 * Name: test_packet_lengths
 *
 * Description:
 *   A frame of every length from 0 to 255, on each way, for paths at their
 *   limits: read when all of it is there and the payload has 1 to 184
 *   bytes, and written back as it was.
 *
 ****************************************************************************/

static void test_packet_lengths(void **state)
{
  static const uint8_t pathlens[] =
    {
      0x00, 0x01, 0x3f, 0x40, 0x41, 0x60, 0x61, 0x80, 0x95, 0x96, 0xc0, 0xc1
    };

  struct mc_packet_s packet;
  uint8_t raw[255];
  uint8_t out[255];
  bool right;
  int path;
  int head;
  int way;
  int len;
  int i;
  int k;

  for (way = 0; way < 4; way++)
    {
      for (i = 0; i < (int)sizeof(pathlens); i++)
        {
          for (k = 0; k < (int)sizeof(raw); k++)
            {
              raw[k] = 0x80 ^ k;
            }

          head      = way == 0 || way == 3 ? 5 : 1;
          raw[0]    = MC_PACKET_ACK << 2 | way;
          raw[head] = pathlens[i];
          path      = (pathlens[i] / 64 + 1) * (pathlens[i] % 64);

          for (len = 0; len <= (int)sizeof(raw); len++)
            {
              right = pathlens[i] < 0xc0 && path <= 64 &&
                      len > head + 1 + path &&
                      len <= head + 1 + path + 184;
              assert_int_equal(mc_packet_read(raw, len, &packet),
                               right ? OK : -EBADMSG);
              if (!right)
                {
                  continue;
                }

              assert_int_equal(packet.way, way);
              assert_int_equal(packet.type, MC_PACKET_ACK);
              assert_int_equal(packet.pathlen, pathlens[i]);
              assert_ptr_equal(packet.path, raw + head + 1);
              assert_ptr_equal(packet.payload, raw + head + 1 + path);
              assert_int_equal(packet.len, len - head - 1 - path);
              if (head == 5)
                {
                  assert_memory_equal(packet.codes, raw + 1, 4);
                }
              else
                {
                  assert_memory_equal(packet.codes, "\0\0\0", 4);
                }

              assert_int_equal(mc_packet_write(&packet, out, len), len);
              assert_memory_equal(out, raw, len);
              assert_int_equal(mc_packet_write(&packet, out, len - 1),
                               -E2BIG);
            }
        }
    }

  /* The versions to come */

  for (i = 1; i < 4; i++)
    {
      raw[0] = i << 6 | MC_PACKET_ACK << 2 | MC_PACKET_FLOOD;
      raw[1] = 0;
      assert_int_equal(mc_packet_read(raw, 20, &packet), -EBADMSG);
    }
}

/****************************************************************************
 * Name: test_packet_largest
 *
 * Description:
 *   The largest packet, and what is not written: one byte more of payload,
 *   none, a path or a header that would not be read back.
 *
 ****************************************************************************/

static void test_packet_largest(void **state)
{
  struct mc_packet_s packet;
  struct mc_packet_s good;
  uint8_t bytes[MC_PACKET_PAYLOAD + 1];
  uint8_t raw[MC_PACKET_MAX];

  memset(bytes, 0xee, sizeof(bytes));
  memset(&good, 0, sizeof(good));
  good.way     = MC_PACKET_DIRECT_CODES;
  good.type    = MC_PACKET_ADVERT;
  good.pathlen = mc_packet_pathlen(32, 2);
  good.path    = bytes;
  good.payload = bytes;
  good.len     = MC_PACKET_PAYLOAD;
  assert_int_equal(MC_PACKET_MAX, 254);
  assert_int_equal(mc_packet_write(&good, raw, sizeof(raw)), 254);
  assert_int_equal(mc_packet_read(raw, 254, &packet), OK);

  packet     = good;
  packet.len = MC_PACKET_PAYLOAD + 1;
  assert_int_equal(mc_packet_write(&packet, raw, sizeof(raw)), -EINVAL);
  packet.len = 0;
  assert_int_equal(mc_packet_write(&packet, raw, sizeof(raw)), -EINVAL);

  packet         = good;
  packet.pathlen = mc_packet_pathlen(33, 2);
  assert_int_equal(mc_packet_write(&packet, raw, sizeof(raw)), -EINVAL);
  packet.pathlen = mc_packet_pathlen(0, 4);
  assert_int_equal(mc_packet_write(&packet, raw, sizeof(raw)), -EINVAL);

  packet     = good;
  packet.way = 4;
  assert_int_equal(mc_packet_write(&packet, raw, sizeof(raw)), -EINVAL);
  packet      = good;
  packet.type = 16;
  assert_int_equal(mc_packet_write(&packet, raw, sizeof(raw)), -EINVAL);
}

/****************************************************************************
 * Name: test_packet_payloads
 *
 * Description:
 *   Each type's payload at every length from 1 to 184: whole, and read,
 *   when its length is right for it; written back as it was.
 *
 ****************************************************************************/

static void test_packet_payloads(void **state)
{
  struct mc_packet_s packet;
  struct mc_packet_sealed_s sealed;
  struct mc_packet_advert_s advert;
  uint8_t payload[MC_PACKET_PAYLOAD];
  uint8_t out[MC_PACKET_PAYLOAD];
  bool right;
  int head;
  int type;
  int len;
  int i;

  for (i = 0; i < (int)sizeof(payload); i++)
    {
      payload[i] = i;
    }

  payload[0] = 0x13;              /* A receipt, one more to come */

  for (type = 0; type < 16; type++)
    {
      for (len = 1; len <= MC_PACKET_PAYLOAD; len++)
        {
          memset(&packet, 0, sizeof(packet));
          packet.way     = MC_PACKET_FLOOD;
          packet.type    = type;
          packet.payload = payload;
          packet.len     = len;
          head           = type == MC_PACKET_CHANNEL ? 1 : 2;

          switch (type)
            {
              case MC_PACKET_TEXT:
              case MC_PACKET_CHANNEL:
              case MC_PACKET_RETURNED:
                right = len >= head + 18 && (len - head - 2) % 16 == 0;
                assert_int_equal(mc_packet_sealed_read(&packet, &sealed),
                                 right ? OK : -EBADMSG);
                if (right)
                  {
                    assert_int_equal(sealed.to, payload[0]);
                    assert_int_equal(sealed.from, head == 2 ? 1 : 0);
                    assert_int_equal(sealed.len, len - head);
                    assert_ptr_equal(sealed.sealed, payload + head);
                    assert_int_equal(mc_packet_sealed_write(type, &sealed,
                                                            out, len), len);
                    assert_memory_equal(out, payload, len);
                    assert_int_equal(mc_packet_sealed_write(type, &sealed,
                                                            out, len - 1),
                                     -E2BIG);
                  }
                break;

              case MC_PACKET_ACK:
              case MC_PACKET_MULTI:
                right = len >= (type == MC_PACKET_ACK ? 4 : 5);
                assert_ptr_equal(mc_packet_receipt(&packet),
                                 !right ? NULL : type == MC_PACKET_ACK ?
                                 payload : payload + 1);
                break;

              case MC_PACKET_ADVERT:
                right = len > 100;
                assert_int_equal(mc_packet_advert_read(&packet, &advert),
                                 right ? OK : -EBADMSG);
                if (right)
                  {
                    assert_int_equal(advert.len,
                                     len > 132 ? 32 : len - 100);
                  }
                break;

              default:
                right = false;
                break;
            }

          assert_int_equal(mc_packet_whole(&packet), right);
        }
    }

  /* A multipart of something else */

  packet.type = MC_PACKET_MULTI;
  packet.len  = 7;
  assert_true(mc_packet_whole(&packet));
  payload[0]  = 0x12;
  assert_null(mc_packet_receipt(&packet));
  assert_false(mc_packet_whole(&packet));
}

/****************************************************************************
 * Name: test_packet_payloads_written
 *
 * Description:
 *   What is sealed may stand at its place in the payload already.  Refused:
 *   half a block, none, a block too many, a type that is not sealed; an
 *   advert without data or with too much.
 *
 ****************************************************************************/

static void test_packet_payloads_written(void **state)
{
  struct mc_packet_sealed_s sealed;
  struct mc_packet_advert_s advert;
  uint8_t bytes[MC_PACKET_SEALED + MC_PACKET_BLOCK];
  uint8_t out[MCV_BYTES];
  uint8_t want[2 + MC_PACKET_SEALED];
  int i;

  for (i = 0; i < (int)sizeof(bytes); i++)
    {
      bytes[i] = 0xff - i;
    }

  sealed.to     = 0x63;
  sealed.from   = 0x55;
  sealed.len    = MC_PACKET_SEALED;
  sealed.sealed = bytes;
  want[0]       = 0x63;
  want[1]       = 0x55;
  memcpy(want + 2, bytes, MC_PACKET_SEALED);
  assert_int_equal(mc_packet_sealed_write(MC_PACKET_TEXT, &sealed, out,
                                          sizeof(out)), sizeof(want));
  assert_memory_equal(out, want, sizeof(want));

  memset(out, 0, sizeof(out));
  memcpy(out + 2, bytes, MC_PACKET_SEALED);
  sealed.sealed = out + 2;
  assert_int_equal(mc_packet_sealed_write(MC_PACKET_TEXT, &sealed, out,
                                          sizeof(out)), sizeof(want));
  assert_memory_equal(out, want, sizeof(want));

  sealed.sealed = bytes;
  for (i = 0; i < 256; i++)
    {
      sealed.len = i;
      assert_int_equal(mc_packet_sealed_write(MC_PACKET_CHANNEL, &sealed,
                                              out, sizeof(out)),
                       i >= 18 && i <= 178 && i % 16 == 2 ? i + 1 : -EINVAL);
    }

  sealed.len = 18;
  assert_int_equal(mc_packet_sealed_write(MC_PACKET_ACK, &sealed, out,
                                          sizeof(out)), -EINVAL);

  advert.time      = 0x01020304;
  advert.key       = bytes;
  advert.signature = bytes + 32;
  advert.app       = bytes + 96;
  for (i = 0; i < 256; i++)
    {
      advert.len = i;
      assert_int_equal(mc_packet_advert_write(&advert, out, sizeof(out)),
                       i >= 1 && i <= 32 ? 100 + i : -EINVAL);
    }

  advert.len = 32;
  assert_int_equal(mc_packet_advert_write(&advert, out, 132), 132);
  assert_memory_equal(out, bytes, 32);
  assert_memory_equal(out + 32, "\x04\x03\x02\x01", 4);
  assert_memory_equal(out + 36, bytes + 32, 96);
  assert_int_equal(mc_packet_advert_write(&advert, out, 131), -E2BIG);
}

/****************************************************************************
 * Name: test_packet_returned
 *
 * Description:
 *   A returned path's inside, for every path length byte and every length
 *   from 0 to 176: read when the path, what follows it and, where that is a
 *   receipt, its 4 bytes are there; else refused.
 *
 ****************************************************************************/

static void test_packet_returned(void **state)
{
  static const uint8_t extras[] =
    {
      0x03, 0xf3, 0xff, 0x01, 0x00
    };

  struct mc_packet_returned_s returned;
  struct mc_packet_returned_s again;
  uint8_t plain[MC_PACKET_PLAIN];
  uint8_t out[MCV_BYTES];
  bool right;
  int extra;
  int path;
  int len;
  int b;
  int i;
  int n;

  for (i = 0; i < (int)sizeof(extras); i++)
    {
      extra = extras[i] & 0x0f;
      for (b = 0; b < 256; b++)
        {
          for (n = 0; n < (int)sizeof(plain); n++)
            {
              plain[n] = 0xa0 ^ n;
            }

          path     = (b / 64 + 1) * (b % 64);
          plain[0] = b;
          if (path + 1 < (int)sizeof(plain))
            {
              plain[path + 1] = extras[i];
            }

          for (len = 0; len <= (int)sizeof(plain); len++)
            {
              right = b < 0xc0 && path <= 64 &&
                      len >= path + 2 + (extra == 3 ? 4 : 0);
              assert_int_equal(mc_packet_returned_read(plain, len,
                                                       &returned),
                               right ? OK : -EBADMSG);
              if (!right)
                {
                  continue;
                }

              assert_int_equal(returned.pathlen, b);
              assert_ptr_equal(returned.path, plain + 1);
              assert_int_equal(returned.extra, extra);
              assert_ptr_equal(returned.bytes, plain + path + 2);
              assert_int_equal(returned.len, len - path - 2);

              assert_int_equal(mc_packet_returned_write(&returned, out,
                                                        sizeof(out)), len);
              assert_int_equal(mc_packet_returned_read(out, len, &again),
                               OK);
              assert_int_equal(again.extra, extra);
              assert_memory_equal(out, plain, path + 1);
              assert_memory_equal(out + path + 2, plain + path + 2,
                                  len - path - 2);
            }
        }
    }
}

/****************************************************************************
 * Name: test_packet_returned_written
 *
 * Description:
 *   The longest one that goes, a path of 64 bytes and a receipt; and those
 *   that do not: a path too long, a receipt cut short, more than a packet
 *   holds, another kind of thing after the path.
 *
 ****************************************************************************/

static void test_packet_returned_written(void **state)
{
  struct mc_packet_returned_s returned;
  uint8_t bytes[MC_PACKET_PLAIN];
  uint8_t plain[MCV_BYTES];

  memset(bytes, 0x77, sizeof(bytes));
  memset(&returned, 0, sizeof(returned));
  returned.pathlen = mc_packet_pathlen(32, 2);
  returned.path    = bytes;
  returned.extra   = MC_PACKET_EXTRA_RECEIPT;
  returned.bytes   = bytes;
  returned.len     = 6;
  assert_int_equal(mc_packet_returned_write(&returned, plain, 72), 72);
  assert_int_equal(plain[0], 0x60);
  assert_int_equal(plain[65], 0x03);
  assert_int_equal(mc_packet_returned_write(&returned, plain, 71), -E2BIG);

  returned.len = 3;
  assert_int_equal(mc_packet_returned_write(&returned, plain,
                                            sizeof(plain)), -EINVAL);
  returned.len = MC_PACKET_PLAIN - 65;
  assert_int_equal(mc_packet_returned_write(&returned, plain,
                                            sizeof(plain)), -EINVAL);
  returned.len--;
  assert_int_equal(mc_packet_returned_write(&returned, plain,
                                            sizeof(plain)),
                   MC_PACKET_PLAIN);

  returned.len   = 6;
  returned.extra = 16;
  assert_int_equal(mc_packet_returned_write(&returned, plain,
                                            sizeof(plain)), -EINVAL);
  returned.extra   = MC_PACKET_EXTRA_NONE;
  returned.pathlen = mc_packet_pathlen(33, 2);
  assert_int_equal(mc_packet_returned_write(&returned, plain,
                                            sizeof(plain)), -EINVAL);

  returned.pathlen = 0;
  returned.len     = 4;
  assert_int_equal(mc_packet_returned_write(&returned, plain,
                                            sizeof(plain)), 6);
  assert_int_equal(plain[1], 0xff);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
    {
      cmocka_unit_test(test_packet_vectors),
      cmocka_unit_test(test_packet_ways),
      cmocka_unit_test(test_packet_identity),
      cmocka_unit_test(test_packet_paths),
      cmocka_unit_test(test_packet_lengths),
      cmocka_unit_test(test_packet_largest),
      cmocka_unit_test(test_packet_payloads),
      cmocka_unit_test(test_packet_payloads_written),
      cmocka_unit_test(test_packet_returned),
      cmocka_unit_test(test_packet_returned_written),
    };

  return cmocka_run_group_tests(tests, NULL, NULL);
}

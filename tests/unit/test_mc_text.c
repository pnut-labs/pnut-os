/****************************************************************************
 * pnut-os/tests/unit/test_mc_text.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The inside of MeshCore's texts (RFC 0039): read and written against the
 * vectors, those that a node hears opened first with their keys; MeshCore's
 * UTF-8 check against vectors/meshcore/utf8.txt; broken characters put
 * right; the keys against duplicates.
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

#include "mc_packet.h"
#include "mc_text.h"
#include "mc_utf8.h"
#include "mc_vectors.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define BROKEN "\xef\xbf\xbd"     /* U+FFFD */

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A secret that a text may be sealed with, and the bytes in the clear that
 * say so
 */

struct secret_s
{
  uint8_t type;                   /* MC_PACKET_TEXT or MC_PACKET_CHANNEL */
  uint8_t to;
  uint8_t from;
  uint8_t key[32];
};

/* A channel's line, taken apart */

struct sender_s
{
  FAR const char *text;
  int name;                       /* Its length, 0 for none */
  FAR const char *body;
};

/* Bytes from the air, and what is shown of them */

struct clean_s
{
  FAR const char *in;
  FAR const char *lines;          /* In a text */
  FAR const char *line;           /* In a name; NULL: the same */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct mcv_s g_v;

/* Lines in a channel, and who sent what in each */

static const struct sender_s g_senders[] =
{
  { "M-7F3A: hello", 6, "hello" },
  { "M-7F3A: at: noon", 6, "at: noon" },
  { "a:b: hello", 3, "hello" },
  { "a: ", 1, "" },
  { ": hello", 0, ": hello" },
  { "hello", 0, "hello" },
  { "hello:", 0, "hello:" },
  { "18:00 at the pier", 0, "18:00 at the pier" },
  { "", 0, "" },
  { "nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn: 31", 31, "31" },
  { "nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn: 32", 0,
    "nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn: 32" },
  { "nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn: a: b", 0,
    "nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn: a: b" },
};

/* What a text or a name from the air is shown as: one that is right; runs
 * at the start, in the middle and at the end, and U+FFFD itself; characters
 * cut short by another; forms that are too long, surrogates, over U+10FFFF;
 * DEL and the control characters of two bytes, to the last; tab and new
 * lines, which a name has none of
 */

static const struct clean_s g_clean[] =
{
  { "", "", NULL },
  { "Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 \xf0\x9f\x99\x83",
    "Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 \xf0\x9f\x99\x83", NULL },
  { "\xff", BROKEN, NULL },
  { "\xff\xfe\x80 b\xc3", BROKEN " b" BROKEN, NULL },
  { "a\x07\x1b\xff\x01z", "a" BROKEN "z", NULL },
  { "a\x07" "b\x07" "c", "a" BROKEN "b" BROKEN "c", NULL },
  { BROKEN "\xff", BROKEN BROKEN, NULL },
  { "\xe2\x82(", BROKEN "(", NULL },
  { "\xe2\x82\xc5\xbc", BROKEN "\xc5\xbc", NULL },
  { "\xc0\xaf \xe0\x80\xaf", BROKEN " " BROKEN, NULL },
  { "\xed\xa0\x80\xed\xb0\x80", BROKEN, NULL },
  { "\xf4\x90\x80\x80.\xf4\x8f\xbf\xbf", BROKEN ".\xf4\x8f\xbf\xbf",
    NULL },
  { "a\x7f" "b\xc2\x80\xc2\x9f" "c\xc2\xa0",
    "a" BROKEN "b" BROKEN "c\xc2\xa0", NULL },
  { "a\tb", "a\tb", "a" BROKEN "b" },
  { "a\nb", "a\nb", "a" BROKEN "b" },
  { "a\r\nb", "a\nb", "a" BROKEN "b" },
  { "a\rb", "a\nb", "a" BROKEN "b" },
  { "a\r\r\n\nb\r", "a\n\n\nb\n", "a" BROKEN "b" BROKEN },
  { "a\r\x07\nb", "a\n" BROKEN "\nb", "a" BROKEN "b" },
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A field as a string of its bytes */

static FAR char *field_text(FAR const char *name, FAR char *buf)
{
  int len = mcv_bytes(&g_v, name, (FAR uint8_t *)buf, MCV_BYTES);

  assert_true(len >= 0 && len < MCV_BYTES);
  buf[len] = '\0';
  return buf;
}

/* The inside as it is decrypted: padded with zeros to whole blocks */

static int field_plain(FAR uint8_t *plain, FAR int *len)
{
  memset(plain, 0, MCV_BYTES);
  *len = mcv_bytes(&g_v, "plain", plain, MCV_BYTES);
  assert_true(*len > 0);
  return (*len + 15) / 16 * 16;
}

static void find_bytes(FAR const char *vector, FAR const char *field,
                       FAR uint8_t *buf, int len)
{
  assert_int_equal(mcv_find(&g_v, vector), 1);
  assert_int_equal(mcv_bytes(&g_v, field, buf, len), len);
}

/* What the node b knows: the nodes a and c, and three channels */

static void find_secrets(FAR struct secret_s *secrets)
{
  uint8_t b[32];
  uint8_t pub[32];

  memset(secrets, 0, 5 * sizeof(*secrets));
  find_bytes("identity-b", "public", b, 32);
  find_bytes("identity-a", "public", pub, 32);
  secrets[0].type = MC_PACKET_TEXT;
  secrets[0].to   = b[0];
  secrets[0].from = pub[0];
  find_bytes("shared-a-b", "shared", secrets[0].key, 32);

  find_bytes("identity-c", "public", pub, 32);
  secrets[1].type = MC_PACKET_TEXT;
  secrets[1].to   = b[0];
  secrets[1].from = pub[0];
  find_bytes("shared-c-b", "shared", secrets[1].key, 32);

  secrets[2].type = MC_PACKET_CHANNEL;
  find_bytes("channel-key-1", "key", secrets[2].key, 16);
  find_bytes("channel-key-1", "channel-hash", &secrets[2].to, 1);
  secrets[3].type = MC_PACKET_CHANNEL;
  find_bytes("channel-key-2", "key", secrets[3].key, 16);
  find_bytes("channel-key-2", "channel-hash", &secrets[3].to, 1);
  secrets[4].type = MC_PACKET_CHANNEL;
  find_bytes("channel-key-tag", "key", secrets[4].key, 16);
  find_bytes("channel-key-tag", "channel-hash", &secrets[4].to, 1);
}

/* The inside of a text, with the secret whose check is right: its bytes, or
 * 0 when it is for nobody here
 */

static int unseal(FAR const struct secret_s *secrets,
                  FAR const struct mc_packet_s *packet, FAR uint8_t *plain)
{
  struct mc_packet_sealed_s s;
  uint8_t mac[PNUT_SHA256_BYTES];
  int len;
  int i;

  if (mc_packet_on_its_way(packet) ||
      mc_packet_sealed_read(packet, &s) != OK)
    {
      return 0;
    }

  len = s.len - MC_PACKET_CHECK;
  for (i = 0; i < 5; i++)
    {
      if (secrets[i].type != packet->type || secrets[i].to != s.to ||
          secrets[i].from != s.from)
        {
          continue;
        }

      pnut_hmac_sha256(secrets[i].key, 32, s.sealed + MC_PACKET_CHECK, len,
                       mac);
      if (pnut_equal(mac, s.sealed, MC_PACKET_CHECK))
        {
          assert_int_equal(pnut_aes_ecb_decrypt(secrets[i].key, 16,
                                                s.sealed + MC_PACKET_CHECK,
                                                len, plain), OK);
          return len;
        }
    }

  return 0;
}

/* The inside of the packet a vector has */

static int unseal_named(FAR const struct secret_s *secrets,
                        FAR const char *name, FAR uint8_t *plain)
{
  struct mc_packet_s packet;
  uint8_t raw[MCV_BYTES];
  int len;

  assert_int_equal(mcv_find(&g_v, name), 1);
  len = mcv_bytes(&g_v, "packet", raw, sizeof(raw));
  assert_int_equal(mc_packet_read(raw, len, &packet), OK);
  len = unseal(secrets, &packet, plain);
  assert_true(len > 0);
  return len;
}

static void clean(FAR const struct mc_text_s *text, FAR char *shown)
{
  mc_text_clean(text->body, text->bodylen, true, shown, MC_TEXT_SHOWN);
}

/****************************************************************************
 * Name: test_text_utf8
 *
 * Description:
 *   MeshCore's two functions say of each text of utf8.txt what MeshCore
 *   says; and the second counts whole characters alone, and looks at no
 *   byte past the room there is.
 *
 ****************************************************************************/

static void test_text_utf8(void **state)
{
  static const char mixed[] = "a\xc4\x85\xe2\x82\xac\xf0\x9f\x99\x83z";
  static const uint8_t whole[] =
    {
      0, 1, 1, 3, 3, 3, 6, 6, 6, 6, 10, 11, 11, 11
    };

  struct mcv_text_s text;
  FAR const char *bytes = (FAR const char *)text.bytes;
  size_t end;
  int count = 0;
  int ret;
  int i;

  assert_int_equal(mcv_open(&g_v, MCV_TEXTS), 0);
  while ((ret = mcv_text(&g_v, &text)) > 0)
    {
      assert_int_equal(mc_utf8_text(text.bytes, text.len), text.taken);

      end = strnlen(bytes, text.len);
      assert_int_equal(mc_utf8_prefix(bytes, text.len) == end, text.strict);
      assert_int_equal(mc_utf8_prefix(bytes, text.len), text.name);
      count++;
    }

  assert_int_equal(ret, 0);
  mcv_close(&g_v);
  assert_true(count > 50);

  for (i = 0; i < (int)sizeof(whole); i++)
    {
      assert_int_equal(mc_utf8_prefix(mixed, i), whole[i]);
    }

  /* The byte after the room would make it whole */

  assert_int_equal(mc_utf8_prefix("\xc4\x85", 1), 0);
  assert_int_equal(mc_utf8_prefix("", 0), 0);
}

/****************************************************************************
 * Name: test_text_nodes
 *
 * Description:
 *   Each text to a node of the vectors, read, and written to the same bytes:
 *   every try, the longest, one that fills its last block.  Its receipt is
 *   made of what the header says.
 *
 ****************************************************************************/

static void test_text_nodes(void **state)
{
  struct mc_text_s text;
  uint8_t plain[MCV_BYTES];
  uint8_t out[MCV_BYTES];
  uint8_t covered[MC_TEXT_HEAD + MC_TEXT_HEARD + 32];
  uint8_t hash[PNUT_SHA256_BYTES];
  uint8_t pubs[2][32];
  char want[MCV_BYTES];
  FAR const char *from;
  int64_t number;
  int count = 0;
  int blocks;
  int len;
  int ret;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  find_bytes("identity-a", "public", pubs[0], 32);
  find_bytes("identity-c", "public", pubs[1], 32);

  while ((ret = mcv_next(&g_v)) > 0)
    {
      if (strcmp(mcv_field(&g_v, "kind"), "dm") != 0)
        {
          continue;
        }

      blocks = field_plain(plain, &len);
      assert_int_equal(mc_text_node_read(plain, blocks, &text), OK);
      assert_int_equal(mcv_number(&g_v, "time", &number), 0);
      assert_int_equal(text.time, number);
      assert_int_equal(mcv_number(&g_v, "attempt", &number), 0);
      assert_int_equal(text.attempt, number);
      field_text("text", want);
      assert_int_equal(text.len, strlen(want));
      assert_memory_equal(text.text, want, text.len);
      assert_int_equal(text.namelen, 0);
      assert_int_equal(text.bodylen, text.len);
      assert_ptr_equal(text.body, text.text);

      assert_int_equal(mc_text_node_write(text.time, text.attempt, want, out,
                                          MC_TEXT_PLAIN), len);
      assert_memory_equal(out, plain, len);
      assert_int_equal(mc_text_node_write(text.time, text.attempt, want, out,
                                          len - 1), -E2BIG);

      from = mcv_field(&g_v, "from");
      assert_true(strcmp(from, "a") == 0 || strcmp(from, "c") == 0);
      memcpy(covered, plain, MC_TEXT_HEAD + text.len);
      memcpy(covered + MC_TEXT_HEAD + text.len, pubs[from[0] == 'c'], 32);
      pnut_sha256(covered, MC_TEXT_HEAD + text.len + 32, hash);
      assert_int_equal(mcv_bytes(&g_v, "receipt", out, 4), 4);
      assert_memory_equal(hash, out, 4);
      count++;
    }

  assert_int_equal(ret, 0);
  mcv_close(&g_v);
  assert_true(count > 10);
}

/****************************************************************************
 * Name: test_text_channels
 *
 * Description:
 *   Each text to a channel of the vectors, its sender taken off, and
 *   written to the same bytes; but one that was cut in the middle of a
 *   character, which we never write.
 *
 ****************************************************************************/

static void test_text_channels(void **state)
{
  struct mc_text_s text;
  uint8_t plain[MCV_BYTES];
  uint8_t out[MCV_BYTES];
  char sender[MCV_BYTES];
  char asked[MCV_BYTES];
  char line[MCV_BYTES];
  char shown[MC_TEXT_SHOWN];
  int64_t number;
  int count = 0;
  int cut = 0;
  int blocks;
  int len;
  int ret;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  while ((ret = mcv_next(&g_v)) > 0)
    {
      if (strcmp(mcv_field(&g_v, "kind"), "channel-text") != 0)
        {
          continue;
        }

      blocks = field_plain(plain, &len);
      assert_int_equal(mc_text_channel_read(plain, blocks, &text), OK);
      assert_int_equal(mcv_number(&g_v, "time", &number), 0);
      assert_int_equal(text.time, number);
      assert_int_equal(text.attempt, 0);

      field_text("body", line);
      assert_int_equal(text.len, strlen(line));
      assert_memory_equal(text.text, line, text.len);
      field_text("sender", sender);
      assert_int_equal(text.namelen, strlen(sender));
      assert_memory_equal(text.text, sender, text.namelen);
      assert_ptr_equal(text.body, text.text + text.namelen + 2);
      assert_int_equal(text.bodylen, text.len - text.namelen - 2);

      field_text("asked-text", asked);
      if (strlen(asked) > text.bodylen)
        {
          assert_int_equal(mc_text_channel_write(text.time, sender, asked,
                                                 out, sizeof(out)),
                           -EINVAL);
          clean(&text, shown);
          assert_string_equal(shown + strlen(shown) - 4, "y" BROKEN);
          cut++;
          continue;
        }

      assert_int_equal(mc_text_channel_write(text.time, sender, asked, out,
                                             MC_TEXT_PLAIN), len);
      assert_memory_equal(out, plain, len);
      assert_int_equal(mc_text_channel_write(text.time, sender, asked, out,
                                             len - 1), -E2BIG);
      count++;
    }

  assert_int_equal(ret, 0);
  mcv_close(&g_v);
  assert_true(count > 3 && cut == 1);
}

/****************************************************************************
 * Name: test_text_heard
 *
 * Description:
 *   Each text that the vectors' node b hears, opened with its keys: handed
 *   on or dropped as the vector wants it.
 *
 ****************************************************************************/

static void test_text_heard(void **state)
{
  struct secret_s secrets[5];
  struct mc_packet_s packet;
  struct mc_text_s text;
  uint8_t raw[MCV_BYTES];
  uint8_t plain[MC_PACKET_PLAIN];
  FAR const char *is;
  int taken = 0;
  int count = 0;
  int len;
  int ret;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  find_secrets(secrets);
  while ((ret = mcv_next(&g_v)) > 0)
    {
      if (strcmp(mcv_field(&g_v, "kind"), "heard") != 0)
        {
          continue;
        }

      len = mcv_bytes(&g_v, "packet", raw, sizeof(raw));
      if (mc_packet_read(raw, len, &packet) != OK ||
          (packet.type != MC_PACKET_TEXT &&
           packet.type != MC_PACKET_CHANNEL))
        {
          continue;
        }

      is  = "drop";
      len = unseal(secrets, &packet, plain);
      if (len > 0 && packet.type == MC_PACKET_TEXT &&
          mc_text_node_read(plain, len, &text) == OK)
        {
          is = "text";
        }

      if (len > 0 && packet.type == MC_PACKET_CHANNEL &&
          mc_text_channel_read(plain, len, &text) == OK)
        {
          is = "channel-text";
        }

      if (strcmp(is, mcv_field(&g_v, "want")) != 0)
        {
          fail_msg("%s: %s, not %s", mcv_field(&g_v, "vector"), is,
                   mcv_field(&g_v, "want"));
        }

      taken += is[0] != 'd';
      count++;
    }

  assert_int_equal(ret, 0);
  mcv_close(&g_v);
  assert_true(taken > 12 && count - taken > 15);
}

/****************************************************************************
 * Name: test_text_odd
 *
 * Description:
 *   Texts that are taken and no screen may show as they are, as they came
 *   and as they are shown; the longest there are, with no zero after them;
 *   another kind of text.
 *
 ****************************************************************************/

static void test_text_odd(void **state)
{
  struct secret_s secrets[5];
  struct mc_text_s text;
  uint8_t plain[MC_PACKET_PLAIN];
  char shown[MC_TEXT_SHOWN];
  int len;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  find_secrets(secrets);

  len = unseal_named(secrets, "odd-dm-surrogate", plain);
  assert_int_equal(mc_text_node_read(plain, len, &text), OK);
  assert_int_equal(text.len, 4);
  assert_memory_equal(text.text, "a\xed\xa0\x80", 4);
  clean(&text, shown);
  assert_string_equal(shown, "a" BROKEN);

  len = unseal_named(secrets, "odd-dm-beyond", plain);
  assert_int_equal(mc_text_node_read(plain, len, &text), OK);
  clean(&text, shown);
  assert_string_equal(shown, "a" BROKEN);

  len = unseal_named(secrets, "odd-channel-not-utf-8", plain);
  assert_int_equal(mc_text_channel_read(plain, len, &text), OK);
  assert_int_equal(text.namelen, 3);
  clean(&text, shown);
  assert_string_equal(shown, "a" BROKEN "(");

  len = unseal_named(secrets, "odd-channel-control", plain);
  assert_int_equal(mc_text_channel_read(plain, len, &text), OK);
  clean(&text, shown);
  assert_string_equal(shown, "ring" BROKEN);

  len = unseal_named(secrets, "odd-channel-no-name", plain);
  assert_int_equal(mc_text_channel_read(plain, len, &text), OK);
  assert_int_equal(text.namelen, 0);
  assert_true(text.bodylen > 0);
  assert_ptr_equal(text.body, text.text);

  len = unseal_named(secrets, "odd-dm-empty", plain);
  assert_int_equal(mc_text_node_read(plain, len, &text), OK);
  assert_int_equal(text.len, 0);

  len = unseal_named(secrets, "odd-dm-171", plain);
  assert_int_equal(len, MC_PACKET_PLAIN);
  assert_int_equal(mc_text_node_read(plain, len, &text), OK);
  assert_int_equal(text.len, MC_TEXT_HEARD);
  clean(&text, shown);
  assert_int_equal(strlen(shown), MC_TEXT_HEARD);

  len = unseal_named(secrets, "odd-channel-171", plain);
  assert_int_equal(mc_text_channel_read(plain, len, &text), OK);
  assert_int_equal(text.len, MC_TEXT_HEARD);
  assert_int_equal(text.bodylen, MC_TEXT_HEARD - 5);

  len = unseal_named(secrets, "odd-dm-command", plain);
  assert_int_equal(mc_text_node_read(plain, len, &text), -ENOTSUP);
  len = unseal_named(secrets, "bad-channel-type", plain);
  assert_int_equal(mc_text_channel_read(plain, len, &text), -ENOTSUP);
  len = unseal_named(secrets, "bad-dm-control", plain);
  assert_int_equal(mc_text_node_read(plain, len, &text), -EBADMSG);

  mcv_close(&g_v);
}

/****************************************************************************
 * Name: test_text_lengths
 *
 * Description:
 *   An inside of every length: too short for a time and a type, it is none;
 *   else its text goes to its end, or to its first zero, never past either.
 *
 ****************************************************************************/

static void test_text_lengths(void **state)
{
  struct mc_text_s text;
  uint8_t plain[MC_PACKET_PLAIN + 1];
  int len;
  int end;

  for (len = 0; len <= MC_PACKET_PLAIN; len++)
    {
      memset(plain, 'x', sizeof(plain));
      plain[4] = 0;
      assert_int_equal(mc_text_node_read(plain, len, &text),
                       len < 5 ? -EBADMSG : OK);
      assert_int_equal(mc_text_channel_read(plain, len, &text),
                       len < 5 ? -EBADMSG : OK);
      if (len < 5)
        {
          continue;
        }

      assert_int_equal(text.time, 0x78787878);
      assert_int_equal(text.len, len - 5);

      for (end = 5; end < len; end += 7)
        {
          memset(plain + 5, 'x', sizeof(plain) - 5);
          memset(plain + end, 0, len - end);
          assert_int_equal(mc_text_node_read(plain, len, &text), OK);
          assert_int_equal(text.len, end - 5);
          assert_int_equal(text.attempt, 0);
          assert_int_equal(mc_text_channel_read(plain, len, &text), OK);
          assert_int_equal(text.len, end - 5);
        }
    }

  /* More than a packet holds */

  assert_int_equal(mc_text_node_read(plain, sizeof(plain), &text),
                   -EBADMSG);
  assert_int_equal(mc_text_channel_read(plain, sizeof(plain), &text),
                   -EBADMSG);
}

/****************************************************************************
 * Name: test_text_attempts
 *
 * Description:
 *   A try's number: its two low bits, or, from 4 on, the byte after the
 *   text's zero; and what the text may hold beside it.
 *
 ****************************************************************************/

static void test_text_attempts(void **state)
{
  struct mc_text_s text;
  uint8_t plain[MCV_BYTES];
  char long_text[MC_TEXT_MAX + 2];
  int attempt;
  int len;

  for (attempt = 0; attempt < 256; attempt++)
    {
      memset(plain, 0, sizeof(plain));
      len = mc_text_node_write(7, attempt, "try", plain, sizeof(plain));
      if (attempt == 255)
        {
          assert_int_equal(len, -EINVAL);
          break;
        }

      assert_int_equal(len, attempt < 4 ? 8 : 10);
      assert_int_equal(plain[4], attempt & 3);
      assert_int_equal(mc_text_node_read(plain, 16, &text), OK);
      assert_int_equal(text.attempt, attempt);
      assert_int_equal(text.len, 3);
    }

  /* The text fills its last block: no zero, and no number, after it */

  assert_int_equal(mc_text_node_write(7, 2, "eleven byte", plain,
                                      sizeof(plain)), 16);
  assert_int_equal(mc_text_node_read(plain, 16, &text), OK);
  assert_int_equal(text.attempt, 2);
  assert_int_equal(text.len, 11);

  memset(long_text, 'y', sizeof(long_text));
  long_text[161] = '\0';
  assert_int_equal(mc_text_node_write(7, 0, long_text, plain,
                                      sizeof(plain)), -EINVAL);
  long_text[160] = '\0';
  assert_int_equal(mc_text_node_write(7, 2, long_text, plain,
                                      MC_TEXT_PLAIN), MC_TEXT_PLAIN);
  assert_int_equal(mc_text_node_write(7, 4, long_text, plain,
                                      sizeof(plain)), -EINVAL);
  long_text[158] = '\0';
  assert_int_equal(mc_text_node_write(7, 4, long_text, plain,
                                      MC_TEXT_PLAIN), MC_TEXT_PLAIN);
}

/****************************************************************************
 * Name: test_text_refused
 *
 * Description:
 *   What a node would drop is not written: a control character, a character
 *   cut short, in the name as well as in the text; nor more than 160 bytes,
 *   the name's among them.
 *
 ****************************************************************************/

static void test_text_refused(void **state)
{
  struct mc_text_s text;
  uint8_t plain[MCV_BYTES];
  char long_text[MC_TEXT_MAX + 1];

  assert_int_equal(mc_text_node_write(7, 0, "a\tb\r\nc", plain,
                                      sizeof(plain)), 11);
  assert_int_equal(mc_text_node_write(7, 0, "", plain, sizeof(plain)), 5);
  assert_int_equal(mc_text_node_write(7, 0, "ring\a", plain,
                                      sizeof(plain)), -EINVAL);
  assert_int_equal(mc_text_node_write(7, 0, "a\xc4", plain,
                                      sizeof(plain)), -EINVAL);

  assert_int_equal(mc_text_channel_write(7, "M-7F3A", "ring\a", plain,
                                         sizeof(plain)), -EINVAL);
  assert_int_equal(mc_text_channel_write(7, "M\a", "ring", plain,
                                         sizeof(plain)), -EINVAL);

  /* A name that ends in a colon: the first ": " is one byte later */

  assert_int_equal(mc_text_channel_write(7, "M:", "ring", plain, 13), 13);
  assert_int_equal(mc_text_channel_read(plain, 13, &text), OK);
  assert_int_equal(text.namelen, 2);

  memset(long_text, 'y', sizeof(long_text));
  long_text[160 - 6 - 2] = '\0';
  assert_int_equal(mc_text_channel_write(7, "M-7F3A", long_text, plain,
                                         MC_TEXT_PLAIN), MC_TEXT_PLAIN);
  long_text[160 - 6 - 2] = 'y';
  long_text[161 - 6 - 2] = '\0';
  assert_int_equal(mc_text_channel_write(7, "M-7F3A", long_text, plain,
                                         sizeof(plain)), -EINVAL);
}

/****************************************************************************
 * Name: test_text_senders
 *
 * Description:
 *   A channel's sender: what stands before the first ": ", when that can be
 *   a node's name; else nobody, and all of it is the text.
 *
 ****************************************************************************/

static void test_text_senders(void **state)
{
  struct mc_text_s text;
  uint8_t plain[64];
  int len;
  int i;

  for (i = 0; i < (int)(sizeof(g_senders) / sizeof(g_senders[0])); i++)
    {
      memset(plain, 0, sizeof(plain));
      len = strlen(g_senders[i].text);
      memcpy(plain + 5, g_senders[i].text, len);
      assert_int_equal(mc_text_channel_read(plain, 5 + len, &text), OK);
      assert_int_equal(text.len, len);
      assert_int_equal(text.namelen, g_senders[i].name);
      assert_int_equal(text.bodylen, strlen(g_senders[i].body));
      assert_memory_equal(text.body, g_senders[i].body, text.bodylen);
    }
}

/****************************************************************************
 * Name: test_text_clean
 *
 * Description:
 *   Each run of bytes that are no character, or a control character, is one
 *   U+FFFD, in a text and in a name; what is right stays as it is.
 *
 ****************************************************************************/

static void test_text_clean(void **state)
{
  FAR const uint8_t *in;
  char out[64];
  size_t len;
  int i;

  for (i = 0; i < (int)(sizeof(g_clean) / sizeof(g_clean[0])); i++)
    {
      in  = (FAR const uint8_t *)g_clean[i].in;
      len = mc_text_clean(in, strlen(g_clean[i].in), true, out, sizeof(out));
      assert_string_equal(out, g_clean[i].lines);
      assert_int_equal(len, strlen(out));

      len = mc_text_clean(in, strlen(g_clean[i].in), false, out,
                          sizeof(out));
      assert_string_equal(out, g_clean[i].line != NULL ? g_clean[i].line :
                                                       g_clean[i].lines);
      assert_int_equal(len, strlen(out));
    }

  /* A zero among the bytes given is one more of the broken */

  assert_int_equal(mc_text_clean((FAR const uint8_t *)"a\0\0b", 4, true, out,
                                 sizeof(out)), 5);
  assert_string_equal(out, "a" BROKEN "b");
}

/****************************************************************************
 * Name: test_text_clean_cut
 *
 * Description:
 *   What does not fit is cut at a whole character, whatever the room; and
 *   the longest that a packet can make.
 *
 ****************************************************************************/

static void test_text_clean_cut(void **state)
{
  static const char in[] = "a\xc4\x85\xe2\x82\xac\xff\xf0\x9f\x99\x83z";
  static const char full[] = "a\xc4\x85\xe2\x82\xac" BROKEN
                             "\xf0\x9f\x99\x83z";
  static const uint8_t whole[] =
    {
      0, 1, 1, 3, 3, 3, 6, 6, 6, 9, 9, 9, 9, 13, 14, 14
    };

  uint8_t worst[MC_TEXT_HEARD];
  char out[MC_TEXT_SHOWN + 1];
  size_t size;
  int i;

  for (size = 1; size <= sizeof(whole); size++)
    {
      memset(out, '#', sizeof(out));
      assert_int_equal(mc_text_clean((FAR const uint8_t *)in, strlen(in),
                                     true, out, size), whole[size - 1]);
      assert_memory_equal(out, full, whole[size - 1]);
      assert_int_equal(out[whole[size - 1]], '\0');
      assert_int_equal(out[size], '#');
    }

  /* Every second byte broken: 86 times 3 bytes and 85 */

  for (i = 0; i < (int)sizeof(worst); i++)
    {
      worst[i] = i % 2 == 0 ? 0xff : 'x';
    }

  assert_int_equal(mc_text_clean(worst, sizeof(worst), true, out,
                                 MC_TEXT_SHOWN), 255);
  assert_string_equal(out + 252, BROKEN);

  /* A sender always fits */

  assert_int_equal(mc_text_clean(worst, MC_TEXT_NAME, false, out,
                                 MC_TEXT_SENDER), 16 * 3 + 15);
}

/****************************************************************************
 * Name: test_text_keys
 *
 * Description:
 *   The keys against duplicates, byte for byte: their form may never
 *   change, small letters in every digit of the id.  One for every try of a
 *   text; another for another sender or channel, another second, another
 *   text or, in a channel, name.  A channel's id that is none is not read
 *   past its end.
 *
 ****************************************************************************/

static void test_text_keys(void **state)
{
  static const char *const tries[] =
    {
      "dm-flood-0", "dm-flood-1", "dm-flood-2"
    };

  static const uint8_t letters[32] =
    {
      0xab, 0xcd, 0xef, 0xfa, 0xde, 0xcb, 0xbe, 0xaf
    };

  static const char cut[] = "ch\0past its end";
  struct mc_text_s text;
  uint8_t plain[MCV_BYTES];
  uint8_t sender[32];
  char first[MC_TEXT_KEY];
  char key[MC_TEXT_KEY];
  int blocks;
  int len;
  int i;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  find_bytes("identity-a", "public", sender, 32);
  for (i = 0; i < 3; i++)
    {
      assert_int_equal(mcv_find(&g_v, tries[i]), 1);
      blocks = field_plain(plain, &len);
      assert_int_equal(mc_text_node_read(plain, blocks, &text), OK);
      assert_int_equal(text.attempt, i);
      mc_text_node_key(sender, &text, key);
      assert_string_equal(key,
                          "d:639f1aadc4f4bd69:6b49d5e8:60ab4bf9716fa819");
    }

  strcpy(first, key);
  assert_int_equal(strlen(first), MC_TEXT_KEY - 1);

  text.time++;
  mc_text_node_key(sender, &text, key);
  assert_string_not_equal(key, first);
  text.time--;
  text.len--;
  mc_text_node_key(sender, &text, key);
  assert_string_not_equal(key, first);
  text.len++;
  sender[7]++;
  mc_text_node_key(sender, &text, key);
  assert_string_not_equal(key, first);
  sender[7]--;
  mc_text_node_key(sender, &text, key);
  assert_string_equal(key, first);

  /* No text, a time with zeros before it */

  text.time = 0x12f;
  text.len  = 0;
  mc_text_node_key(sender, &text, key);
  assert_string_equal(key, "d:639f1aadc4f4bd69:0000012f:e3b0c44298fc1c14");
  mc_text_node_key(letters, &text, key);
  assert_string_equal(key, "d:abcdeffadecbbeaf:0000012f:e3b0c44298fc1c14");
  mc_text_channel_key(cut, &text, key);
  assert_string_equal(key, "c:ch:0000012f:e3b0c44298fc1c14");

  assert_int_equal(mcv_find(&g_v, "channel-text"), 1);
  blocks = field_plain(plain, &len);
  mcv_close(&g_v);
  assert_int_equal(mc_text_channel_read(plain, blocks, &text), OK);
  mc_text_channel_key("ch:2f658451317e11f7", &text, first);
  assert_string_equal(first,
                      "c:2f658451317e11f7:6b49d9d0:aa415a8dc17ea77f");
  mc_text_channel_key("ch:2f658451317e11f8", &text, key);
  assert_string_not_equal(key, first);

  plain[5] = 'N';                 /* Another name, the same text */
  mc_text_channel_key("ch:2f658451317e11f7", &text, key);
  assert_string_not_equal(key, first);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
    {
      cmocka_unit_test(test_text_utf8),
      cmocka_unit_test(test_text_nodes),
      cmocka_unit_test(test_text_channels),
      cmocka_unit_test(test_text_heard),
      cmocka_unit_test(test_text_odd),
      cmocka_unit_test(test_text_lengths),
      cmocka_unit_test(test_text_attempts),
      cmocka_unit_test(test_text_refused),
      cmocka_unit_test(test_text_senders),
      cmocka_unit_test(test_text_clean),
      cmocka_unit_test(test_text_clean_cut),
      cmocka_unit_test(test_text_keys),
    };

  return cmocka_run_group_tests(tests, NULL, NULL);
}

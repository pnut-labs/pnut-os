/****************************************************************************
 * pnut-os/tests/unit/test_mc_fuzz.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Broken packets for the MeshCore provider (RFC 0039): 200,000 of them,
 * random or made of the vectors' ones (mc_broken.h), through the frame, the
 * payload and the inside, or through a channel whose key the test has, so
 * that what comes out of the cipher is broken too.  Nothing is read past a
 * packet's end, and what is read is written back to the same bytes.
 *
 * It is built with the compiler's checks of memory and of undefined
 * behaviour (this folder's Makefile), and each packet stands in memory of
 * its own size, so that one byte too far is seen.  They are the same ones
 * in every run.  A failure prints the packet, in hexadecimal.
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

#include <sanitizer/common_interface_defs.h>

#include <cmocka.h>

#include "mc_advert.h"
#include "mc_broken.h"
#include "mc_channel.h"
#include "mc_crypt.h"
#include "mc_packet.h"
#include "mc_text.h"
#include "mc_utf8.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define FUZZ_PACKETS  200000

/* As assert_true(), with the packet it failed at */

#define check(condition) \
  do \
    { \
      if (!(condition)) \
        { \
          fuzz_print(); \
          assert_true(condition); \
        } \
    } \
  while (0)

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* How often each reader took what it was given */

struct taken_s
{
  int frames;
  int receipts;
  int sealed;
  int adverts;
  int nodes;                      /* An advert's data */
  int returned;
  int texts;
  int lines;                      /* A channel's */

  /* Through the channel */

  int opened;
  int refused;                    /* Broken, and not opened */
  int others;                     /* ... and opened all the same */
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct mcb_bytes_s g_now;  /* The one being tried */
static int g_number;
static struct taken_s g_taken;
static struct mc_channel_s g_channel;

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The packet being tried; also what the compiler's checks call before they
 * end the program
 */

static void fuzz_print(void)
{
  int i;

  fprintf(stderr, "seed %#" PRIx64 ", number %d, %d bytes: ", MCB_SEED,
          g_number, g_now.len);
  for (i = 0; i < g_now.len; i++)
    {
      fprintf(stderr, "%02x", g_now.bytes[i]);
    }

  fprintf(stderr, "\n");
}

/* A copy of these bytes, whose end is the end of its memory; for
 * fuzz_free().  A byte goes before it, since even no bytes have to have an
 * end, and malloc(0) gives one byte that may be read.
 */

static FAR uint8_t *fuzz_copy(FAR const uint8_t *bytes, size_t len)
{
  FAR uint8_t *copy = malloc(1 + len);

  assert_non_null(copy);
  memcpy(copy + 1, bytes, len);
  return copy + 1;
}

static void fuzz_free(FAR uint8_t *copy)
{
  free(copy - 1);
}

/* What is shown is valid UTF-8, without control characters but those a text
 * may have
 */

static void check_shown(FAR const char *shown, size_t len, bool lines)
{
  FAR const uint8_t *p = (FAR const uint8_t *)shown;
  size_t i;

  check(strlen(shown) == len);
  check(mc_utf8_prefix(shown, len) == len);
  for (i = 0; i < len; i++)
    {
      check((p[i] >= 0x20 && p[i] != 0x7f) ||
            (lines && (p[i] == '\t' || p[i] == '\n')));
      check(p[i] != 0xc2 || p[i + 1] >= 0xa0);
    }
}

/****************************************************************************
 * Name: check_returned, check_node_text, check_channel_text, check_app,
 *       check_inside
 *
 * Description:
 *   Bytes as they come out of the cipher, or after an advert's signature,
 *   read as each of the things they may be.
 *
 ****************************************************************************/

static void check_returned(FAR const uint8_t *plain, size_t len)
{
  struct mc_packet_returned_s returned;
  uint8_t out[MC_PACKET_PLAIN];
  size_t path;

  if (mc_packet_returned_read(plain, len, &returned) != OK)
    {
      return;
    }

  g_taken.returned++;
  path = mc_packet_path_bytes(returned.pathlen);
  check(returned.path + path + 1 == returned.bytes);
  check(returned.bytes + returned.len == plain + len);
  check(mc_packet_returned_write(&returned, out, sizeof(out)) == (int)len);
  check(memcmp(out, plain, 1 + path) == 0);
  check((out[1 + path] & 0x0f) == (plain[1 + path] & 0x0f));
  check(memcmp(&out[2 + path], &plain[2 + path], len - path - 2) == 0);
}

static void check_node_text(FAR const uint8_t *plain, size_t len)
{
  struct mc_text_s text;
  struct mc_text_s again;
  uint8_t sender[32];
  uint8_t out[MC_TEXT_PLAIN];
  char string[MC_TEXT_HEARD + 1];
  char shown[MC_TEXT_SHOWN];
  char key[MC_TEXT_KEY];
  size_t tail;
  int ret;

  if (mc_text_node_read(plain, len, &text) != OK)
    {
      return;
    }

  g_taken.texts++;
  check(MC_TEXT_HEAD + (size_t)text.len <= len);
  check_shown(shown, mc_text_clean(text.body, text.bodylen, true, shown,
                                   sizeof(shown)), true);
  memset(sender, 0xab, sizeof(sender));
  mc_text_node_key(sender, &text, key);
  check(strlen(key) == MC_TEXT_KEY - 1);

  memcpy(string, text.text, text.len);
  string[text.len] = '\0';
  check(strlen(string) == text.len);
  tail = text.attempt < 4 ? 0 : 2;
  ret  = mc_text_node_write(text.time, text.attempt, string, out,
                            sizeof(out));
  if (text.len + tail > MC_TEXT_MAX)
    {
      check(ret < 0);
      return;
    }

  /* A try's number after the text may have other low bits than the type
   * byte's
   */

  check(ret == (int)(MC_TEXT_HEAD + text.len + tail));
  check(memcmp(out, plain, 4) == 0);
  check(memcmp(&out[5], &plain[5], ret - 5) == 0);
  check(mc_text_node_read(out, ret, &again) == OK);
  check(again.attempt == text.attempt && again.len == text.len);
}

static void check_channel_text(FAR const uint8_t *plain, size_t len)
{
  struct mc_text_s text;
  uint8_t out[MC_TEXT_PLAIN];
  char name[MC_TEXT_NAME + 1];
  char string[MC_TEXT_HEARD + 1];
  char shown[MC_TEXT_SHOWN];
  char key[MC_TEXT_KEY];
  int ret;

  if (mc_text_channel_read(plain, len, &text) != OK)
    {
      return;
    }

  g_taken.lines++;
  check(MC_TEXT_HEAD + (size_t)text.len <= len);
  check(text.namelen <= MC_TEXT_NAME);
  check(text.bodylen + (text.namelen > 0 ? text.namelen + 2 : 0) ==
        text.len);
  check(text.body + text.bodylen == text.text + text.len);
  check_shown(shown, mc_text_clean(text.text, text.namelen, false, shown,
                                   MC_TEXT_SENDER), false);
  check_shown(shown, mc_text_clean(text.body, text.bodylen, true, shown,
                                   sizeof(shown)), true);
  mc_text_channel_key("ch:0123456789abcdef", &text, key);
  check(strlen(key) == MC_TEXT_KEY - 1);

  if (text.namelen == 0)
    {
      return;
    }

  memcpy(name, text.text, text.namelen);
  name[text.namelen] = '\0';
  memcpy(string, text.body, text.bodylen);
  string[text.bodylen] = '\0';
  ret = mc_text_channel_write(text.time, name, string, out, sizeof(out));
  if (text.len > MC_TEXT_MAX || !mc_utf8_text(text.text, text.len))
    {
      check(ret < 0);
      return;
    }

  check(ret == MC_TEXT_HEAD + text.len);
  check(memcmp(out, plain, 4) == 0);
  check(memcmp(&out[5], &plain[5], text.len) == 0);
}

static void check_app(FAR const uint8_t *app, size_t len)
{
  struct mc_advert_s advert;
  uint8_t out[MC_PACKET_APP];
  size_t name;
  int ret;

  if (mc_advert_read(app, len, &advert) != OK)
    {
      return;
    }

  g_taken.nodes++;
  check(advert.name[0] != '\0' && advert.kind <= 4);
  check_shown(advert.name, strlen(advert.name), false);

  /* What was read can be written, but for a node of no kind */

  ret = mc_advert_write(&advert, out, sizeof(out));
  if (advert.kind == 0)
    {
      check(ret == -EINVAL);
      return;
    }

  check(ret > 0);

  /* To the same bytes, unless something of it was put right or left out */

  if ((app[0] & 0x60) != 0 || (app[0] & 0x0f) != advert.kind ||
      ((app[0] & 0x10) != 0) != advert.position)
    {
      return;
    }

  name = advert.position ? 9 : 1;
  if (strnlen((FAR const char *)&app[name], len - name) ==
      strlen(advert.name) &&
      memcmp(&app[name], advert.name, strlen(advert.name)) == 0)
    {
      check(ret == (int)(name + strlen(advert.name)));
      check(memcmp(out, app, ret) == 0);
    }
}

static void check_inside(FAR const uint8_t *bytes, size_t len)
{
  FAR uint8_t *plain = fuzz_copy(bytes, len);

  check_returned(plain, len);
  check_node_text(plain, len);
  check_channel_text(plain, len);
  if (len <= MC_PACKET_APP)
    {
      check_app(plain, len);
    }

  fuzz_free(plain);
}

/****************************************************************************
 * Name: check_payload
 *
 * Description:
 *   A frame's payload: one reader takes it when it is whole, and none when
 *   it is not.
 *
 ****************************************************************************/

static void check_payload(FAR const struct mc_packet_s *packet)
{
  struct mc_packet_sealed_s sealed;
  struct mc_packet_advert_s advert;
  uint8_t out[MC_PACKET_PAYLOAD];
  FAR const uint8_t *receipt;
  int readers = 0;
  int ret;

  if (mc_packet_sealed_read(packet, &sealed) == OK)
    {
      readers++;
      g_taken.sealed++;
      ret = mc_packet_sealed_write(packet->type, &sealed, out, sizeof(out));
      check(ret == packet->len);
      check(memcmp(out, packet->payload, ret) == 0);

      /* As if this had come out of the cipher */

      check_inside(sealed.sealed + MC_PACKET_CHECK,
                   sealed.len - MC_PACKET_CHECK);
    }

  if (mc_packet_advert_read(packet, &advert) == OK)
    {
      readers++;
      g_taken.adverts++;
      ret = mc_packet_advert_write(&advert, out, sizeof(out));
      check(ret == 100 + advert.len && ret <= packet->len);
      check(memcmp(out, packet->payload, ret) == 0);
      check_app(advert.app, advert.len);
    }

  receipt = mc_packet_receipt(packet);
  if (receipt != NULL)
    {
      readers++;
      g_taken.receipts++;
      check(receipt + MC_PACKET_RECEIPT <= packet->payload + packet->len);
    }

  check(readers == mc_packet_whole(packet));
}

/* A packet as Radio gives it */

static void check_packet(void)
{
  struct mc_packet_s packet;
  uint8_t out[MC_PACKET_MAX];
  uint8_t id[MC_PACKET_ID];
  FAR uint8_t *raw = fuzz_copy(g_now.bytes, g_now.len);

  if (mc_packet_read(raw, g_now.len, &packet) == OK)
    {
      g_taken.frames++;
      check(packet.payload + packet.len == raw + g_now.len);
      check(mc_packet_write(&packet, out, sizeof(out)) == g_now.len);
      check(memcmp(out, raw, g_now.len) == 0);
      mc_packet_id(&packet, id);
      check(!mc_packet_on_its_way(&packet) || !mc_packet_flooded(&packet));
      check_payload(&packet);
    }

  fuzz_free(raw);
}

/****************************************************************************
 * Name: check_channel
 *
 * Description:
 *   An inside sealed into a channel's packet, as whoever has its key can
 *   send it, and read again as the provider does: what comes out of the
 *   cipher is what went in, and zeros.  Then the packet broken: it opens,
 *   but for one in 65,536, only where that left what is sealed as it was.
 *
 ****************************************************************************/

static void check_channel(void)
{
  struct mc_packet_sealed_s sealed;
  struct mc_packet_s packet;
  uint8_t bytes[MC_CRYPT_SEALED_MAX];
  uint8_t payload[MC_PACKET_PAYLOAD];
  uint8_t plain[MC_CRYPT_PLAIN_MAX];
  uint8_t out[MC_PACKET_MAX];
  FAR uint8_t *raw;
  size_t len = g_now.len;
  int ret;

  if (len == 0 || len > MC_CRYPT_PLAIN_MAX)
    {
      check(mc_crypt_seal(g_channel.secret, g_now.bytes, len, bytes,
                          sizeof(bytes)) < 0);
      return;
    }

  ret = mc_crypt_seal(g_channel.secret, g_now.bytes, len, bytes,
                      sizeof(bytes));
  check(ret > 0);
  sealed.to     = g_channel.hash;
  sealed.from   = 0;
  sealed.len    = ret;
  sealed.sealed = bytes;
  memset(&packet, 0, sizeof(packet));
  packet.way     = MC_PACKET_FLOOD;
  packet.type    = MC_PACKET_CHANNEL;
  packet.payload = payload;
  ret = mc_packet_sealed_write(MC_PACKET_CHANNEL, &sealed, payload,
                               sizeof(payload));
  check(ret > 0);
  packet.len = ret;
  ret = mc_packet_write(&packet, out, sizeof(out));
  check(ret > 0);

  raw = fuzz_copy(out, ret);
  check(mc_packet_read(raw, ret, &packet) == OK && mc_packet_whole(&packet));
  check(mc_packet_sealed_read(&packet, &sealed) == OK);
  check(sealed.to == g_channel.hash);
  ret = mc_crypt_open(g_channel.secret, sealed.sealed, sealed.len, plain,
                      sizeof(plain));
  check(ret == (int)((len + 15) / 16 * 16));
  check(memcmp(plain, g_now.bytes, len) == 0);
  while (len < (size_t)ret)
    {
      check(plain[len++] == 0);
    }

  g_taken.opened++;
  check_inside(plain, ret);
  g_now.len = (uint8_t)mc_packet_write(&packet, g_now.bytes,
                                       sizeof(g_now.bytes));
  memcpy(bytes, sealed.sealed, sealed.len);
  len = sealed.len;
  fuzz_free(raw);

  mcb_break(&g_now);
  raw = fuzz_copy(g_now.bytes, g_now.len);
  if (mc_packet_read(raw, g_now.len, &packet) == OK &&
      packet.type == MC_PACKET_CHANNEL &&
      mc_packet_sealed_read(&packet, &sealed) == OK)
    {
      ret = mc_crypt_open(g_channel.secret, sealed.sealed, sealed.len, plain,
                          sizeof(plain));
      if (ret > 0)
        {
          check_inside(plain, ret);
          g_taken.others += sealed.len != len ||
                            memcmp(sealed.sealed, bytes, len) != 0;
        }
      else
        {
          check(ret == -EBADMSG);
          g_taken.refused++;
        }
    }

  fuzz_free(raw);
}

/****************************************************************************
 * Name: test_fuzz_packets
 *
 * Description:
 *   One in five is a broken inside, read as if it had just been decrypted;
 *   one in five such an inside through a channel; the rest are packets.
 *
 ****************************************************************************/

static void test_fuzz_packets(void **state)
{
  uint8_t key[MC_CHANNEL_KEY];

  mcb_broken_open();
  memset(key, 0x5a, sizeof(key));
  assert_int_equal(mc_channel_kept(&g_channel, "made up", key, sizeof(key)),
                   0);
  __sanitizer_set_death_callback(fuzz_print);
  for (g_number = 0; g_number < FUZZ_PACKETS; g_number++)
    {
      switch (g_number % 5)
        {
          case 0:
            mcb_broken_inside(&g_now);
            check_inside(g_now.bytes, g_now.len);
            break;

          case 1:
            mcb_broken_inside(&g_now);
            check_channel();
            break;

          default:
            mcb_broken_packet(&g_now);
            check_packet();
            break;
        }
    }

  /* Enough of them came through each reader to have tried it */

  assert_true(g_taken.frames > 50000);
  assert_true(g_taken.receipts > 1000);
  assert_true(g_taken.sealed > 5000);
  assert_true(g_taken.adverts > 5000);
  assert_true(g_taken.nodes > 5000);
  assert_true(g_taken.returned > 1000);
  assert_true(g_taken.texts > 1000);
  assert_true(g_taken.lines > 1000);
  assert_true(g_taken.opened > 30000);
  assert_true(g_taken.refused > 1000);

  /* A check of two bytes lets one in 65,536 through */

  assert_in_range(g_taken.others, 0, 10);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
    {
      cmocka_unit_test(test_fuzz_packets),
    };

  return cmocka_run_group_tests(tests, NULL, NULL);
}

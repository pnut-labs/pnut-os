/****************************************************************************
 * pnut-os/tests/unit/test_mc_channel.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* MeshCore's channels (mc_channel.h): their ids and the bytes their packets
 * begin with, against MeshCore's test vectors; #names, keys and links, right
 * and wrong ones; what no call may leave on its stack.  And its presets
 * (mc_presets.h): what each one is on the air, and that the band's rules
 * allow it.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <cmocka.h>

#include <pnut/crypto.h>
#include <pnut/node.h>

#include "mc_channel.h"
#include "mc_crypt.h"
#include "mc_presets.h"
#include "mc_vectors.h"
#include "pnut/meshcore.settings.h"
#include "rules.h"

/* What writes links to nodes, which this test is not linked with */

#include "../../src/lib/node.c"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define COUNT(a)  (sizeof(a) / sizeof((a)[0]))

/* A made-up channel key, and a link's beginning */

#define KEY       "00112233445566778899aabbccddeeff"
#define KEY2      "0f1e2d3c4b5a69788796a5b4c3d2e1f0"
#define LINK      "meshcore://channel/add?"

/* A thread's stack, with room for the C library's own part of it; and how
 * much of it lies between a call looked at and the thread's end, which
 * writes there again
 */

#define STACK     (256 * 1024)
#define STACK_GAP (32 * 1024)

/* The three kinds, shorter */

#define PUBLIC    PNUT_MESH_CHANNEL_KIND_PUBLIC
#define NAMED     PNUT_MESH_CHANNEL_KIND_NAMED
#define PRIVATE   PNUT_MESH_CHANNEL_KIND_PRIVATE

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* A vector that is a channel, and one that is a text in it */

struct vector_s
{
  FAR const char *key;
  FAR const char *text;
};

/* A preset as MeshCore has it, and its preamble */

struct preset_s
{
  FAR const char *name;
  uint32_t khz;
  uint32_t bandwidth_hz;
  uint8_t sf;
  uint8_t hash_size;
  uint8_t preamble;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct mcv_s g_v;

/* The stack of a call looked at afterwards; what the call is given, and
 * what it gave
 */

static uint8_t g_stack[STACK] __attribute__((aligned(4096)));
static CODE void (*g_call)(void);
static FAR const char *g_name;
static FAR const char *g_typed;
static FAR const char *g_link;
static struct mc_channel_s g_channel;
static int g_ret;

static const struct vector_s g_vectors[] =
{
  { "channel-key-1", "channel-text" },
  { "channel-key-2", "channel-text-same-hash" },
  { "channel-key-tag", "channel-text-tag" }
};

static const struct preset_s g_presets[] =
{
  { "eu-narrow",   869618, 62500,  8,  1, 32 },
  { "eu-old",      869525, 250000, 11, 1, 16 },
  { "czechia",     869432, 62500,  7,  2, 32 },
  { "hungary",     869618, 62500,  7,  2, 32 },
  { "netherlands", 869618, 62500,  7,  1, 32 },
  { "limburg",     869618, 62500,  8,  2, 32 },
  { "portugal",    869618, 62500,  7,  2, 32 },
  { "slovakia",    869618, 62500,  7,  2, 32 },
  { "switzerland", 869618, 62500,  8,  1, 32 }
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The channel of the vector of that name, which has a key: by its key, or
 * by its #name
 */

static void vector_channel(FAR const char *vector,
                           FAR struct mc_channel_s *channel)
{
  uint8_t key[MC_CHANNEL_KEY];
  uint8_t hash;
  char tag[33];
  int len;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  assert_int_equal(mcv_find(&g_v, vector), 1);
  assert_int_equal(mcv_bytes(&g_v, "key", key, sizeof(key)), sizeof(key));
  assert_int_equal(mcv_bytes(&g_v, "channel-hash", &hash, 1), 1);
  len = mcv_bytes(&g_v, "tag", (FAR uint8_t *)tag, sizeof(tag) - 1);
  assert_true(len >= 0);
  tag[len] = '\0';
  mcv_close(&g_v);

  memset(channel, 0xee, sizeof(*channel));
  if (len > 0)
    {
      assert_int_equal(mc_channel_given(channel, tag, "", ""), 0);
      assert_int_equal(channel->told.kind, NAMED);
    }
  else
    {
      assert_int_equal(mc_channel_kept(channel, "Rain", key, sizeof(key)),
                       0);
      assert_int_equal(channel->told.kind, PRIVATE);
    }

  assert_string_equal(channel->told.name, len > 0 ? tag : "Rain");
  assert_memory_equal(channel->secret, key, sizeof(key));
  assert_int_equal(channel->hash, hash);
}

/* A channel's key, in hexadecimal digits */

static void key_text(FAR const struct mc_channel_s *channel, FAR char *text)
{
  int i;

  for (i = 0; i < MC_CHANNEL_KEY; i++)
    {
      sprintf(text + 2 * i, "%02X", channel->secret[i]);
    }
}

/* What is given is no channel, and nothing of it is left */

static void refused(FAR const char *name, FAR const char *typed,
                    FAR const char *link)
{
  static const struct mc_channel_s zeros;
  struct mc_channel_s channel;

  memset(&channel, 0xee, sizeof(channel));
  if (mc_channel_given(&channel, name, typed, link) != -EINVAL)
    {
      fail_msg("taken: name '%s' key '%s' link '%s'", name, typed, link);
    }

  assert_memory_equal(&channel, &zeros, sizeof(channel));
}

/* A link is a channel of that name and KEY */

static void linked(FAR const char *link, FAR const char *name)
{
  struct mc_channel_s channel;
  struct mc_channel_s want;

  memset(&channel, 0xee, sizeof(channel));
  if (mc_channel_given(&channel, "", "", link) != 0)
    {
      fail_msg("refused: '%s'", link);
    }

  assert_string_equal(channel.told.name, name);
  assert_int_equal(channel.told.kind, PRIVATE);
  assert_int_equal(mc_channel_given(&want, "Other", KEY, ""), 0);
  assert_string_equal(channel.told.id, want.told.id);
  assert_memory_equal(channel.secret, want.secret, MC_CHANNEL_SECRET);
}

/* What a link's part stands for, with a NUL: its length */

static int bytes_of(FAR const char *part, FAR char *out)
{
  unsigned int byte;
  int len = 0;

  while (*part != '\0')
    {
      if (*part != '%')
        {
          out[len++] = *part++;
          continue;
        }

      assert_int_equal(sscanf(part, "%%%2x", &byte), 1);
      out[len++] = (char)byte;
      part += 3;
    }

  out[len] = '\0';
  return len;
}

/* A call, deep in its thread's stack */

static FAR void *deep(FAR void *arg)
{
  volatile uint8_t gap[STACK_GAP];

  gap[0] = 0;
  g_call();
  gap[STACK_GAP - 1] = gap[0];
  return NULL;
}

/* Whether len bytes stand on the stack a call ran on, once it is over */

static bool left(CODE void (*call)(void), FAR const void *bytes, size_t len)
{
  pthread_attr_t attr;
  pthread_t thread;

  g_call = call;
  memset(g_stack, 0, sizeof(g_stack));
  assert_int_equal(pthread_attr_init(&attr), 0);
  assert_int_equal(pthread_attr_setstack(&attr, g_stack, sizeof(g_stack)),
                   0);
  assert_int_equal(pthread_create(&thread, &attr, deep, NULL), 0);
  assert_int_equal(pthread_join(thread, NULL), 0);
  pthread_attr_destroy(&attr);
  return memmem(g_stack, sizeof(g_stack), bytes, len) != NULL;
}

/* The calls: one that does leave it, and the one looked at */

static void call_leave(void)
{
  volatile char text[sizeof(KEY)];
  size_t i;

  for (i = 0; i < sizeof(KEY); i++)
    {
      text[i] = KEY[i];
    }

  g_ret = text[0];
}

static void call_given(void)
{
  g_ret = mc_channel_given(&g_channel, g_name, g_typed, g_link);
}

/****************************************************************************
 * Name: test_channel_vectors
 *
 * Description:
 *   The vectors' channels: the byte their packets begin with, which two of
 *   them share; their ids, which differ; and their secrets, which open the
 *   vectors' texts.
 *
 ****************************************************************************/

static void test_channel_vectors(void **state)
{
  struct mc_channel_s channels[COUNT(g_vectors)];
  uint8_t packet[MCV_BYTES];
  uint8_t plain[MCV_BYTES];
  uint8_t opened[MCV_BYTES];
  uint8_t hash[PNUT_SHA256_BYTES];
  char id[32];
  int len;
  int n;
  int i;
  int k;

  for (i = 0; i < (int)COUNT(g_vectors); i++)
    {
      vector_channel(g_vectors[i].key, &channels[i]);
      pnut_sha256(channels[i].secret, MC_CHANNEL_KEY, hash);
      n = sprintf(id, "ch:");
      for (k = 0; k < 8; k++)
        {
          n += sprintf(id + n, "%02x", hash[k]);
        }

      assert_int_equal(n, 19);
      assert_string_equal(channels[i].told.id, id);
      for (k = MC_CHANNEL_KEY; k < MC_CHANNEL_SECRET; k++)
        {
          assert_int_equal(channels[i].secret[k], 0);
        }

      /* Behind the header, a path of none and the channel's byte */

      assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
      assert_int_equal(mcv_find(&g_v, g_vectors[i].text), 1);
      len = mcv_bytes(&g_v, "packet", packet, sizeof(packet));
      n = mcv_bytes(&g_v, "plain", plain, sizeof(plain));
      mcv_close(&g_v);
      assert_true(n > 0);
      assert_int_equal(packet[2], channels[i].hash);
      assert_int_equal(MC_CHANNEL_SECRET, MC_CRYPT_SECRET);
      assert_true(mc_crypt_open(channels[i].secret, packet + 3, len - 3,
                                opened, sizeof(opened)) >= n);
      assert_memory_equal(opened, plain, n);
    }

  assert_int_equal(channels[0].hash, channels[1].hash);
  assert_string_not_equal(channels[0].told.id, channels[1].told.id);
}

/****************************************************************************
 * Name: test_channel_public
 *
 * Description:
 *   The public channel, pinned by its id, which gives nothing of its key.
 *   Its key typed, or in a link, is the same channel under its own name;
 *   a key that differs in any one byte is another's.
 *
 ****************************************************************************/

static void test_channel_public(void **state)
{
  struct mc_channel_s given;
  struct mc_channel_s own;
  char key[2 * MC_CHANNEL_KEY + 1];
  char link[128];
  int i;

  memset(&own, 0xee, sizeof(own));
  mc_channel_public(&own);
  assert_string_equal(own.told.id, "ch:1155f1870f917786");
  assert_string_equal(own.told.name, "Public");
  assert_int_equal(own.told.kind, PUBLIC);
  assert_int_equal(own.hash, 0x11);
  for (i = MC_CHANNEL_KEY; i < MC_CHANNEL_SECRET; i++)
    {
      assert_int_equal(own.secret[i], 0);
    }

  key_text(&own, key);
  assert_int_equal(mc_channel_given(&given, "Everybody", key, ""), 0);
  assert_string_equal(given.told.id, own.told.id);
  assert_string_equal(given.told.name, "Public");
  assert_int_equal(given.told.kind, PUBLIC);

  sprintf(link, LINK "name=Everybody&secret=%s", key);
  assert_int_equal(mc_channel_given(&given, "", "", link), 0);
  assert_string_equal(given.told.id, own.told.id);
  assert_string_equal(given.told.name, "Public");
  assert_int_equal(given.told.kind, PUBLIC);

  for (i = 0; i < MC_CHANNEL_KEY; i++)
    {
      own.secret[i] ^= 1;
      assert_int_equal(mc_channel_kept(&given, "Everybody", own.secret,
                                       MC_CHANNEL_KEY), 0);
      assert_int_equal(given.told.kind, PRIVATE);
      assert_string_equal(given.told.name, "Everybody");
      own.secret[i] ^= 1;
    }
}

/****************************************************************************
 * Name: test_channel_names
 *
 * Description:
 *   #names: to the byte, but for spaces around them; the longest, and one
 *   byte more; in other letters than ASCII's; and what is none, something
 *   that nobody sees after the # among it.
 *
 ****************************************************************************/

static void test_channel_names(void **state)
{
  /* "#", then in turn: a byte alone, cut short, too long a form of two and
   * of three, a surrogate, too high, never a first byte, and controls of
   * one byte and of two
   */

  static FAR const char * const wrong[] =
    {
      "#a\x80", "#a\xc5", "#a\xe2\x82", "#a\xf0\x9f\x98", "#\xc0\xaf",
      "#\xe0\x80\xaf", "#\xf0\x80\x80\xaf", "#\xed\xa0\x80",
      "#\xf4\x90\x80\x80", "#\xf5\x80\x80\x80", "#\xff", "#\xc5(",
      "#a\x01" "b", "#a\tb", "#a\nb", "#a\x7f", "#a\xc2\x85"
    };

  static FAR const char * const right[] =
    {
      "#1", "#rain at noon", "# rain", "##", "#\xc5\xbc\xc3\xb3\xc5\x82w",
      "#\xef\xb8\x8f\xe2\x83\xa3",         /* The # in a keycap */
      "#\xe0\xa0\x80", "#\xed\x9f\xbf\xee\x80\x80",
      "#\xf0\x90\x80\x80", "#\xf0\x9f\x98\x80\xf4\x8f\xbf\xbf"
    };

  struct mc_channel_s channel;
  struct mc_channel_s other;
  uint8_t hash[PNUT_SHA256_BYTES];
  char name[34];
  int i;

  assert_int_equal(mc_channel_given(&channel, "#rain", "", ""), 0);
  pnut_sha256("#rain", 5, hash);
  assert_memory_equal(channel.secret, hash, MC_CHANNEL_KEY);
  assert_int_equal(channel.told.kind, NAMED);

  assert_int_equal(mc_channel_given(&other, "#Rain", "", ""), 0);
  assert_string_not_equal(channel.told.id, other.told.id);
  assert_int_equal(mc_channel_given(&other, "  #rain\n", "", ""), 0);
  assert_string_equal(other.told.name, "#rain");
  assert_string_equal(channel.told.id, other.told.id);

  for (i = 0; i < (int)COUNT(right); i++)
    {
      assert_int_equal(mc_channel_given(&channel, right[i], "", ""), 0);
      assert_string_equal(channel.told.name, right[i]);
      pnut_sha256(right[i], strlen(right[i]), hash);
      assert_memory_equal(channel.secret, hash, MC_CHANNEL_KEY);
      assert_int_equal(channel.told.kind, NAMED);
    }

  for (i = 0; i < (int)COUNT(wrong); i++)
    {
      refused(wrong[i], "", "");
      refused(wrong[i] + 1, KEY, "");
    }

  memset(name, 'n', sizeof(name));
  name[0]  = '#';
  name[32] = '\0';
  assert_int_equal(mc_channel_given(&channel, name, "", ""), 0);
  assert_string_equal(channel.told.name, name);
  name[32] = 'n';
  name[33] = '\0';
  refused(name, "", "");

  /* Neither a #name nor anything else */

  refused("", "", "");
  refused("#", "", "");
  refused(" # ", "", "");
  refused("#\xc2\xa0", "", "");
  refused("#\xe2\xa0\x80 \xe3\x80\x80", "", "");
  refused("rain", "", "");
  refused("a#rain", "", "");
}

/****************************************************************************
 * Name: test_channel_names_hidden
 *
 * Description:
 *   A name that nobody can read is none, however the channel is joined:
 *   one with a character that is not seen or that turns the writing, and
 *   one of spaces alone, or with one at an end that is not ASCII's
 *   (pnut/name.h).  Names of any script and emoji are names.  A channel
 *   joined before keeps the name it has.
 *
 ****************************************************************************/

static void test_channel_names_hidden(void **state)
{
  /* U+200B, U+200E, U+202E, U+2060, U+2066, U+FEFF, U+061C, U+00AD and
   * U+3164, each as in a link; U+200C and U+200D, which are right in some
   * words, but not in "Rain"
   */

  static FAR const char * const hidden[] =
    {
      "%E2%80%8B", "%E2%80%8E", "%E2%80%AE", "%E2%81%A0", "%E2%81%A6",
      "%EF%BB%BF", "%D8%9C", "%C2%AD", "%E3%85%A4", "%E2%80%8C",
      "%E2%80%8D"
    };

  /* Arabic, Hebrew with a number, and a family: three emoji, two joiners
   * and a heart's variation selector.  In Persian, "I go" and "library",
   * with the non-joiner that they are spelled with; Sri Lanka in Sinhala,
   * with a joiner.
   */

  static FAR const char * const right[] =
    {
      "%D9%85%D8%B7%D8%B1", "%D7%92%D7%A9%D7%9D 24",
      "%F0%9F%91%A9%E2%80%8D%E2%9D%A4%EF%B8%8F%E2%80%8D%F0%9F%91%A9 us",
      "%D9%85%DB%8C%E2%80%8C%D8%B1%D9%88%D9%85",
      "%DA%A9%D8%AA%D8%A7%D8%A8%E2%80%8C%D8%AE%D8%A7%D9%86%D9%87",
      "%E0%B7%81%E0%B7%8A%E2%80%8D%E0%B6%BB%E0%B7%93"
    };

  static FAR const char * const nothing[] =
    {
      "%C2%A0", "%E3%80%80 %E2%80%87", "%E2%A0%80"
    };

  struct mc_channel_s channel;
  uint8_t key[MC_CHANNEL_KEY];
  char link[256];
  char name[64];
  int len;
  int i;

  assert_int_equal(mcv_hex(KEY, key, sizeof(key)), sizeof(key));
  for (i = 0; i < (int)COUNT(hidden); i++)
    {
      sprintf(link, LINK "name=Ra%sin&secret=" KEY, hidden[i]);
      refused("", "", link);
      sprintf(link, LINK "name=%s&secret=" KEY, hidden[i]);
      refused("", "", link);

      len = sprintf(name, "#ra");
      len += bytes_of(hidden[i], &name[len]);
      refused(name, "", "");
      refused(name, KEY, "");
      strcpy(&name[len], "in");
      refused(name, "", "");
      refused(&name[1], KEY, "");

      assert_int_equal(mc_channel_kept(&channel, name, key, sizeof(key)),
                       0);
      assert_string_equal(channel.told.name, name);
    }

  for (i = 0; i < (int)COUNT(nothing); i++)
    {
      sprintf(link, LINK "name=%s&secret=" KEY, nothing[i]);
      refused("", "", link);
      sprintf(link, LINK "name=Rain%s&secret=" KEY, nothing[i]);
      refused("", "", link);
      sprintf(link, LINK "name=%sRain&secret=" KEY, nothing[i]);
      refused("", "", link);

      len = bytes_of(nothing[i], name);
      refused(name, KEY, "");
      strcpy(&name[len], "Rain");
      refused(name, KEY, "");
      len = sprintf(name, "#rain");
      bytes_of(nothing[i], &name[len]);
      refused(name, "", "");
      refused(name, KEY, "");

      /* Seen between letters, and after the # */

      name[0] = '#';
      len = 1 + bytes_of(nothing[i], &name[1]);
      strcpy(&name[len], "rain");
      assert_int_equal(mc_channel_given(&channel, name, "", ""), 0);
      assert_string_equal(channel.told.name, name);
    }

  for (i = 0; i < (int)COUNT(right); i++)
    {
      name[0] = '#';
      bytes_of(right[i], &name[1]);
      sprintf(link, LINK "name=%s&secret=" KEY, right[i]);
      linked(link, &name[1]);
      assert_int_equal(mc_channel_given(&channel, &name[1], KEY, ""), 0);
      assert_string_equal(channel.told.name, &name[1]);
      assert_int_equal(mc_channel_given(&channel, name, "", ""), 0);
      assert_string_equal(channel.told.name, name);
      assert_int_equal(channel.told.kind, NAMED);
    }
}

/****************************************************************************
 * Name: test_channel_keys
 *
 * Description:
 *   Keys as they are typed, with a name: spaces, new lines, capitals; of
 *   another length, or with something else in them, they are none.
 *
 ****************************************************************************/

static void test_channel_keys(void **state)
{
  static FAR const char * const right[] =
    {
      KEY, "00112233445566778899AABBCCDDEEFF",
      "0011 2233 4455 6677 8899 aabb ccdd eeff",
      " 00 11 22 33 44 55 66 77\n88 99 AA bb cc dd ee ff\t\r\n",
      "0 0 1 1 2 2 3 3 4 4 5 5 6 6 7 7 8 8 9 9 a a b b c c d d e e f f"
    };

  static FAR const char * const wrong[] =
    {
      " ", "0", "00112233445566778899aabbccddeef", KEY "0", KEY KEY,
      KEY " " KEY2, "0x112233445566778899aabbccddeeff",
      "00112233445566778899aabbccddeefg", "00-11-22-33-44-55-66-77-88-99-aa",
      "ABEiM0RVZneImaq7zN3u/w==", KEY "."
    };

  struct mc_channel_s channel;
  struct mc_channel_s again;
  uint8_t key[MC_CHANNEL_KEY];
  uint8_t long_key[2 * MC_CHANNEL_KEY];
  char text[2 * MC_CHANNEL_KEY + 1];
  int i;

  assert_int_equal(mcv_hex(KEY, key, sizeof(key)), sizeof(key));
  for (i = 0; i < (int)COUNT(right); i++)
    {
      memset(&channel, 0xee, sizeof(channel));
      assert_int_equal(mc_channel_given(&channel, " Rain radar ", right[i],
                                        ""), 0);
      assert_string_equal(channel.told.name, "Rain radar");
      assert_int_equal(channel.told.kind, PRIVATE);
      assert_memory_equal(channel.secret, key, sizeof(key));
    }

  for (i = 0; i < (int)COUNT(wrong); i++)
    {
      refused("Rain", wrong[i], "");
      refused("#rain", wrong[i], "");
    }

  refused("", KEY, "");
  refused("  ", KEY, "");

  /* A key beside a #name: the name's own, one byte off it, and another */

  vector_channel("channel-key-tag", &again);
  key_text(&again, text);
  assert_int_equal(mc_channel_given(&channel, "#pnut-example", text, ""), 0);
  assert_int_equal(channel.told.kind, NAMED);
  for (i = 0; i < MC_CHANNEL_KEY; i++)
    {
      again.secret[i] ^= 1;
      assert_int_equal(mc_channel_kept(&channel, "#pnut-example",
                                       again.secret, MC_CHANNEL_KEY), 0);
      assert_int_equal(channel.told.kind, PRIVATE);
      again.secret[i] ^= 1;
    }

  assert_int_equal(mc_channel_given(&channel, "#pnut-example", KEY, ""), 0);
  assert_int_equal(channel.told.kind, PRIVATE);
  assert_string_equal(channel.told.name, "#pnut-example");
  assert_memory_equal(channel.secret, key, sizeof(key));

  /* As the layer kept it: of 16 bytes, the name lost or not */

  assert_int_equal(mc_channel_kept(&channel, "", key, sizeof(key)), 0);
  assert_string_equal(channel.told.name, "");
  assert_int_equal(channel.told.kind, PRIVATE);
  assert_int_equal(mc_channel_kept(&channel, "Rain", key, 0), -EINVAL);
  assert_int_equal(mc_channel_kept(&channel, "Rain", key, 15), -EINVAL);
  memset(long_key, 7, sizeof(long_key));
  assert_int_equal(mc_channel_kept(&channel, "Rain", long_key,
                                   sizeof(long_key)), -EINVAL);

  /* A channel made again from its own name and key is the same one */

  assert_int_equal(mc_channel_kept(&channel, "Rain", key, sizeof(key)), 0);
  assert_int_equal(mc_channel_kept(&again, "Rain", key, sizeof(key)), 0);
  assert_int_equal(mc_channel_kept(&again, again.told.name, again.secret,
                                   MC_CHANNEL_KEY), 0);
  assert_memory_equal(&again, &channel, sizeof(channel));
  assert_int_equal(mc_channel_given(&channel, "#rain", "", ""), 0);
  assert_int_equal(mc_channel_given(&again, "#rain", "", ""), 0);
  assert_int_equal(mc_channel_given(&again, again.told.name, "", ""), 0);
  assert_memory_equal(&again, &channel, sizeof(channel));
}

/****************************************************************************
 * Name: test_channel_links
 *
 * Description:
 *   Links as MeshCore's app shares them: their parts in any order, escaped,
 *   and with parts not known; broken over lines; a #name in one.
 *
 ****************************************************************************/

static void test_channel_links(void **state)
{
  struct mc_channel_s channel;
  struct mc_channel_s tag;
  char link[256];
  char key[2 * MC_CHANNEL_KEY + 1];

  linked(LINK "name=Rain&secret=" KEY, "Rain");
  linked(LINK "secret=" KEY "&name=Rain", "Rain");
  linked(" \n MeshCore://Channel/Add?Name=Rain&SECRET=" KEY "\r\n", "Rain");
  linked("meshcore://chan\nnel/add?na\r\nme=Ra\nin&secret=0011\n"
         "2233445566778899AABBCCDDEEFF", "Rain");
  linked(LINK "name=Rain radar&secret=" KEY, "Rain radar");
  linked(LINK "name=Rain+radar&secret=" KEY, "Rain radar");
  linked(LINK "name=+Rain%20radar%20&secret=" KEY, "Rain radar");
  linked(LINK "name=1%2B1%3d2%26%25%3F&secret=" KEY, "1+1=2&%?");
  linked(LINK "name=%C5%BB%c3%B3\xc5\x82w&secret=" KEY,
         "\xc5\xbb\xc3\xb3\xc5\x82w");
  linked(LINK "name=a=b&secret=0011+2233%204455 66778899aabbccddeeff",
         "a=b");

  /* Parts that are not known, whatever is in them */

  linked(LINK "name=Rain&secret=" KEY "&region_scope=%23north", "Rain");
  linked(LINK "x&name=Rain&&=1&secret=" KEY "&names=Sun&secrets=0&", "Rain");
  linked(LINK "name=Rain&secret=" KEY "&later=%zz%", "Rain");
  linked(LINK "name=Rain&secret=" KEY "&region_sc", "Rain");

  /* A #name, escaped or not, with its own key and with another */

  vector_channel("channel-key-tag", &tag);
  key_text(&tag, key);
  sprintf(link, LINK "name=%%23pnut-example&secret=%s", key);
  assert_int_equal(mc_channel_given(&channel, "", "", link), 0);
  assert_memory_equal(&channel, &tag, sizeof(tag));
  sprintf(link, LINK "name=#pnut-example&secret=%s", key);
  assert_int_equal(mc_channel_given(&channel, "", "", link), 0);
  assert_memory_equal(&channel, &tag, sizeof(tag));
  linked(LINK "name=%23pnut-example&secret=" KEY, "#pnut-example");
}

/****************************************************************************
 * Name: test_channel_links_node
 *
 * Description:
 *   A name as it is written into a link to a node (pnut/node.h), in a
 *   channel's link: read as it was, whatever is in it.
 *
 ****************************************************************************/

static void test_channel_links_node(void **state)
{
  static FAR const char * const names[] =
    {
      "Rain", "Rain radar", "1+1=2&%?", "50%25", "#rain & sun", "a/b:c;d,e",
      "&secret=0011&name=Sun", "\xc5\xbb\xc3\xb3\xc5\x82w", "\"'<>\\^`{|}~",
      "\xf0\x9f\x8c\xa7 rain"
    };

  char node[PNUT_NODE_LINK_MAX];
  char link[PNUT_NODE_LINK_MAX + sizeof(KEY)];
  FAR const char *start;
  FAR const char *end;
  int i;

  for (i = 0; i < (int)COUNT(names); i++)
    {
      assert_int_equal(pnut_node_link(PNUT_NODE_MESHCORE, KEY KEY, names[i],
                                      1, node, sizeof(node)), 0);
      start = strstr(node, "name=");
      end   = strchr(start, '&');
      snprintf(link, sizeof(link), LINK "%.*s&secret=" KEY,
               (int)(end - start), start);
      linked(link, names[i]);
    }
}

/****************************************************************************
 * Name: test_channel_links_wrong
 *
 * Description:
 *   A link cut short anywhere; without a name or a key, or with two; with
 *   a name or a key that is none; another thing's link; and more than one
 *   way at once to say which channel.
 *
 ****************************************************************************/

static void test_channel_links_wrong(void **state)
{
  static FAR const char * const wrong[] =
    {
      LINK, LINK "secret=" KEY, LINK "name=&secret=" KEY,
      LINK "name=%20+&secret=" KEY, LINK "name=Rain", LINK "name=%23rain",
      LINK "name=Rain&secret=", LINK "name=Rain&secret=" KEY "0",
      LINK "name=Rain&secret=" KEY KEY, LINK "name=Rain&secret=" KEY "%",

      /* Twice, also when both say the same */

      LINK "name=Rain&secret=" KEY "&name=Sun",
      LINK "name=Rain&name=Rain&secret=" KEY,
      LINK "name=Rain&secret=" KEY "&secret=" KEY2,
      LINK "name=Rain&secret=" KEY "&secret=" KEY,

      /* Escapes that are none, and bytes that no name has */

      LINK "name=Rain%&secret=" KEY, LINK "name=Rain%2&secret=" KEY,
      LINK "name=Rain%2g&secret=" KEY, LINK "name=Rain%00&secret=" KEY,
      LINK "name=%00&secret=" KEY, LINK "name=Ra%0Ain&secret=" KEY,
      LINK "name=Rain%C5&secret=" KEY, LINK "name=Rain%FF&secret=" KEY,
      LINK "name=Rain&secret=" KEY "%00",

      /* A name of 33 bytes */

      LINK "name=nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn&secret=" KEY,

      /* Another's link, and no link */

      "meshcore://contact/add?name=Rain&secret=" KEY,
      "meshcore://channel/adds?name=Rain&secret=" KEY,
      "meshcore://channel/add&name=Rain&secret=" KEY,
      "https://example.org/channel/add?name=Rain&secret=" KEY,
      "name=Rain&secret=" KEY, KEY, "#rain", " "
    };

  static const char whole[] = LINK "name=Rain&secret=" KEY;
  char link[400];
  size_t len;
  int i;

  for (len = 1; len < sizeof(whole) - 1; len++)
    {
      memcpy(link, whole, len);
      link[len] = '\0';
      refused("", "", link);
    }

  for (i = 0; i < (int)COUNT(wrong); i++)
    {
      refused("", "", wrong[i]);
    }

  /* The longest that comes over the interface, and one byte more */

  len = sprintf(link, "%s&later=", whole);
  memset(link + len, 'x', sizeof(link) - len);
  link[256] = '\0';
  linked(link, "Rain");
  link[256] = 'x';
  link[257] = '\0';
  refused("", "", link);

  refused("Rain", "", whole);
  refused("", KEY, whole);
  refused("Rain", KEY, whole);
  refused("#rain", "", whole);
}

/****************************************************************************
 * Name: test_channel_leaves_nothing
 *
 * Description:
 *   What a channel added leaves on the call's stack: neither its key, nor
 *   what it was given to make the key from, taken or refused; a #name gives
 *   its key as much as the digits do.
 *
 ****************************************************************************/

static void test_channel_leaves_nothing(void **state)
{
  /* What is given, and the part of it that nobody may find */

  static FAR const char * const given[][4] =
    {
      { "#rain by the old bridge", "", "", "rain by the old bridge" },
      { "#rain by the old\x80", "", "", "rain by the old" },
      { "Rain", KEY, "", "0112233445566778" },
      { "Rain", KEY "0", "", "0112233445566778" },
      { "", "", LINK "name=Rain&secret=" KEY, "0112233445566778" },
      { "", "", LINK "name=%23rain%20by&secret=" KEY, "rain by" },
      { "", "", LINK "name=Rain&secret=" KEY "0", "0112233445566778" }
    };

  uint8_t hash[PNUT_SHA256_BYTES];
  uint8_t secret[MC_CHANNEL_KEY];
  int i;

  /* What is left is seen */

  assert_true(left(call_leave, KEY, sizeof(KEY)));

  for (i = 0; i < (int)COUNT(given); i++)
    {
      g_name  = given[i][0];
      g_typed = given[i][1];
      g_link  = given[i][2];
      if (left(call_given, given[i][3], strlen(given[i][3])))
        {
          fail_msg("left: '%s'", given[i][3]);
        }

      if (g_ret == 0)
        {
          memcpy(secret, g_channel.secret, sizeof(secret));
          assert_false(left(call_given, secret, sizeof(secret)));
          pnut_sha256(secret, sizeof(secret), hash);
          assert_false(left(call_given, hash + 8, sizeof(hash) - 8));
        }
    }
}

/****************************************************************************
 * Name: test_preset_choices
 *
 * Description:
 *   The setting's choices are the presets, each with MeshCore's own
 *   numbers; a name that is none of them is no preset.
 *
 ****************************************************************************/

static void test_preset_choices(void **state)
{
  FAR const struct pnut_setting_decl_s *setting =
    &g_pnut_meshcore_settings_desc.decls[PNUT_MESHCORE_SETTINGS_PRESET];
  FAR const struct mc_preset_s *preset;
  int i;

  assert_int_equal(setting->nchoices, COUNT(g_presets));
  for (i = 0; i < (int)COUNT(g_presets); i++)
    {
      assert_string_equal(setting->choices[i], g_presets[i].name);
      preset = mc_preset_find(g_presets[i].name);
      assert_non_null(preset);
      assert_string_equal(preset->name, g_presets[i].name);
      assert_int_equal(preset->frequency_hz, g_presets[i].khz * 1000);
      assert_int_equal(preset->bandwidth_hz, g_presets[i].bandwidth_hz);
      assert_int_equal(preset->spreading_factor, g_presets[i].sf);
      assert_int_equal(preset->hash_size, g_presets[i].hash_size);
    }

  assert_non_null(mc_preset_find(setting->text));
  assert_null(mc_preset_find(""));
  assert_null(mc_preset_find("eu"));
  assert_null(mc_preset_find("eu-narrower"));
  assert_null(mc_preset_find("custom"));
}

/****************************************************************************
 * Name: test_preset_radio
 *
 * Description:
 *   Each preset as Radio takes it: with the settings' coding rate and
 *   power, and wholly inside 869.40 to 869.65 MHz, the one sub-band of
 *   Radio's plan with an air time of 10 % an hour.
 *
 ****************************************************************************/

static void test_preset_radio(void **state)
{
  FAR const struct radio_plan_s *plan = radio_plan_find("EU868");
  FAR const struct radio_band_s *band;
  pnut_radio_lora_t lora;
  uint32_t bw_hz;
  uint8_t code;
  int i;
  int n;

  assert_non_null(plan);
  for (i = 0; i < (int)COUNT(g_presets); i++)
    {
      memset(&lora, 1, sizeof(lora));
      mc_preset_lora(mc_preset_find(g_presets[i].name), 5 + i % 4, 14 - i,
                     &lora);
      assert_int_equal(lora.frequency_hz, g_presets[i].khz * 1000);
      assert_int_equal(lora.bandwidth_hz, g_presets[i].bandwidth_hz);
      assert_int_equal(lora.spreading_factor, g_presets[i].sf);
      assert_int_equal(lora.coding_rate, 5 + i % 4);
      assert_int_equal(lora.power_dbm, 14 - i);
      assert_int_equal(lora.sync_word, 0x12);
      assert_int_equal(lora.preamble, g_presets[i].preamble);
      assert_true(lora.crc);
      assert_false(lora.invert_iq);

      assert_true(lora.frequency_hz - lora.bandwidth_hz / 2 >= 869400000);
      assert_true(lora.frequency_hz + lora.bandwidth_hz / 2 <= 869650000);

      assert_true(radio_bandwidth(lora.bandwidth_hz, &bw_hz, &code));
      n = radio_band_of(plan, lora.frequency_hz, bw_hz);
      assert_true(n >= 0);
      band = &plan->bands[n];
      assert_int_equal(band->lo_hz, 869400000);
      assert_int_equal(band->hi_hz, 869650000);
      assert_int_equal(band->duty_permille, 100);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* Built with the address sanitizer, a function keeps its own on the stack
 * here too, where what it leaves can be seen
 */

FAR const char *__asan_default_options(void)
{
  return "detect_stack_use_after_return=0";
}

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_channel_vectors),
    cmocka_unit_test(test_channel_public),
    cmocka_unit_test(test_channel_names),
    cmocka_unit_test(test_channel_names_hidden),
    cmocka_unit_test(test_channel_keys),
    cmocka_unit_test(test_channel_links),
    cmocka_unit_test(test_channel_links_node),
    cmocka_unit_test(test_channel_links_wrong),
    cmocka_unit_test(test_channel_leaves_nothing),
    cmocka_unit_test(test_preset_choices),
    cmocka_unit_test(test_preset_radio),
  };

  return cmocka_run_group_tests_name("mc_channel", tests, NULL, NULL);
}

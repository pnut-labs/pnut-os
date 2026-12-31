/****************************************************************************
 * pnut-os/tests/unit/test_mc_crypt.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* MeshCore's cryptography (mc_crypt.h) against MeshCore's test vectors:
 * the secrets nodes share; what is sealed for a node or a channel, made and
 * opened, and each of its bytes changed once; the receipts of every try;
 * the adverts' signatures.  And the lengths and the keys that are none, and
 * what no call may leave on its stack.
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
#include <string.h>

#include <cmocka.h>

#include <pnut/crypto.h>

#include "mc_crypt.h"
#include "mc_vectors.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define COUNT(a)      (sizeof(a) / sizeof((a)[0]))

/* An advert's parts in its payload */

#define ADVERT_TIME   PNUT_ED25519_PUBLIC
#define ADVERT_SIGN   (ADVERT_TIME + 4)
#define ADVERT_APP    (ADVERT_SIGN + PNUT_ED25519_SIGNATURE)

/* A thread's stack, with room for the C library's own part of it; and how
 * much of it lies between a call looked at and the thread's end, which
 * writes there again
 */

#define STACK         (256 * 1024)
#define STACK_GAP     (32 * 1024)

/* A text's inside, and its length once it is sealed */

#define SECRET_TEXT   "\1\2\3\4" "\0" "at nine, by the old bridge"
#define SECRET_LEN    (sizeof(SECRET_TEXT) - 1)
#define SECRET_SEALED (MC_CRYPT_CHECK + 2 * PNUT_AES_BLOCK)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct who_s
{
  char name[8];
  uint8_t secret[PNUT_ED25519_SECRET];
  uint8_t pub[PNUT_ED25519_PUBLIC];
};

struct key_s
{
  char name[8];
  uint8_t secret[MC_CRYPT_SECRET];
};

/* A vector that is an advert as it was heard, and what its signature is */

struct advert_s
{
  FAR const char *name;
  int ret;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static struct mcv_s g_v;
static struct who_s g_who[8];
static int g_nwho;
static struct key_s g_keys[4];
static int g_nkeys;

/* The stack of the calls looked at afterwards, and what they gave */

static uint8_t g_stack[STACK] __attribute__((aligned(4096)));
static CODE void (*g_call)(void);
static uint8_t g_sealed[MC_CRYPT_SEALED_MAX];
static uint8_t g_opened[MC_CRYPT_PLAIN_MAX];
static uint8_t g_receipt[MC_CRYPT_RECEIPT];
static int g_ret;

static const struct advert_s g_adverts[] =
{
  { "advert-stranger", 0 },
  { "odd-advert-long", 0 },
  { "bad-advert-long-signed", -EBADMSG },
  { "bad-advert-signature", -EBADMSG },
  { "bad-advert-name-changed", -EBADMSG },
  { "bad-advert-time-changed", -EBADMSG }
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The vectors' people and channels, once for all the tests */

static int setup(void **state)
{
  FAR const char *kind;
  FAR struct who_s *who;
  FAR struct key_s *key;

  if (mcv_open(&g_v, MCV_PACKETS) < 0)
    {
      return -1;
    }

  while (mcv_next(&g_v) > 0)
    {
      kind = mcv_field(&g_v, "kind");
      if (strcmp(kind, "identity") == 0 && g_nwho < (int)COUNT(g_who))
        {
          who = &g_who[g_nwho++];
          strlcpy(who->name, mcv_field(&g_v, "name"), sizeof(who->name));
          mcv_bytes(&g_v, "secret", who->secret, sizeof(who->secret));
          mcv_bytes(&g_v, "public", who->pub, sizeof(who->pub));
        }
      else if (strcmp(kind, "channel-key") == 0 &&
               g_nkeys < (int)COUNT(g_keys))
        {
          key = &g_keys[g_nkeys++];
          strlcpy(key->name, mcv_field(&g_v, "channel"), sizeof(key->name));
          mcv_bytes(&g_v, "key", key->secret, sizeof(key->secret));
        }
    }

  mcv_close(&g_v);
  return g_nwho == 6 && g_nkeys == 3 ? 0 : -1;
}

/* One of them, by its name, or by the name in a vector's field */

static FAR const struct who_s *who_is(FAR const char *name)
{
  int i;

  for (i = 0; i < g_nwho; i++)
    {
      if (strcmp(g_who[i].name, name) == 0)
        {
          return &g_who[i];
        }
    }

  fail_msg("nobody called %s", name);
  return NULL;
}

static FAR const struct who_s *who(FAR const char *field)
{
  return who_is(mcv_field(&g_v, field));
}

static FAR const uint8_t *channel(FAR const char *name)
{
  int i;

  for (i = 0; i < g_nkeys; i++)
    {
      if (strcmp(g_keys[i].name, name) == 0)
        {
          return g_keys[i].secret;
        }
    }

  fail_msg("no channel called %s", name);
  return NULL;
}

/* Where a well made packet's payload begins */

static int payload(FAR const uint8_t *packet)
{
  int route = packet[0] & 3;
  int at = route == 0 || route == 3 ? 5 : 1;

  return at + 1 + (packet[at] & 63) * ((packet[at] >> 6) + 1);
}

/* The payload of the packet of the vector of that name, or of the one read
 * last, for NULL: its length
 */

static int heard(FAR const char *name, FAR uint8_t *out)
{
  uint8_t packet[MCV_BYTES];
  int len;
  int at;

  if (name != NULL)
    {
      assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
      assert_int_equal(mcv_find(&g_v, name), 1);
    }

  len = mcv_bytes(&g_v, "packet", packet, sizeof(packet));
  assert_true(len > 0);
  at = payload(packet);
  assert_true(at < len);
  memcpy(out, packet + at, len - at);
  if (name != NULL)
    {
      mcv_close(&g_v);
    }

  return len - at;
}

/* What a vector of a sealed kind holds: its secret, its plain bytes and
 * their length, its sealed bytes and theirs; false for another kind
 */

static bool sealed_vector(FAR uint8_t *secret, FAR uint8_t *plain,
                          FAR int *plainlen, FAR uint8_t *sealed,
                          FAR int *sealedlen)
{
  FAR const char *kind = mcv_field(&g_v, "kind");
  uint8_t other[MC_CRYPT_SECRET];
  uint8_t body[MCV_BYTES];
  int head;

  if (strcmp(kind, "dm") == 0 || strcmp(kind, "path") == 0)
    {
      /* The same secret at both ends */

      head = 2;
      assert_int_equal(mc_crypt_shared(who("from")->secret, who("to")->pub,
                                       secret), 0);
      assert_int_equal(mc_crypt_shared(who("to")->secret, who("from")->pub,
                                       other), 0);
      assert_memory_equal(secret, other, MC_CRYPT_SECRET);
    }
  else if (strcmp(kind, "channel-text") == 0)
    {
      head = 1;
      memcpy(secret, channel(mcv_field(&g_v, "channel")), MC_CRYPT_SECRET);
    }
  else
    {
      return false;
    }

  *plainlen = mcv_bytes(&g_v, "plain", plain, MC_CRYPT_PLAIN_MAX);
  assert_true(*plainlen > 0);
  *sealedlen = heard(NULL, body) - head;
  assert_true(*sealedlen > 0 && *sealedlen <= MC_CRYPT_SEALED_MAX);
  memcpy(sealed, body + head, *sealedlen);
  return true;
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

/* The calls: one that does leave it, and the three */

static void call_leave(void)
{
  volatile char text[SECRET_LEN];
  size_t i;

  for (i = 0; i < SECRET_LEN; i++)
    {
      text[i] = SECRET_TEXT[i];
    }

  g_ret = text[0];
}

static void call_seal(void)
{
  g_ret = mc_crypt_seal(channel("1"), (FAR const uint8_t *)SECRET_TEXT,
                        SECRET_LEN, g_sealed, sizeof(g_sealed));
}

static void call_open(void)
{
  g_ret = mc_crypt_open(channel("1"), g_sealed, SECRET_SEALED, g_opened,
                        sizeof(g_opened));
}

static void call_receipt(void)
{
  g_ret = mc_crypt_receipt((FAR const uint8_t *)SECRET_TEXT, SECRET_LEN,
                           who_is("a")->pub, g_receipt);
}

/****************************************************************************
 * Name: test_crypt_shared
 *
 * Description:
 *   The secrets the vectors' nodes share, and none with a key that is no
 *   public key: a point that is not on the curve, one that would give a
 *   secret anybody knows, a digit wrong; nor with a secret key that is
 *   none.
 *
 ****************************************************************************/

static void test_crypt_shared(void **state)
{
  uint8_t shared[MC_CRYPT_SECRET];
  uint8_t want[MC_CRYPT_SECRET];
  uint8_t secret[PNUT_ED25519_SECRET];
  uint8_t peer[PNUT_ED25519_PUBLIC];
  int count = 0;
  int wrong = 0;
  int i;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  while (mcv_next(&g_v) > 0)
    {
      if (strcmp(mcv_field(&g_v, "kind"), "shared") == 0)
        {
          assert_int_equal(mcv_bytes(&g_v, "shared", want, sizeof(want)),
                           sizeof(want));
          assert_int_equal(mc_crypt_shared(who("own")->secret,
                                           who("peer")->pub, shared), 0);
          assert_memory_equal(shared, want, sizeof(want));
          count++;
        }
    }

  mcv_close(&g_v);
  assert_true(count >= 4);

  memset(peer, 0, sizeof(peer));
  assert_int_equal(mc_crypt_shared(who_is("b")->secret, peer, shared),
                   -EINVAL);
  peer[0] = 1;
  assert_int_equal(mc_crypt_shared(who_is("b")->secret, peer, shared),
                   -EINVAL);
  memset(peer, 0xff, sizeof(peer));
  assert_int_equal(mc_crypt_shared(who_is("b")->secret, peer, shared),
                   -EINVAL);

  /* One digit typed wrong: most such keys are none */

  for (i = 0; i < PNUT_ED25519_PUBLIC; i++)
    {
      memcpy(peer, who_is("a")->pub, sizeof(peer));
      peer[i] ^= 0x10;
      wrong += mc_crypt_shared(who_is("b")->secret, peer, shared) ==
               -EINVAL;
    }

  assert_in_range(wrong, PNUT_ED25519_PUBLIC / 3, PNUT_ED25519_PUBLIC);

  memcpy(secret, who_is("b")->secret, sizeof(secret));
  secret[0] |= 1;
  assert_int_equal(mc_crypt_shared(secret, who_is("a")->pub, shared),
                   -EINVAL);
}

/****************************************************************************
 * Name: test_crypt_sealed
 *
 * Description:
 *   Every direct message, returned path and channel text of the vectors:
 *   sealed as MeshCore sealed it, also in its own place, and opened again,
 *   with zeros after it to whole blocks; and never with another's secret.
 *
 ****************************************************************************/

static void test_crypt_sealed(void **state)
{
  uint8_t secret[MC_CRYPT_SECRET];
  uint8_t plain[MC_CRYPT_PLAIN_MAX];
  uint8_t sealed[MC_CRYPT_SEALED_MAX];
  uint8_t out[MC_CRYPT_SEALED_MAX];
  int count = 0;
  int full = 0;
  int len;
  int n;
  int i;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  while (mcv_next(&g_v) > 0)
    {
      if (!sealed_vector(secret, plain, &len, sealed, &n))
        {
          continue;
        }

      count++;
      full += len % PNUT_AES_BLOCK == 0;
      memset(out, 0xee, sizeof(out));
      assert_int_equal(mc_crypt_seal(secret, plain, len, out, sizeof(out)),
                       n);
      assert_memory_equal(out, sealed, n);

      memset(out, 0xee, sizeof(out));
      memcpy(out, plain, len);
      assert_int_equal(mc_crypt_seal(secret, out, len, out, n), n);
      assert_memory_equal(out, sealed, n);

      memset(out, 0xee, sizeof(out));
      assert_int_equal(mc_crypt_open(secret, sealed, n, out, sizeof(out)),
                       n - MC_CRYPT_CHECK);
      assert_memory_equal(out, plain, len);
      for (i = len; i < n - MC_CRYPT_CHECK; i++)
        {
          assert_int_equal(out[i], 0);
        }

      assert_int_equal(out[n - MC_CRYPT_CHECK], 0xee);

      /* The cipher's half of the secret alone is not the secret */

      secret[MC_CRYPT_SECRET - 1] ^= 1;
      assert_int_equal(mc_crypt_open(secret, sealed, n, out, sizeof(out)),
                       -EBADMSG);
    }

  mcv_close(&g_v);
  assert_true(count >= 22);
  assert_true(full >= 1);         /* No zero after one of them */
}

/****************************************************************************
 * Name: test_crypt_changed
 *
 * Description:
 *   Each byte of a sealed packet changed once: refused, and nothing
 *   written.  A short one and the longest of the vectors.
 *
 ****************************************************************************/

static void test_crypt_changed(void **state)
{
  static FAR const char * const names[] =
    {
      "dm-flood-0", "dm-longest", "channel-text", "path-receipt-2-hops"
    };

  uint8_t secret[MC_CRYPT_SECRET];
  uint8_t plain[MC_CRYPT_PLAIN_MAX];
  uint8_t sealed[MC_CRYPT_SEALED_MAX];
  uint8_t out[MC_CRYPT_PLAIN_MAX];
  int len;
  int n;
  int i;
  int k;

  for (k = 0; k < (int)COUNT(names); k++)
    {
      assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
      assert_int_equal(mcv_find(&g_v, names[k]), 1);
      assert_true(sealed_vector(secret, plain, &len, sealed, &n));
      mcv_close(&g_v);

      memset(out, 0xee, sizeof(out));
      memset(plain, 0xee, sizeof(plain));
      for (i = 0; i < n; i++)
        {
          sealed[i] ^= 0xff;
          assert_int_equal(mc_crypt_open(secret, sealed, n, out,
                                         sizeof(out)), -EBADMSG);
          assert_memory_equal(out, plain, sizeof(out));
          sealed[i] ^= 0xff;
        }

      assert_int_equal(mc_crypt_open(secret, sealed, n, out, sizeof(out)),
                       n - MC_CRYPT_CHECK);
    }
}

/****************************************************************************
 * Name: test_crypt_lengths
 *
 * Description:
 *   Every length, each with its check right: only whole blocks open, from
 *   one to eleven.  Every length sealed, but none and one too many.  No
 *   room says so, and the vectors' own wrong ones are refused.
 *
 ****************************************************************************/

static void test_crypt_lengths(void **state)
{
  FAR const uint8_t *secret = channel("1");
  uint8_t shared[MC_CRYPT_SECRET];
  uint8_t mac[PNUT_SHA256_BYTES];
  uint8_t sealed[MCV_BYTES];
  uint8_t plain[MCV_BYTES];
  uint8_t out[MCV_BYTES];
  int len;
  int n;

  for (len = 0; len < MCV_BYTES; len++)
    {
      memset(sealed, 0x5a, sizeof(sealed));
      if (len >= MC_CRYPT_CHECK)
        {
          pnut_hmac_sha256(secret, MC_CRYPT_SECRET, sealed + MC_CRYPT_CHECK,
                           len - MC_CRYPT_CHECK, mac);
          memcpy(sealed, mac, MC_CRYPT_CHECK);
        }

      n = len > MC_CRYPT_CHECK && len <= MC_CRYPT_SEALED_MAX &&
          (len - MC_CRYPT_CHECK) % PNUT_AES_BLOCK == 0 ?
          len - MC_CRYPT_CHECK : -EINVAL;
      assert_int_equal(mc_crypt_open(secret, sealed, len, out,
                                     sizeof(out)), n);
    }

  memset(plain, 'y', sizeof(plain));
  for (len = 0; len < MCV_BYTES; len++)
    {
      n = len > 0 && len <= MC_CRYPT_PLAIN_MAX ?
          MC_CRYPT_CHECK + (len + PNUT_AES_BLOCK - 1) / PNUT_AES_BLOCK *
          PNUT_AES_BLOCK : -EINVAL;
      assert_int_equal(mc_crypt_seal(secret, plain, len, sealed,
                                     sizeof(sealed)), n);
      if (n > 0)
        {
          assert_int_equal(mc_crypt_open(secret, sealed, n, out,
                                         sizeof(out)), n - MC_CRYPT_CHECK);
          assert_memory_equal(out, plain, len);
        }
    }

  assert_int_equal(mc_crypt_seal(secret, plain, SIZE_MAX, sealed,
                                 sizeof(sealed)), -EINVAL);

  /* No room for the last byte */

  n = mc_crypt_seal(secret, plain, 17, sealed, 34);
  assert_int_equal(n, 34);
  memset(out, 0xee, sizeof(out));
  assert_int_equal(mc_crypt_open(secret, sealed, n, out, 31), -E2BIG);
  assert_int_equal(out[0], 0xee);
  assert_int_equal(mc_crypt_open(secret, sealed, n, out, 32), 32);
  assert_int_equal(mc_crypt_seal(secret, plain, 17, sealed, 33), -E2BIG);

  /* Nothing behind the check, 15 bytes with a right one, a bit of the check
   * and of the text wrong, from "a" to "b"
   */

  assert_int_equal(mc_crypt_shared(who_is("b")->secret, who_is("a")->pub,
                                   shared), 0);
  n = heard("bad-dm-no-text", sealed);
  assert_int_equal(mc_crypt_open(shared, sealed + 2, n - 2, out,
                                 sizeof(out)), -EINVAL);
  n = heard("bad-dm-15", sealed);
  assert_int_equal(mc_crypt_open(shared, sealed + 2, n - 2, out,
                                 sizeof(out)), -EINVAL);
  n = heard("bad-dm-check", sealed);
  assert_int_equal(mc_crypt_open(shared, sealed + 2, n - 2, out,
                                 sizeof(out)), -EBADMSG);
  n = heard("bad-dm-changed", sealed);
  assert_int_equal(mc_crypt_open(shared, sealed + 2, n - 2, out,
                                 sizeof(out)), -EBADMSG);
  n = heard("bad-channel-short", sealed);
  assert_int_equal(mc_crypt_open(secret, sealed + 1, n - 1, out,
                                 sizeof(out)), -EINVAL);
  n = heard("bad-channel-check", sealed);
  assert_int_equal(mc_crypt_open(secret, sealed + 1, n - 1, out,
                                 sizeof(out)), -EBADMSG);
}

/****************************************************************************
 * Name: test_crypt_receipt
 *
 * Description:
 *   The receipt of every direct message of the vectors, at both ends: from
 *   what its sender seals, which for the fourth try and later has the try's
 *   number after the text, and from what its receiver opened, zeros and
 *   all.  With the receiver's key it is another.
 *
 ****************************************************************************/

static void test_crypt_receipt(void **state)
{
  uint8_t secret[MC_CRYPT_SECRET];
  uint8_t plain[MC_CRYPT_PLAIN_MAX];
  uint8_t sealed[MC_CRYPT_SEALED_MAX];
  uint8_t out[MC_CRYPT_PLAIN_MAX];
  uint8_t receipt[MC_CRYPT_RECEIPT + 1];
  uint8_t want[MC_CRYPT_RECEIPT];
  int count = 0;
  int len;
  int n;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  while (mcv_next(&g_v) > 0)
    {
      if (strcmp(mcv_field(&g_v, "kind"), "dm") != 0)
        {
          continue;
        }

      count++;
      assert_true(sealed_vector(secret, plain, &len, sealed, &n));
      assert_int_equal(mcv_bytes(&g_v, "receipt", want, sizeof(want)),
                       sizeof(want));

      memset(receipt, 0xee, sizeof(receipt));
      assert_int_equal(mc_crypt_receipt(plain, len, who("from")->pub,
                                        receipt), 0);
      assert_memory_equal(receipt, want, sizeof(want));
      assert_int_equal(receipt[MC_CRYPT_RECEIPT], 0xee);

      n = mc_crypt_open(secret, sealed, n, out, sizeof(out));
      assert_true(n >= len);
      assert_int_equal(mc_crypt_receipt(out, n, who("from")->pub, receipt),
                       0);
      assert_memory_equal(receipt, want, sizeof(want));

      assert_int_equal(mc_crypt_receipt(out, n, who("to")->pub, receipt),
                       0);
      assert_memory_not_equal(receipt, want, sizeof(want));
    }

  mcv_close(&g_v);
  assert_true(count >= 13);
}

/****************************************************************************
 * Name: test_crypt_receipt_longest
 *
 * Description:
 *   The receipt of a text of 171 bytes, which fills a packet and has no
 *   zero after it; of an empty one; and of what is too short, or too long,
 *   to be a text's inside.
 *
 ****************************************************************************/

static void test_crypt_receipt_longest(void **state)
{
  FAR const uint8_t *sender = who_is("a")->pub;
  uint8_t shared[MC_CRYPT_SECRET];
  uint8_t sealed[MCV_BYTES];
  uint8_t plain[MCV_BYTES];
  uint8_t all[MCV_BYTES];
  uint8_t hash[PNUT_SHA256_BYTES];
  uint8_t receipt[MC_CRYPT_RECEIPT];
  int n;

  assert_int_equal(mc_crypt_shared(who_is("b")->secret, sender, shared), 0);
  n = heard("odd-dm-171", sealed);
  memset(plain, 0xee, sizeof(plain));
  n = mc_crypt_open(shared, sealed + 2, n - 2, plain, sizeof(plain));
  assert_int_equal(n, MC_CRYPT_TEXT_HEAD + 171);
  assert_int_equal(plain[n - 1], 'z');

  /* Made here once more: the head, the text and the sender's key in one */

  memcpy(all, plain, n);
  memcpy(all + n, sender, PNUT_ED25519_PUBLIC);
  pnut_sha256(all, n + PNUT_ED25519_PUBLIC, hash);
  assert_int_equal(mc_crypt_receipt(plain, n, sender, receipt), 0);
  assert_memory_equal(receipt, hash, sizeof(receipt));

  memcpy(all + MC_CRYPT_TEXT_HEAD, sender, PNUT_ED25519_PUBLIC);
  pnut_sha256(all, MC_CRYPT_TEXT_HEAD + PNUT_ED25519_PUBLIC, hash);
  assert_int_equal(mc_crypt_receipt(plain, MC_CRYPT_TEXT_HEAD, sender,
                                    receipt), 0);
  assert_memory_equal(receipt, hash, sizeof(receipt));
  plain[MC_CRYPT_TEXT_HEAD] = '\0';
  assert_int_equal(mc_crypt_receipt(plain, n, sender, receipt), 0);
  assert_memory_equal(receipt, hash, sizeof(receipt));

  assert_int_equal(mc_crypt_receipt(plain, MC_CRYPT_TEXT_HEAD - 1, sender,
                                    receipt), -EINVAL);
  assert_int_equal(mc_crypt_receipt(plain, MC_CRYPT_PLAIN_MAX + 1, sender,
                                    receipt), -EINVAL);
}

/****************************************************************************
 * Name: test_crypt_advert
 *
 * Description:
 *   The signature of every advert of the vectors, made and verified; with
 *   any part of the advert changed, or another node's key, it is none.
 *
 ****************************************************************************/

static void test_crypt_advert(void **state)
{
  uint8_t app[MC_CRYPT_APP_MAX + 1];
  uint8_t signature[PNUT_ED25519_SIGNATURE];
  uint8_t secret[PNUT_ED25519_SECRET];
  uint8_t want[PNUT_ED25519_SIGNATURE];
  uint8_t bare[PNUT_ED25519_PUBLIC + 4];
  FAR const struct who_s *from;
  int64_t time;
  int count = 0;
  int len;
  int i;

  assert_int_equal(mcv_open(&g_v, MCV_PACKETS), 0);
  while (mcv_next(&g_v) > 0)
    {
      if (strcmp(mcv_field(&g_v, "kind"), "advert") != 0)
        {
          continue;
        }

      count++;
      from = who("from");
      len = mcv_bytes(&g_v, "app", app, sizeof(app));
      assert_true(len > 0);
      assert_int_equal(mcv_number(&g_v, "time", &time), 0);
      assert_int_equal(mcv_bytes(&g_v, "signature", want, sizeof(want)),
                       sizeof(want));

      assert_int_equal(mc_crypt_sign(from->secret, from->pub, time, app,
                                     len, signature), 0);
      assert_memory_equal(signature, want, sizeof(want));
      assert_int_equal(mc_crypt_verify(from->pub, time, app, len,
                                       signature), 0);

      assert_int_equal(mc_crypt_verify(from->pub, time + 1, app, len,
                                       signature), -EBADMSG);
      assert_int_equal(mc_crypt_verify(from->pub, time, app, len - 1,
                                       signature), -EBADMSG);
      assert_int_equal(mc_crypt_verify(who_is("r2")->pub, time, app, len,
                                       signature), -EBADMSG);
      for (i = 0; i < len; i++)
        {
          app[i] ^= 0x20;
          assert_int_equal(mc_crypt_verify(from->pub, time, app, len,
                                           signature), -EBADMSG);
          app[i] ^= 0x20;
        }

      signature[count % PNUT_ED25519_SIGNATURE] ^= 1;
      assert_int_equal(mc_crypt_verify(from->pub, time, app, len,
                                       signature), -EBADMSG);
    }

  mcv_close(&g_v);
  assert_true(count >= 9);

  /* One byte too much to sign, and a secret key that is none */

  from = who_is("a");
  memset(app, 'n', sizeof(app));
  assert_int_equal(mc_crypt_sign(from->secret, from->pub, 0, app,
                                 MC_CRYPT_APP_MAX, signature), 0);
  assert_int_equal(mc_crypt_sign(from->secret, from->pub, 0, app,
                                 MC_CRYPT_APP_MAX + 1, signature), -EINVAL);
  memcpy(secret, from->secret, sizeof(secret));
  secret[31] = 0;
  assert_int_equal(mc_crypt_sign(secret, from->pub, 0, app, 1, signature),
                   -EINVAL);

  /* Another node's public key, as one kept from before a new identity */

  assert_int_equal(mc_crypt_sign(from->secret, who_is("b")->pub, 0, app, 1,
                                 signature), -EINVAL);

  /* Nothing to say, and nowhere: the key and the time are signed */

  memcpy(bare, from->pub, PNUT_ED25519_PUBLIC);
  memcpy(bare + PNUT_ED25519_PUBLIC, "\1\2\3\4", 4);
  assert_int_equal(pnut_ed25519_sign(from->secret, bare, sizeof(bare),
                                     want), 0);
  assert_int_equal(mc_crypt_sign(from->secret, from->pub, 0x04030201, NULL,
                                 0, signature), 0);
  assert_memory_equal(signature, want, sizeof(want));
  assert_int_equal(mc_crypt_verify(from->pub, 0x04030201, NULL, 0,
                                   signature), 0);
}

/****************************************************************************
 * Name: test_crypt_advert_heard
 *
 * Description:
 *   Adverts as they are heard, taken from the packet: right ones, changed
 *   ones, and ones that say more than the 32 bytes that are signed.
 *
 ****************************************************************************/

static void test_crypt_advert_heard(void **state)
{
  uint8_t advert[MCV_BYTES];
  uint32_t time;
  int len;
  int i;

  for (i = 0; i < (int)COUNT(g_adverts); i++)
    {
      len = heard(g_adverts[i].name, advert);
      assert_true(len > ADVERT_APP);
      time = advert[ADVERT_TIME] | advert[ADVERT_TIME + 1] << 8 |
             advert[ADVERT_TIME + 2] << 16 |
             (uint32_t)advert[ADVERT_TIME + 3] << 24;
      assert_int_equal(mc_crypt_verify(advert, time, advert + ADVERT_APP,
                                       len - ADVERT_APP,
                                       advert + ADVERT_SIGN),
                       g_adverts[i].ret);
    }
}

/****************************************************************************
 * Name: test_crypt_leaves_nothing
 *
 * Description:
 *   What no call leaves on its stack: the text, the key, and the hashes
 *   made of them, but for the bytes that go out.
 *
 ****************************************************************************/

static void test_crypt_leaves_nothing(void **state)
{
  static CODE void (*const calls[])(void) =
    {
      call_seal, call_open, call_receipt
    };

  static const int rets[] =
    {
      SECRET_SEALED, SECRET_SEALED - MC_CRYPT_CHECK, 0
    };

  FAR const uint8_t *secret = channel("1");
  FAR const uint8_t *text = (FAR const uint8_t *)SECRET_TEXT;
  uint8_t bytes[SECRET_LEN + PNUT_ED25519_PUBLIC];
  uint8_t mac[PNUT_SHA256_BYTES];
  uint8_t hash[PNUT_SHA256_BYTES];
  int i;

  /* What is left is seen */

  assert_true(left(call_leave, SECRET_TEXT, SECRET_LEN));

  call_seal();
  assert_int_equal(g_ret, SECRET_SEALED);
  pnut_hmac_sha256(secret, MC_CRYPT_SECRET, g_sealed + MC_CRYPT_CHECK,
                   SECRET_SEALED - MC_CRYPT_CHECK, mac);
  memcpy(bytes, text, SECRET_LEN);
  memcpy(bytes + SECRET_LEN, who_is("a")->pub, PNUT_ED25519_PUBLIC);
  pnut_sha256(bytes, sizeof(bytes), hash);

  for (i = 0; i < (int)COUNT(calls); i++)
    {
      assert_false(left(calls[i], text + MC_CRYPT_TEXT_HEAD,
                        SECRET_LEN - MC_CRYPT_TEXT_HEAD));
      assert_int_equal(g_ret, rets[i]);
      assert_false(left(calls[i], secret, PNUT_AES_KEY_128));
      assert_false(left(calls[i], mac + MC_CRYPT_CHECK,
                        sizeof(mac) - MC_CRYPT_CHECK));
      assert_false(left(calls[i], hash + MC_CRYPT_RECEIPT,
                        sizeof(hash) - MC_CRYPT_RECEIPT));
    }

  assert_memory_equal(g_opened, text, SECRET_LEN);
  assert_memory_equal(g_receipt, hash, MC_CRYPT_RECEIPT);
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
    cmocka_unit_test(test_crypt_shared),
    cmocka_unit_test(test_crypt_sealed),
    cmocka_unit_test(test_crypt_changed),
    cmocka_unit_test(test_crypt_lengths),
    cmocka_unit_test(test_crypt_receipt),
    cmocka_unit_test(test_crypt_receipt_longest),
    cmocka_unit_test(test_crypt_advert),
    cmocka_unit_test(test_crypt_advert_heard),
    cmocka_unit_test(test_crypt_leaves_nothing),
  };

  return cmocka_run_group_tests_name("mc_crypt", tests, setup, NULL);
}

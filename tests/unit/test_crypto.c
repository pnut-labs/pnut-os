/****************************************************************************
 * pnut-os/tests/unit/test_crypto.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* libpnut's cryptography on published vectors: NIST SP 800-38A for AES in
 * ECB and CTR, RFC 3610 and NIST's CAVP for CCM, FIPS 180's examples for
 * the hashes, RFC 4231 for HMAC, RFC 8032 for Ed25519, RFC 7748 for
 * X25519; each byte changed told; the sizes and the keys refused; what is
 * encrypted in place; and which calls take memory from the heap
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cmocka.h>

#include <pnut/crypto.h>

#include "crypto_vectors.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define COUNT(a)  (sizeof(a) / sizeof((a)[0]))

/* The longest message of a vector, RFC 8032's of 1023 bytes, and more */

#define MSG_MAX   1100

/* The heap is watched where the C library lets a program put its own calls
 * before it: a linker's --wrap does not reach Mbed TLS's shared library
 */

#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__)
#  define HEAP_WATCHED 1
#endif

/****************************************************************************
 * Private Types
 ****************************************************************************/

/* SP 800-38A's: one message, under each key */

struct aes_vector_s
{
  const char *key;
  const char *ecb;                /* F.1.1, F.1.5 */
  const char *ctr;                /* F.5.1, F.5.5 */
};

struct hmac_vector_s
{
  const char *key;
  const char *data;
  const char *mac;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const char g_aes_plain[] =
  "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
  "30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710";

static const char g_aes_counter[] = "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff";

static const struct aes_vector_s g_aes[] =
{
  {
    "2b7e151628aed2a6abf7158809cf4f3c",
    "3ad77bb40d7a3660a89ecaf32466ef97f5d3d58503b9699de785895a96fdbaaf"
    "43b1cd7f598ece23881b00e3ed0306887b0c785e27e8ad3f8223207104725dd4",
    "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff"
    "5ae4df3edbd5d35e5b4f09020db03eab1e031dda2fbe03d1792170a0f3009cee"
  },
  {
    "603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4",
    "f3eed1bdb5d2a03c064b5a7e3db181f8591ccb10d410ed26dc5ba74a31362870"
    "b6ed21b99ca6f4f9f153e7b1beafed1d23304b7a39f9f3ff067d8d8f9e24ecc7",
    "601ec313775789a5b7a7f504bbf3d228f443e3ca4d62b59aca84e990cacaf5c5"
    "2b0930daa23de94ce87017ba2d84988ddfc9c58db67aada613c2dd08457941a6"
  },
};

/* RFC 4231's test cases 1, 2 and 6: the last key is longer than a block */

static const struct hmac_vector_s g_hmac[] =
{
  {
    "0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b",
    "4869205468657265",
    "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"
  },
  {
    "4a656665",
    "7768617420646f2079612077616e7420666f72206e6f7468696e673f",
    "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"
  },
  {
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
    "aaaaaa",
    "54657374205573696e67204c6172676572205468616e20426c6f636b2d53697a"
    "65204b6579202d2048617368204b6579204669727374",
    "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"
  },
};

/* The expanded form of RFC 8032's first secret, and X25519 of its first two
 * keys as MeshCore derives it: worked out apart from the libraries, from
 * the RFCs' own formulas
 */

static const char g_expanded[] =
  "307c83864f2833cb427a2ef1c00a013cfdff2768d980c0a3a520f006904de94f"
  "9b4f0afe280b746a778684e75442502057b7473a03f08f96f5a38e9287e01f8f";

static const char g_shared[] =
  "5166f24a6918368e2af831a4affadd97af0ac326bdf143596c045967cc00230e";

static uint8_t g_msg[MSG_MAX];
static uint8_t g_want[MSG_MAX];
static uint8_t g_out[MSG_MAX];
static uint8_t g_ad[64];

#ifdef HEAP_WATCHED

/* While watched: the memory taken and given back, in calls; there is none */

static bool g_watch;
static bool g_none;
static int g_taken;
static int g_given;

#endif

/****************************************************************************
 * Private Functions
 ****************************************************************************/

#ifdef HEAP_WATCHED

void *__libc_malloc(size_t size);
void *__libc_calloc(size_t n, size_t size);
void __libc_free(void *p);

void *malloc(size_t size)
{
  g_taken += g_watch;
  return g_watch && g_none ? NULL : __libc_malloc(size);
}

void *calloc(size_t n, size_t size)
{
  g_taken += g_watch;
  return g_watch && g_none ? NULL : __libc_calloc(n, size);
}

void free(void *p)
{
  g_given += g_watch && p != NULL;
  __libc_free(p);
}

#endif /* HEAP_WATCHED */

static int digit(char c)
{
  return c <= '9' ? c - '0' : c - 'a' + 10;
}

/* Hexadecimal digits as bytes: how many */

static size_t hex(const char *text, uint8_t *out)
{
  size_t n;

  for (n = 0; text[2 * n] != '\0'; n++)
    {
      out[n] = (uint8_t)(digit(text[2 * n]) << 4 | digit(text[2 * n + 1]));
    }

  return n;
}

static bool zeros(const uint8_t *p, size_t len)
{
  size_t i;

  for (i = 0; i < len && p[i] == 0; i++)
    {
    }

  return i == len;
}

static void test_aes_ecb(void **state)
{
  uint8_t key[32];
  size_t keylen;
  size_t i;

  assert_int_equal(hex(g_aes_plain, g_msg), 64);
  for (i = 0; i < COUNT(g_aes); i++)
    {
      keylen = hex(g_aes[i].key, key);
      hex(g_aes[i].ecb, g_want);

      assert_int_equal(pnut_aes_ecb_encrypt(key, keylen, g_msg, 64, g_out),
                       0);
      assert_memory_equal(g_out, g_want, 64);

      /* And back, in place */

      assert_int_equal(pnut_aes_ecb_decrypt(key, keylen, g_out, 64, g_out),
                       0);
      assert_memory_equal(g_out, g_msg, 64);
      assert_int_equal(pnut_aes_ecb_encrypt(key, keylen, g_out, 64, g_out),
                       0);
      assert_memory_equal(g_out, g_want, 64);
    }

  assert_int_equal(pnut_aes_ecb_encrypt(key, 32, g_msg, 0, g_out), 0);
  assert_int_equal(pnut_aes_ecb_encrypt(key, 24, g_msg, 64, g_out),
                   -EINVAL);
  assert_int_equal(pnut_aes_ecb_decrypt(key, 0, g_msg, 64, g_out),
                   -EINVAL);
  assert_int_equal(pnut_aes_ecb_encrypt(key, 32, g_msg, 63, g_out),
                   -EINVAL);
  assert_int_equal(pnut_aes_ecb_decrypt(key, 32, g_msg, 17, g_out),
                   -EINVAL);
}

static void test_aes_ctr(void **state)
{
  uint8_t counter[16];
  uint8_t kept[16];
  uint8_t key[32];
  size_t keylen;
  size_t len;
  size_t i;

  hex(g_aes_plain, g_msg);
  hex(g_aes_counter, counter);
  memcpy(kept, counter, sizeof(kept));
  for (i = 0; i < COUNT(g_aes); i++)
    {
      keylen = hex(g_aes[i].key, key);
      hex(g_aes[i].ctr, g_want);

      /* Of any length, and nothing past it */

      for (len = 0; len <= 64; len++)
        {
          memset(g_out, 0xee, sizeof(g_out));
          assert_int_equal(pnut_aes_ctr(key, keylen, counter, g_msg, len,
                                        g_out), 0);
          assert_memory_equal(g_out, g_want, len);
          assert_int_equal(g_out[len], 0xee);
        }

      /* The caller's counter is as it was; and back, in place */

      assert_memory_equal(counter, kept, sizeof(kept));
      assert_int_equal(pnut_aes_ctr(key, keylen, counter, g_out, 64, g_out),
                       0);
      assert_memory_equal(g_out, g_msg, 64);
    }

  /* The counter goes past its end to zero, all 16 bytes of it */

  memset(counter, 0xff, sizeof(counter));
  memset(g_msg, 0, 32);
  assert_int_equal(pnut_aes_ctr(key, 32, counter, g_msg, 32, g_out), 0);
  assert_int_equal(pnut_aes_ecb_encrypt(key, 32, g_msg, 16, g_want), 0);
  assert_memory_equal(g_out + 16, g_want, 16);

  assert_int_equal(pnut_aes_ctr(key, 24, counter, g_msg, 32, g_out),
                   -EINVAL);
}

static void ccm_vector(const struct ccm_vector_s *v)
{
  uint8_t key[32];
  uint8_t nonce[16];
  size_t keylen = hex(v->key, key);
  size_t noncelen = hex(v->nonce, nonce);
  size_t adlen = hex(v->ad, g_ad);
  size_t len = hex(v->plain, g_msg);
  size_t sealed = hex(v->sealed, g_want);
  size_t i;

  assert_int_equal(sealed, len + v->taglen);

  memset(g_out, 0xee, sizeof(g_out));
  assert_int_equal(pnut_aes_ccm_seal(key, keylen, nonce, noncelen, g_ad,
                                     adlen, g_msg, len, v->taglen, g_out),
                   0);
  assert_memory_equal(g_out, g_want, sealed);
  assert_int_equal(g_out[sealed], 0xee);

  memset(g_out, 0xee, sizeof(g_out));
  assert_int_equal(pnut_aes_ccm_open(key, keylen, nonce, noncelen, g_ad,
                                     adlen, g_want, sealed, v->taglen,
                                     g_out), 0);
  assert_memory_equal(g_out, g_msg, len);
  assert_int_equal(g_out[len], 0xee);

  /* In place */

  assert_int_equal(pnut_aes_ccm_seal(key, keylen, nonce, noncelen, g_ad,
                                     adlen, g_out, len, v->taglen, g_out),
                   0);
  assert_memory_equal(g_out, g_want, sealed);
  assert_int_equal(pnut_aes_ccm_open(key, keylen, nonce, noncelen, g_ad,
                                     adlen, g_out, sealed, v->taglen,
                                     g_out), 0);
  assert_memory_equal(g_out, g_msg, len);

  /* Each byte changed is told, and nothing of the message given: in what
   * was sealed, the data beside it, the nonce and the key
   */

  for (i = 0; i < sealed + adlen + noncelen + keylen; i++)
    {
      uint8_t *p = i < sealed ? &g_want[i] :
                   i < sealed + adlen ? &g_ad[i - sealed] :
                   i < sealed + adlen + noncelen ?
                   &nonce[i - sealed - adlen] :
                   &key[i - sealed - adlen - noncelen];

      *p ^= 0x01;
      memset(g_out, 0xee, sizeof(g_out));
      assert_int_equal(pnut_aes_ccm_open(key, keylen, nonce, noncelen, g_ad,
                                         adlen, g_want, sealed, v->taglen,
                                         g_out), -EBADMSG);
      assert_true(zeros(g_out, len));
      *p ^= 0x01;
    }
}

static void test_aes_ccm(void **state)
{
  size_t i;

  for (i = 0; i < COUNT(g_rfc3610); i++)
    {
      ccm_vector(&g_rfc3610[i]);
    }

  for (i = 0; i < COUNT(g_cavp); i++)
    {
      ccm_vector(&g_cavp[i]);
    }
}

static void test_aes_ccm_sizes(void **state)
{
  static uint8_t big[65536 + 16];
  static const uint8_t key[32];
  static const uint8_t nonce[13];
  size_t n;

  for (n = 0; n <= 18; n++)
    {
      assert_int_equal(pnut_aes_ccm_seal(key, 16, nonce, 13, NULL, 0, g_msg,
                                         32, n, g_out),
                       n >= 4 && n <= 16 && n % 2 == 0 ? 0 : -EINVAL);
      assert_int_equal(pnut_aes_ccm_seal(key, 16, nonce, n, NULL, 0, g_msg,
                                         32, 8, g_out),
                       n >= 7 && n <= 13 ? 0 : -EINVAL);
    }

  assert_int_equal(pnut_aes_ccm_seal(key, 24, nonce, 13, NULL, 0, g_msg, 32,
                                     8, g_out), -EINVAL);
  assert_int_equal(pnut_aes_ccm_open(key, 24, nonce, 13, NULL, 0, g_msg, 32,
                                     8, g_out), -EINVAL);
  assert_int_equal(pnut_aes_ccm_open(key, 16, nonce, 13, NULL, 0, g_msg, 32,
                                     0, g_out), -EINVAL);

  /* Shorter than its tag, whatever length the nonce leaves room for */

  assert_int_equal(pnut_aes_ccm_open(key, 16, nonce, 13, NULL, 0, g_msg, 7,
                                     8, g_out), -EINVAL);
  assert_int_equal(pnut_aes_ccm_open(key, 16, nonce, 7, NULL, 0, g_msg, 7,
                                     8, g_out), -EINVAL);

  /* Of no bytes: a tag alone */

  assert_int_equal(pnut_aes_ccm_seal(key, 16, nonce, 13, g_ad, 8, NULL, 0,
                                     8, g_out), 0);
  assert_int_equal(pnut_aes_ccm_open(key, 16, nonce, 13, g_ad, 8, g_out, 8,
                                     8, g_msg), 0);
  assert_int_equal(pnut_aes_ccm_open(key, 16, nonce, 13, g_ad, 7, g_out, 8,
                                     8, g_msg), -EBADMSG);

  /* The longest a nonce of 13 allows, and one more; the data beside it */

  assert_int_equal(pnut_aes_ccm_seal(key, 16, nonce, 13, NULL, 0, big,
                                     65535, 8, big), 0);
  assert_int_equal(pnut_aes_ccm_open(key, 16, nonce, 13, NULL, 0, big,
                                     65535 + 8, 8, big), 0);
  assert_true(zeros(big, 65535));
  assert_int_equal(pnut_aes_ccm_seal(key, 16, nonce, 13, NULL, 0, big,
                                     65536, 8, big), -EINVAL);
  assert_int_equal(pnut_aes_ccm_seal(key, 16, nonce, 13, big, 65279, g_msg,
                                     32, 8, g_out), 0);
  assert_int_equal(pnut_aes_ccm_seal(key, 16, nonce, 13, big, 65280, g_msg,
                                     32, 8, g_out), -EINVAL);
}

static void test_hashes(void **state)
{
  static const char two[] =
    "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  static const char two512[] =
    "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
    "hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";

  hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
      g_want);
  pnut_sha256("abc", 3, g_out);
  assert_memory_equal(g_out, g_want, PNUT_SHA256_BYTES);

  hex("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
      g_want);
  pnut_sha256(two, strlen(two), g_out);
  assert_memory_equal(g_out, g_want, PNUT_SHA256_BYTES);

  hex("ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
      "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f",
      g_want);
  pnut_sha512("abc", 3, g_out);
  assert_memory_equal(g_out, g_want, PNUT_SHA512_BYTES);

  hex("8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018"
      "501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909",
      g_want);
  pnut_sha512(two512, strlen(two512), g_out);
  assert_memory_equal(g_out, g_want, PNUT_SHA512_BYTES);
}

static void test_hmac(void **state)
{
  uint8_t key[131];
  size_t keylen;
  size_t len;
  size_t i;

  for (i = 0; i < COUNT(g_hmac); i++)
    {
      keylen = hex(g_hmac[i].key, key);
      len = hex(g_hmac[i].data, g_msg);
      hex(g_hmac[i].mac, g_want);
      pnut_hmac_sha256(key, keylen, g_msg, len, g_out);
      assert_memory_equal(g_out, g_want, PNUT_SHA256_BYTES);
    }
}

static void test_ed25519(void **state)
{
  uint8_t secret[PNUT_ED25519_SECRET];
  uint8_t pub[PNUT_ED25519_PUBLIC];
  uint8_t again[PNUT_ED25519_PUBLIC];
  uint8_t want[PNUT_ED25519_PUBLIC];
  uint8_t seed[PNUT_ED25519_SEED];
  size_t len;
  size_t i;

  for (i = 0; i < COUNT(g_rfc8032); i++)
    {
      hex(g_rfc8032[i].seed, seed);
      hex(g_rfc8032[i].pub, want);
      len = hex(g_rfc8032[i].msg, g_msg);
      assert_int_equal(hex(g_rfc8032[i].signature, g_want), 64);

      assert_int_equal(pnut_ed25519_keypair(seed, pub, secret), 0);
      assert_memory_equal(pub, want, sizeof(pub));
      assert_int_equal(pnut_ed25519_public(secret, again), 0);
      assert_memory_equal(again, want, sizeof(again));

      assert_int_equal(pnut_ed25519_sign(secret, g_msg, len, g_out), 0);
      assert_memory_equal(g_out, g_want, PNUT_ED25519_SIGNATURE);
      assert_int_equal(pnut_ed25519_verify(pub, g_msg, len, g_want), 0);

      /* Another message is not signed by it */

      assert_int_equal(pnut_ed25519_verify(pub, g_msg, len + 1, g_want),
                       -EBADMSG);
    }
}

static void test_ed25519_changed(void **state)
{
  uint8_t pub[PNUT_ED25519_PUBLIC];
  size_t len;
  size_t i;

  /* RFC 8032's third: a message of 2 bytes */

  hex(g_rfc8032[2].pub, pub);
  len = hex(g_rfc8032[2].msg, g_msg);
  hex(g_rfc8032[2].signature, g_want);
  for (i = 0; i < PNUT_ED25519_SIGNATURE + len + sizeof(pub); i++)
    {
      uint8_t *p = i < PNUT_ED25519_SIGNATURE ? &g_want[i] :
                   i < PNUT_ED25519_SIGNATURE + len ?
                   &g_msg[i - PNUT_ED25519_SIGNATURE] :
                   &pub[i - PNUT_ED25519_SIGNATURE - len];

      *p ^= 0x10;
      assert_int_equal(pnut_ed25519_verify(pub, g_msg, len, g_want),
                       -EBADMSG);
      *p ^= 0x10;
    }

  assert_int_equal(pnut_ed25519_verify(pub, g_msg, len, g_want), 0);
}

static void test_ed25519_expanded(void **state)
{
  uint8_t secret[PNUT_ED25519_SECRET];
  uint8_t other[PNUT_ED25519_SECRET];
  uint8_t pub[PNUT_ED25519_PUBLIC];
  uint8_t peer[PNUT_ED25519_PUBLIC];
  uint8_t seed[PNUT_ED25519_SEED];
  uint8_t shared[PNUT_X25519_KEY];

  /* The seed's secret is the expanded one, as MeshCore keeps it */

  hex(g_rfc8032[0].seed, seed);
  assert_int_equal(pnut_ed25519_keypair(seed, pub, secret), 0);
  hex(g_expanded, g_want);
  assert_memory_equal(secret, g_want, sizeof(secret));

  /* The secret two such keys share, the same from both ends */

  hex(g_rfc8032[1].seed, seed);
  assert_int_equal(pnut_ed25519_keypair(seed, peer, other), 0);
  hex(g_shared, g_want);
  assert_int_equal(pnut_ed25519_shared(secret, peer, shared), 0);
  assert_memory_equal(shared, g_want, sizeof(shared));
  memset(shared, 0, sizeof(shared));
  assert_int_equal(pnut_ed25519_shared(other, pub, shared), 0);
  assert_memory_equal(shared, g_want, sizeof(shared));

  /* libsodium's form, the seed and the public key, is refused, not used
   * as if it were the expanded one
   */

  hex(g_rfc8032[0].seed, other);
  hex(g_rfc8032[0].pub, other + PNUT_ED25519_SEED);
  assert_int_equal(pnut_ed25519_public(other, pub), -EINVAL);
  assert_int_equal(pnut_ed25519_sign(other, "x", 1, g_out), -EINVAL);
  assert_int_equal(pnut_ed25519_shared(other, peer, shared), -EINVAL);

  /* So is a scalar with one bit out of place, at either end */

  memcpy(other, secret, sizeof(other));
  other[0] ^= 0x01;
  assert_int_equal(pnut_ed25519_public(other, pub), -EINVAL);
  memcpy(other, secret, sizeof(other));
  other[31] ^= 0x40;
  assert_int_equal(pnut_ed25519_public(other, pub), -EINVAL);
  memcpy(other, secret, sizeof(other));
  other[31] ^= 0x80;
  assert_int_equal(pnut_ed25519_public(other, pub), -EINVAL);

  /* A peer's key that is the neutral point, or no point at all */

  memset(peer, 0, sizeof(peer));
  peer[0] = 1;
  assert_int_equal(pnut_ed25519_shared(secret, peer, shared), -EINVAL);
  peer[0] = 2;
  assert_int_equal(pnut_ed25519_shared(secret, peer, shared), -EINVAL);
}

static void test_x25519(void **state)
{
  uint8_t alice[PNUT_X25519_KEY];
  uint8_t bob[PNUT_X25519_KEY];
  uint8_t k[PNUT_X25519_KEY];
  uint8_t u[PNUT_X25519_KEY];
  uint8_t next[PNUT_X25519_KEY];
  int i;

  /* 5.2, the two first */

  hex("a546e36bf0527c9d3b16154b82465edd62144c0ac1fc5a18506a2244ba449ac4",
      k);
  hex("e6db6867583030db3594c1a424b15f7c726624ec26b3353b10a903a6d0ab1c4c",
      u);
  hex("c3da55379de9c6908e94ea4df28d084f32eccf03491c71f754b4075577a28552",
      g_want);
  assert_int_equal(pnut_x25519_shared(k, u, g_out), 0);
  assert_memory_equal(g_out, g_want, PNUT_X25519_KEY);

  hex("4b66e9d4d1b4673c5ad22691957d6af5c11b6421e0ea01d42ca4169e7918ba0d",
      k);
  hex("e5210f12786811d3f4b7959d0538ae2c31dbe7106fc03c3efc4cd549c715a493",
      u);
  hex("95cbde9476e8907d7aade45cb4b873f88b595a68799fa152e6f8f7647aac7957",
      g_want);
  assert_int_equal(pnut_x25519_shared(k, u, g_out), 0);
  assert_memory_equal(g_out, g_want, PNUT_X25519_KEY);

  /* 1,000 times over */

  memset(k, 0, sizeof(k));
  k[0] = 9;
  memcpy(u, k, sizeof(u));
  for (i = 0; i < 1000; i++)
    {
      assert_int_equal(pnut_x25519_shared(k, u, next), 0);
      memcpy(u, k, sizeof(u));
      memcpy(k, next, sizeof(k));
    }

  hex("684cf59ba83309552800ef566f2f4d3c1c3887c49360e3875f2eb94d99532c51",
      g_want);
  assert_memory_equal(k, g_want, sizeof(k));

  /* 6.1: two keys, their public ones, and what they share */

  hex("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a",
      alice);
  hex("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb",
      bob);
  hex("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a",
      g_want);
  assert_int_equal(pnut_x25519_public(alice, k), 0);
  assert_memory_equal(k, g_want, sizeof(k));
  hex("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f",
      g_want);
  assert_int_equal(pnut_x25519_public(bob, u), 0);
  assert_memory_equal(u, g_want, sizeof(u));

  hex("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742",
      g_want);
  assert_int_equal(pnut_x25519_shared(alice, u, g_out), 0);
  assert_memory_equal(g_out, g_want, PNUT_X25519_KEY);
  assert_int_equal(pnut_x25519_shared(bob, k, g_out), 0);
  assert_memory_equal(g_out, g_want, PNUT_X25519_KEY);

  /* A peer that would make the secret zeros */

  memset(u, 0, sizeof(u));
  assert_int_equal(pnut_x25519_shared(alice, u, g_out), -EINVAL);
}

#ifdef HEAP_WATCHED

/* No call takes memory, but for AES-CCM, which gives it back, and says so
 * when there is none.  Mbed TLS can be built so that CCM takes none either.
 */

static void test_heap(void **state)
{
  static const uint8_t seed[PNUT_ED25519_SEED] = "a seed made up for this test";
  static const uint8_t msg[32] = "a message";
  uint8_t secret[PNUT_ED25519_SECRET];
  uint8_t sig[PNUT_ED25519_SIGNATURE];
  uint8_t pub[PNUT_ED25519_PUBLIC];
  uint8_t out[sizeof(msg) + 8];
  uint8_t hash[PNUT_SHA512_BYTES];
  int taken;
  int ret = 0;

  g_taken = 0;
  g_given = 0;
  g_watch = true;
  ret |= pnut_random(out, 32);
  ret |= pnut_aes_ecb_encrypt(seed, 32, msg, 32, out);
  ret |= pnut_aes_ecb_decrypt(seed, 32, out, 32, out);
  ret |= pnut_aes_ctr(seed, 16, msg, msg, 32, out);
  pnut_sha256(msg, 32, hash);
  pnut_sha512(msg, 32, hash);
  pnut_hmac_sha256(seed, 32, msg, 32, hash);
  ret |= pnut_ed25519_keypair(seed, pub, secret);
  ret |= pnut_ed25519_sign(secret, msg, 32, sig);
  ret |= pnut_ed25519_verify(pub, msg, 32, sig);
  ret |= pnut_ed25519_shared(secret, pub, hash);
  ret |= pnut_x25519_public(seed, pub);
  ret |= pnut_x25519_shared(seed, pub, hash);
  g_watch = false;
  assert_int_equal(ret, 0);
  assert_int_equal(g_taken, 0);
  assert_int_equal(g_given, 0);

  g_watch = true;
  ret  = pnut_aes_ccm_seal(seed, 32, seed, 13, NULL, 0, msg, 32, 8, out);
  ret |= pnut_aes_ccm_open(seed, 32, seed, 13, NULL, 0, out, 40, 8, out);
  g_watch = false;
  assert_int_equal(ret, 0);
  assert_memory_equal(out, msg, 32);
  assert_int_equal(g_given, g_taken);
  taken = g_taken;

  g_watch = true;
  g_none  = true;
  ret     = pnut_aes_ccm_seal(seed, 32, seed, 13, NULL, 0, msg, 32, 8, out);
  g_none  = false;
  g_watch = false;
  assert_int_equal(ret, taken > 0 ? -ENOMEM : 0);

  assert_int_equal(pnut_aes_ccm_seal(seed, 32, seed, 13, NULL, 0, msg, 32, 8,
                                     out), 0);
  g_watch = true;
  g_none  = true;
  ret     = pnut_aes_ccm_open(seed, 32, seed, 13, NULL, 0, out, 40, 8, out);
  g_none  = false;
  g_watch = false;
  assert_int_equal(ret, taken > 0 ? -ENOMEM : 0);
}

#endif /* HEAP_WATCHED */

static void test_small(void **state)
{
  uint8_t a[40];
  uint8_t b[40];
  size_t i;

  /* Random bytes: every one of them is written (each stays as it was, in
   * eight draws, once in 2^64), and none past them
   */

  for (i = 0; i < 39; i++)
    {
      int draws = 0;

      do
        {
          memset(a, 0x5a, sizeof(a));
          assert_int_equal(pnut_random(a, 39), 0);
          assert_int_equal(a[39], 0x5a);
          draws++;
        }
      while (a[i] == 0x5a && draws < 8);

      assert_int_not_equal(a[i], 0x5a);
    }

  assert_int_equal(pnut_random(b, 39), 0);
  assert_memory_not_equal(a, b, 39);
  assert_int_equal(pnut_random(b, 0), 0);

  memcpy(b, a, sizeof(b));
  assert_true(pnut_equal(a, b, sizeof(a)));
  for (i = 0; i < sizeof(a); i++)
    {
      b[i] ^= 0x80;
      assert_false(pnut_equal(a, b, sizeof(a)));
      assert_true(pnut_equal(a, b, i));
      b[i] ^= 0x80;
    }

  memset(b, 0xee, sizeof(b));
  pnut_wipe(b, 39);
  assert_true(zeros(b, 39));
  assert_int_equal(b[39], 0xee);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(void)
{
  const struct CMUnitTest tests[] =
  {
    cmocka_unit_test(test_aes_ecb),
    cmocka_unit_test(test_aes_ctr),
    cmocka_unit_test(test_aes_ccm),
    cmocka_unit_test(test_aes_ccm_sizes),
    cmocka_unit_test(test_hashes),
    cmocka_unit_test(test_hmac),
    cmocka_unit_test(test_ed25519),
    cmocka_unit_test(test_ed25519_changed),
    cmocka_unit_test(test_ed25519_expanded),
    cmocka_unit_test(test_x25519),
#ifdef HEAP_WATCHED
    cmocka_unit_test(test_heap),
#endif
    cmocka_unit_test(test_small),
  };

  return cmocka_run_group_tests_name("crypto", tests, NULL, NULL);
}

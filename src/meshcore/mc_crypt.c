/****************************************************************************
 * pnut-os/src/meshcore/mc_crypt.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* MeshCore's cryptography (mc_crypt.h).  What is sealed is AES-128 in ECB,
 * with the secret's first 16 bytes; its check, the first two bytes of
 * HMAC-SHA-256 with all 32, is of the encrypted bytes and stands before
 * them.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "mc_crypt.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* What an advert's signature is of: its key, its time, what it says */

#define CRYPT_AT_TIME     PNUT_ED25519_PUBLIC
#define CRYPT_AT_APP      (CRYPT_AT_TIME + 4)
#define CRYPT_SIGNED_MAX  (CRYPT_AT_APP + MC_CRYPT_APP_MAX)

#if MC_CRYPT_SECRET != PNUT_X25519_KEY
#  error "MC_CRYPT_SECRET is not a shared secret's size"
#endif

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The check of encrypted bytes, MC_CRYPT_CHECK of them */

static void crypt_check(FAR const uint8_t *secret, FAR const uint8_t *body,
                        size_t len, FAR uint8_t *check)
{
  uint8_t mac[PNUT_SHA256_BYTES];

  pnut_hmac_sha256(secret, MC_CRYPT_SECRET, body, len, mac);
  memcpy(check, mac, MC_CRYPT_CHECK);
  pnut_wipe(mac, sizeof(mac));
}

/* The bytes an advert's signature is of: their length */

static size_t crypt_signed(FAR uint8_t *buf, FAR const uint8_t *pub,
                           uint32_t time, FAR const uint8_t *app, size_t len)
{
  memcpy(buf, pub, PNUT_ED25519_PUBLIC);
  buf[CRYPT_AT_TIME]     = (uint8_t)time;
  buf[CRYPT_AT_TIME + 1] = (uint8_t)(time >> 8);
  buf[CRYPT_AT_TIME + 2] = (uint8_t)(time >> 16);
  buf[CRYPT_AT_TIME + 3] = (uint8_t)(time >> 24);
  if (len > 0)                    /* Else app may be NULL */
    {
      memcpy(buf + CRYPT_AT_APP, app, len);
    }

  return CRYPT_AT_APP + len;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_crypt_shared
 ****************************************************************************/

int mc_crypt_shared(FAR const uint8_t *secret, FAR const uint8_t *peer,
                    FAR uint8_t *shared)
{
  return pnut_ed25519_shared(secret, peer, shared);
}

/****************************************************************************
 * Name: mc_crypt_seal
 ****************************************************************************/

int mc_crypt_seal(FAR const uint8_t *secret, FAR const uint8_t *plain,
                  size_t len, FAR uint8_t *out, size_t size)
{
  FAR uint8_t *body = out + MC_CRYPT_CHECK;
  size_t whole;
  int ret;

  if (len == 0 || len > MC_CRYPT_PLAIN_MAX)
    {
      return -EINVAL;
    }

  whole = (len + PNUT_AES_BLOCK - 1) / PNUT_AES_BLOCK * PNUT_AES_BLOCK;
  if (size < MC_CRYPT_CHECK + whole)
    {
      return -E2BIG;
    }

  memmove(body, plain, len);
  memset(body + len, 0, whole - len);
  ret = pnut_aes_ecb_encrypt(secret, PNUT_AES_KEY_128, body, whole, body);
  if (ret < 0)
    {
      pnut_wipe(body, whole);     /* Never a text in the clear */
      return ret;
    }

  crypt_check(secret, body, whole, out);
  return (int)(MC_CRYPT_CHECK + whole);
}

/****************************************************************************
 * Name: mc_crypt_open
 ****************************************************************************/

int mc_crypt_open(FAR const uint8_t *secret, FAR const uint8_t *sealed,
                  size_t len, FAR uint8_t *plain, size_t size)
{
  FAR const uint8_t *body = sealed + MC_CRYPT_CHECK;
  uint8_t check[MC_CRYPT_CHECK];
  int ret;

  if (len < MC_CRYPT_CHECK + PNUT_AES_BLOCK || len > MC_CRYPT_SEALED_MAX ||
      (len - MC_CRYPT_CHECK) % PNUT_AES_BLOCK != 0)
    {
      return -EINVAL;
    }

  len -= MC_CRYPT_CHECK;
  if (size < len)
    {
      return -E2BIG;
    }

  crypt_check(secret, body, len, check);
  if (!pnut_equal(check, sealed, MC_CRYPT_CHECK))
    {
      return -EBADMSG;
    }

  ret = pnut_aes_ecb_decrypt(secret, PNUT_AES_KEY_128, body, len, plain);
  return ret < 0 ? ret : (int)len;
}

/****************************************************************************
 * Name: mc_crypt_receipt
 ****************************************************************************/

int mc_crypt_receipt(FAR const uint8_t *plain, size_t len,
                     FAR const uint8_t *sender, FAR uint8_t *receipt)
{
  uint8_t buf[MC_CRYPT_PLAIN_MAX + PNUT_ED25519_PUBLIC];
  uint8_t hash[PNUT_SHA256_BYTES];

  if (len < MC_CRYPT_TEXT_HEAD || len > MC_CRYPT_PLAIN_MAX)
    {
      return -EINVAL;
    }

  /* The head may hold zeros, the text ends at its first */

  len = MC_CRYPT_TEXT_HEAD +
        strnlen((FAR const char *)plain + MC_CRYPT_TEXT_HEAD,
                len - MC_CRYPT_TEXT_HEAD);
  memcpy(buf, plain, len);
  memcpy(buf + len, sender, PNUT_ED25519_PUBLIC);
  pnut_sha256(buf, len + PNUT_ED25519_PUBLIC, hash);
  memcpy(receipt, hash, MC_CRYPT_RECEIPT);
  pnut_wipe(buf, sizeof(buf));
  pnut_wipe(hash, sizeof(hash));
  return OK;
}

/****************************************************************************
 * Name: mc_crypt_sign
 ****************************************************************************/

int mc_crypt_sign(FAR const uint8_t *secret, FAR const uint8_t *pub,
                  uint32_t time, FAR const uint8_t *app, size_t len,
                  FAR uint8_t *signature)
{
  uint8_t buf[CRYPT_SIGNED_MAX];
  uint8_t own[PNUT_ED25519_PUBLIC];
  int ret;

  if (len > MC_CRYPT_APP_MAX)
    {
      return -EINVAL;
    }

  /* Every node drops an advert signed with another key than it carries */

  ret = pnut_ed25519_public(secret, own);
  if (ret < 0)
    {
      return ret;
    }

  if (!pnut_equal(own, pub, sizeof(own)))
    {
      return -EINVAL;
    }

  len = crypt_signed(buf, pub, time, app, len);
  return pnut_ed25519_sign(secret, buf, len, signature);
}

/****************************************************************************
 * Name: mc_crypt_verify
 ****************************************************************************/

int mc_crypt_verify(FAR const uint8_t *pub, uint32_t time,
                    FAR const uint8_t *app, size_t len,
                    FAR const uint8_t *signature)
{
  uint8_t buf[CRYPT_SIGNED_MAX];

  if (len > MC_CRYPT_APP_MAX)
    {
      len = MC_CRYPT_APP_MAX;
    }

  len = crypt_signed(buf, pub, time, app, len);
  return pnut_ed25519_verify(pub, buf, len, signature);
}

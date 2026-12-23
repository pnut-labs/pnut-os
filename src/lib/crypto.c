/****************************************************************************
 * pnut-os/src/lib/crypto.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* libpnut's cryptography (pnut/crypto.h): AES from Mbed TLS, the rest from
 * libsodium.
 *
 * sodium_init() is not called, and libsodium's randombytes are not used:
 * they keep a descriptor of /dev/urandom in a static, and in the flat
 * build every program shares that static, while the descriptor is one
 * program's own.  What is called here needs neither.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#include <mbedtls/aes.h>
#include <mbedtls/ccm.h>
#include <mbedtls/cipher.h>
#include <sodium.h>

#include <pnut/crypto.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* An Ed25519 secret's halves: the scalar, and what nonces are made from */

#define ED25519_SCALAR  32
#define ED25519_PREFIX  32

/* A SHA-512, a scalar not reduced yet */

#define ED25519_WIDE    crypto_core_ed25519_NONREDUCEDSCALARBYTES

#if PNUT_SHA256_BYTES != crypto_hash_sha256_BYTES || \
    PNUT_SHA512_BYTES != crypto_hash_sha512_BYTES || \
    PNUT_SHA256_BYTES != crypto_auth_hmacsha256_BYTES || \
    PNUT_ED25519_SEED != crypto_sign_SEEDBYTES || \
    PNUT_ED25519_PUBLIC != crypto_sign_PUBLICKEYBYTES || \
    PNUT_ED25519_SIGNATURE != crypto_sign_BYTES || \
    PNUT_X25519_KEY != crypto_scalarmult_curve25519_BYTES || \
    PNUT_SHA512_BYTES != crypto_core_ed25519_NONREDUCEDSCALARBYTES
#  error "pnut/crypto.h's sizes are not libsodium's"
#endif

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Mbed TLS takes keys of 24 bytes too, which are not offered */

static bool aes_key_ok(size_t keylen)
{
  return keylen == PNUT_AES_KEY_128 || keylen == PNUT_AES_KEY_256;
}

/* An Mbed TLS error as an errno value */

static int aes_error(int ret)
{
  switch (ret)
    {
      case 0:
        return OK;

      case MBEDTLS_ERR_CCM_AUTH_FAILED:
        return -EBADMSG;

      case MBEDTLS_ERR_CIPHER_ALLOC_FAILED:
        return -ENOMEM;

      default:
        return -EINVAL;
    }
}

/****************************************************************************
 * Name: aes_ecb
 ****************************************************************************/

static int aes_ecb(FAR const uint8_t *key, size_t keylen, int mode,
                   FAR const uint8_t *in, size_t len, FAR uint8_t *out)
{
  mbedtls_aes_context aes;
  size_t i;
  int ret;

  if (!aes_key_ok(keylen) || len % PNUT_AES_BLOCK != 0)
    {
      return -EINVAL;
    }

  mbedtls_aes_init(&aes);
  ret = mode == MBEDTLS_AES_ENCRYPT ?
        mbedtls_aes_setkey_enc(&aes, key, keylen * 8) :
        mbedtls_aes_setkey_dec(&aes, key, keylen * 8);

  for (i = 0; ret == 0 && i < len; i += PNUT_AES_BLOCK)
    {
      ret = mbedtls_aes_crypt_ecb(&aes, mode, in + i, out + i);
    }

  mbedtls_aes_free(&aes);
  return aes_error(ret);
}

/****************************************************************************
 * Name: ed25519_secret_ok
 *
 * Description:
 *   Whether 64 bytes can be an expanded secret key: its scalar has the
 *   bits RFC 8032 sets and clears.  A seed with its public key, which is
 *   libsodium's form, has them one time in 32.
 *
 ****************************************************************************/

static bool ed25519_secret_ok(FAR const uint8_t *secret)
{
  return (secret[0] & 0x07) == 0 && (secret[31] & 0xc0) == 0x40;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int pnut_random(FAR void *buf, size_t len)
{
  FAR uint8_t *p = buf;
  ssize_t n;
  int ret = OK;
  int fd;

  fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    {
      return -errno;
    }

  while (len > 0)
    {
      n = read(fd, p, len);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n <= 0)
        {
          ret = n < 0 ? -errno : -EIO;
          break;
        }

      p   += n;
      len -= n;
    }

  close(fd);
  return ret;
}

void pnut_wipe(FAR void *buf, size_t len)
{
  sodium_memzero(buf, len);
}

bool pnut_equal(FAR const void *a, FAR const void *b, size_t len)
{
  return sodium_memcmp(a, b, len) == 0;
}

int pnut_aes_ecb_encrypt(FAR const uint8_t *key, size_t keylen,
                         FAR const uint8_t *in, size_t len,
                         FAR uint8_t *out)
{
  return aes_ecb(key, keylen, MBEDTLS_AES_ENCRYPT, in, len, out);
}

int pnut_aes_ecb_decrypt(FAR const uint8_t *key, size_t keylen,
                         FAR const uint8_t *in, size_t len,
                         FAR uint8_t *out)
{
  return aes_ecb(key, keylen, MBEDTLS_AES_DECRYPT, in, len, out);
}

int pnut_aes_ctr(FAR const uint8_t *key, size_t keylen,
                 FAR const uint8_t *counter, FAR const uint8_t *in,
                 size_t len, FAR uint8_t *out)
{
  mbedtls_aes_context aes;
  uint8_t next[PNUT_AES_BLOCK];
  uint8_t stream[PNUT_AES_BLOCK];
  size_t used = 0;
  int ret;

  if (!aes_key_ok(keylen))
    {
      return -EINVAL;
    }

  memcpy(next, counter, sizeof(next));
  memset(stream, 0, sizeof(stream));

  mbedtls_aes_init(&aes);
  ret = mbedtls_aes_setkey_enc(&aes, key, keylen * 8);
  if (ret == 0)
    {
      ret = mbedtls_aes_crypt_ctr(&aes, len, &used, next, stream, in, out);
    }

  mbedtls_aes_free(&aes);
  sodium_memzero(stream, sizeof(stream));
  return aes_error(ret);
}

int pnut_aes_ccm_seal(FAR const uint8_t *key, size_t keylen,
                      FAR const uint8_t *nonce, size_t noncelen,
                      FAR const uint8_t *ad, size_t adlen,
                      FAR const uint8_t *in, size_t len, size_t taglen,
                      FAR uint8_t *out)
{
  mbedtls_ccm_context ccm;
  int ret;

  if (!aes_key_ok(keylen))
    {
      return -EINVAL;
    }

  /* The other sizes are Mbed TLS's to check */

  mbedtls_ccm_init(&ccm);
  ret = mbedtls_ccm_setkey(&ccm, MBEDTLS_CIPHER_ID_AES, key, keylen * 8);
  if (ret == 0)
    {
      ret = mbedtls_ccm_encrypt_and_tag(&ccm, len, nonce, noncelen, ad,
                                        adlen, in, out, out + len, taglen);
    }

  mbedtls_ccm_free(&ccm);
  return aes_error(ret);
}

int pnut_aes_ccm_open(FAR const uint8_t *key, size_t keylen,
                      FAR const uint8_t *nonce, size_t noncelen,
                      FAR const uint8_t *ad, size_t adlen,
                      FAR const uint8_t *in, size_t len, size_t taglen,
                      FAR uint8_t *out)
{
  mbedtls_ccm_context ccm;
  int ret;

  if (!aes_key_ok(keylen) || len < taglen)
    {
      return -EINVAL;
    }

  len -= taglen;
  mbedtls_ccm_init(&ccm);
  ret = mbedtls_ccm_setkey(&ccm, MBEDTLS_CIPHER_ID_AES, key, keylen * 8);
  if (ret == 0)
    {
      ret = mbedtls_ccm_auth_decrypt(&ccm, len, nonce, noncelen, ad, adlen,
                                     in, out, in + len, taglen);
    }

  mbedtls_ccm_free(&ccm);
  return aes_error(ret);
}

void pnut_sha256(FAR const void *data, size_t len, FAR uint8_t *out)
{
  crypto_hash_sha256(out, data, len);
}

void pnut_sha512(FAR const void *data, size_t len, FAR uint8_t *out)
{
  crypto_hash_sha512(out, data, len);
}

void pnut_hmac_sha256(FAR const void *key, size_t keylen,
                      FAR const void *data, size_t len, FAR uint8_t *out)
{
  crypto_auth_hmacsha256_state state;

  crypto_auth_hmacsha256_init(&state, key, keylen);
  crypto_auth_hmacsha256_update(&state, data, len);
  crypto_auth_hmacsha256_final(&state, out);
  sodium_memzero(&state, sizeof(state));
}

int pnut_ed25519_keypair(FAR const uint8_t *seed, FAR uint8_t *pub,
                         FAR uint8_t *secret)
{
  crypto_hash_sha512(secret, seed, PNUT_ED25519_SEED);
  secret[0]  &= 0xf8;
  secret[31] &= 0x3f;
  secret[31] |= 0x40;
  return pnut_ed25519_public(secret, pub);
}

int pnut_ed25519_public(FAR const uint8_t *secret, FAR uint8_t *pub)
{
  if (!ed25519_secret_ok(secret) ||
      crypto_scalarmult_ed25519_base_noclamp(pub, secret) != 0)
    {
      return -EINVAL;
    }

  return OK;
}

int pnut_ed25519_sign(FAR const uint8_t *secret, FAR const void *msg,
                      size_t len, FAR uint8_t *signature)
{
  crypto_hash_sha512_state hash;
  uint8_t wide[ED25519_WIDE];
  uint8_t r[ED25519_SCALAR];
  uint8_t k[ED25519_SCALAR];
  uint8_t pub[PNUT_ED25519_PUBLIC];
  int ret;

  ret = pnut_ed25519_public(secret, pub);
  if (ret < 0)
    {
      return ret;
    }

  /* RFC 8032, 5.1.6: r is the hash of the prefix and the message, R its
   * point
   */

  crypto_hash_sha512_init(&hash);
  crypto_hash_sha512_update(&hash, secret + ED25519_SCALAR, ED25519_PREFIX);
  crypto_hash_sha512_update(&hash, msg, len);
  crypto_hash_sha512_final(&hash, wide);
  crypto_core_ed25519_scalar_reduce(r, wide);
  ret = crypto_scalarmult_ed25519_base_noclamp(signature, r);

  /* k is the hash of R, the public key and the message; S is k times the
   * scalar, plus r.  The sum is made here: libsodium's own call leaves r,
   * which gives the secret away, on the stack.
   */

  crypto_hash_sha512_init(&hash);
  crypto_hash_sha512_update(&hash, signature, ED25519_SCALAR);
  crypto_hash_sha512_update(&hash, pub, sizeof(pub));
  crypto_hash_sha512_update(&hash, msg, len);
  crypto_hash_sha512_final(&hash, wide);
  crypto_core_ed25519_scalar_reduce(k, wide);

  memset(wide, 0, sizeof(wide));
  crypto_core_ed25519_scalar_mul(wide, k, secret);
  sodium_add(wide, r, sizeof(r));
  crypto_core_ed25519_scalar_reduce(signature + ED25519_SCALAR, wide);

  sodium_memzero(r, sizeof(r));
  sodium_memzero(wide, sizeof(wide));
  return ret == 0 ? OK : -EINVAL;
}

int pnut_ed25519_verify(FAR const uint8_t *pub, FAR const void *msg,
                        size_t len, FAR const uint8_t *signature)
{
  return crypto_sign_verify_detached(signature, msg, len, pub) == 0 ?
         OK : -EBADMSG;
}

int pnut_ed25519_shared(FAR const uint8_t *secret, FAR const uint8_t *peer,
                        FAR uint8_t *shared)
{
  uint8_t point[PNUT_X25519_KEY];

  if (!ed25519_secret_ok(secret) ||
      crypto_sign_ed25519_pk_to_curve25519(point, peer) != 0)
    {
      return -EINVAL;
    }

  return pnut_x25519_shared(secret, point, shared);
}

int pnut_x25519_public(FAR const uint8_t *secret, FAR uint8_t *pub)
{
  return crypto_scalarmult_curve25519_base(pub, secret) == 0 ?
         OK : -EINVAL;
}

int pnut_x25519_shared(FAR const uint8_t *secret, FAR const uint8_t *peer,
                       FAR uint8_t *shared)
{
  return crypto_scalarmult_curve25519(shared, secret, peer) == 0 ?
         OK : -EINVAL;
}

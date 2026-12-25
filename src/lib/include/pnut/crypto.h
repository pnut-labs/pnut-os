/****************************************************************************
 * pnut-os/src/lib/include/pnut/crypto.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_LIB_PNUT_CRYPTO_H
#define __PNUT_OS_LIB_PNUT_CRYPTO_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Sizes, in bytes */

#define PNUT_AES_BLOCK          16
#define PNUT_AES_KEY_128        16
#define PNUT_AES_KEY_256        32

#define PNUT_SHA256_BYTES       32
#define PNUT_SHA512_BYTES       64

#define PNUT_ED25519_SEED       32
#define PNUT_ED25519_PUBLIC     32
#define PNUT_ED25519_SECRET     64    /* Expanded: see below */
#define PNUT_ED25519_SIGNATURE  64

#define PNUT_X25519_KEY         32    /* A secret, a public or a shared one */

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Cryptography for any native program (RFC 0023): AES from Mbed TLS, the
 * rest from libsodium, in software, the same on the device, in the
 * simulator and in the tests.  A program's image takes only the calls it
 * makes.
 *
 * Every size is in bytes.  A call that can fail returns zero (OK) or a
 * negated errno value: -EINVAL for a size or a key it cannot take,
 * -EBADMSG for data, or a signature, that is not what its sender made.
 * After an error the output holds nothing to use.
 *
 * The calls keep nothing between them, may be made from any thread, and
 * wipe the keys they copied.  The caller wipes its own (pnut_wipe()), and
 * never logs one.
 *
 * They allocate nothing, but for AES-CCM: Mbed TLS takes a few hundred
 * bytes from the heap for the call, and gives them back.  A handler takes
 * no memory (RFC 0023), so AES-CCM is called at a program's start or in a
 * job on a worker (pnut_job_submit()), not on the loop, nor in a
 * background job.
 *
 * Ed25519 and X25519 are slow: on a worker, and what stays the same, such
 * as the secret shared with a peer, is kept.  On the device
 * pnut_ed25519_verify() takes 3.5 KB of stack and pnut_ed25519_shared()
 * 2.9 KB, too much for a worker's usual 4096 bytes: a program that calls
 * them gives its worker 6144 (loop.h's stacksize).  The other calls take
 * 1.6 KB at most.
 */

/****************************************************************************
 * Name: pnut_random
 *
 * Description:
 *   Random bytes for a key, a seed or a nonce, from /dev/urandom.  On the
 *   device that is the chip's generator, which Espressif vouches for while
 *   Wi-Fi or Bluetooth is on; with both off, an oscillator of the chip
 *   alone feeds it.  In the simulator it is NuttX's software one: keys made
 *   there are no secret.
 *
 * Returned Value:
 *   Zero (OK); a negated errno value when there are none to be had: a
 *   program makes no key then.
 *
 ****************************************************************************/

int pnut_random(FAR void *buf, size_t len);

/* Write zeros over a key or a plaintext no longer needed, which the
 * compiler does not leave out as it may a memset()
 */

void pnut_wipe(FAR void *buf, size_t len);

/* Whether two of len bytes are the same, in a time that does not tell
 * where they differ: for a code or a hash from outside, never memcmp()
 */

bool pnut_equal(FAR const void *a, FAR const void *b, size_t len);

/****************************************************************************
 * Name: pnut_aes_ecb_encrypt, pnut_aes_ecb_decrypt
 *
 * Description:
 *   Each block by itself (NIST SP 800-38A), for a protocol that asks for
 *   it, as MeshCore's does: equal blocks give equal ciphertexts, and
 *   nothing tells a change.  A new format uses pnut_aes_ccm_seal().
 *
 * Input Parameters:
 *   key, keylen - The key, 16 or 32 bytes.
 *   in, len     - Whole blocks: a multiple of 16 bytes.
 *   out         - As long as in, and may be in itself.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL.
 *
 ****************************************************************************/

int pnut_aes_ecb_encrypt(FAR const uint8_t *key, size_t keylen,
                         FAR const uint8_t *in, size_t len,
                         FAR uint8_t *out);
int pnut_aes_ecb_decrypt(FAR const uint8_t *key, size_t keylen,
                         FAR const uint8_t *in, size_t len,
                         FAR uint8_t *out);

/****************************************************************************
 * Name: pnut_aes_ctr
 *
 * Description:
 *   A stream (NIST SP 800-38A): the same call encrypts and decrypts.
 *   Nothing tells a change, and a counter used twice under one key gives
 *   both messages away.
 *
 * Input Parameters:
 *   key, keylen - The key, 16 or 32 bytes.
 *   counter     - The first block's counter, 16 bytes; it goes up by one,
 *                 its last byte first, for each block.
 *   in, len     - Of any length.
 *   out         - As long as in, and may be in itself.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL.
 *
 ****************************************************************************/

int pnut_aes_ctr(FAR const uint8_t *key, size_t keylen,
                 FAR const uint8_t *counter, FAR const uint8_t *in,
                 size_t len, FAR uint8_t *out);

/****************************************************************************
 * Name: pnut_aes_ccm_seal, pnut_aes_ccm_open
 *
 * Description:
 *   Encrypt a message and add a tag that tells any change of it, or of the
 *   data sent beside it in the clear (RFC 3610, NIST SP 800-38C); and
 *   check the tag, then decrypt.  Not in a loop's handler: it takes memory
 *   for the call (above).
 *
 * Input Parameters:
 *   key, keylen     - The key, 16 or 32 bytes.
 *   nonce, noncelen - 7 to 13 bytes, never the same twice under one key.
 *                     A message is shorter than 256 to the power
 *                     15 - noncelen: with 13, 65,535 bytes at most.
 *   ad, adlen       - What the tag covers too and is not encrypted; NULL
 *                     and 0 for none; under 65,280 bytes.
 *   in, len         - The message; to open, the sealed one with its tag.
 *   taglen          - The tag's size: 4 to 16, an even number.
 *   out             - Sealed, the message's bytes and then the tag's,
 *                     len + taglen; opened, len - taglen.  It may be in
 *                     itself.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL; -ENOMEM; to open, -EBADMSG when the message, the
 *   data beside it, the nonce or the key is not the one it was sealed
 *   with, and out is then zeros.
 *
 ****************************************************************************/

int pnut_aes_ccm_seal(FAR const uint8_t *key, size_t keylen,
                      FAR const uint8_t *nonce, size_t noncelen,
                      FAR const uint8_t *ad, size_t adlen,
                      FAR const uint8_t *in, size_t len, size_t taglen,
                      FAR uint8_t *out);
int pnut_aes_ccm_open(FAR const uint8_t *key, size_t keylen,
                      FAR const uint8_t *nonce, size_t noncelen,
                      FAR const uint8_t *ad, size_t adlen,
                      FAR const uint8_t *in, size_t len, size_t taglen,
                      FAR uint8_t *out);

/* Hashes (FIPS 180-4), and a code of a message under a key of any length,
 * HMAC-SHA-256 (RFC 2104): out is PNUT_SHA256_BYTES or PNUT_SHA512_BYTES
 * long.  A code from outside is compared with pnut_equal().
 */

void pnut_sha256(FAR const void *data, size_t len, FAR uint8_t *out);
void pnut_sha512(FAR const void *data, size_t len, FAR uint8_t *out);
void pnut_hmac_sha256(FAR const void *key, size_t keylen,
                      FAR const void *data, size_t len, FAR uint8_t *out);

/* Ed25519 (RFC 8032).  A secret key here is always the expanded one, 64
 * bytes, as MeshCore keeps an identity: the seed's SHA-512, its first half
 * made a scalar.  It is not libsodium's secret key, which is 64 bytes too
 * (the seed, then the public key).  A seed gives the secret; a secret does
 * not give its seed back.
 */

/****************************************************************************
 * Name: pnut_ed25519_keypair
 *
 * Description:
 *   The key pair of a seed: 32 bytes of pnut_random(), for a new one.
 *
 * Returned Value:
 *   Zero (OK).
 *
 ****************************************************************************/

int pnut_ed25519_keypair(FAR const uint8_t *seed, FAR uint8_t *pub,
                         FAR uint8_t *secret);

/****************************************************************************
 * Name: pnut_ed25519_public
 *
 * Description:
 *   A secret key's public key: for an identity brought from elsewhere,
 *   which this also checks.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL when the 64 bytes are not an expanded secret key.
 *
 ****************************************************************************/

int pnut_ed25519_public(FAR const uint8_t *secret, FAR uint8_t *pub);

/****************************************************************************
 * Name: pnut_ed25519_sign
 *
 * Description:
 *   A message's signature, 64 bytes: the same each time, as RFC 8032 has
 *   it.  The public key is made again from the secret and not asked for:
 *   signing with another's would give the secret away.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL, as pnut_ed25519_public().
 *
 ****************************************************************************/

int pnut_ed25519_sign(FAR const uint8_t *secret, FAR const void *msg,
                      size_t len, FAR uint8_t *signature);

/****************************************************************************
 * Name: pnut_ed25519_verify
 *
 * Returned Value:
 *   Zero (OK) when the signature is the public key's owner's, of this
 *   message; -EBADMSG when it is not.
 *
 ****************************************************************************/

int pnut_ed25519_verify(FAR const uint8_t *pub, FAR const void *msg,
                        size_t len, FAR const uint8_t *signature);

/****************************************************************************
 * Name: pnut_ed25519_shared
 *
 * Description:
 *   The secret two owners of Ed25519 keys share, 32 bytes, as MeshCore
 *   derives it: X25519 with this secret key's scalar and the peer's public
 *   key turned into an X25519 one.  The peer, with its secret and our
 *   public key, gets the same.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL when the secret is not an expanded one, or the
 *   peer's key is no public key (or one that would give a known secret).
 *
 ****************************************************************************/

int pnut_ed25519_shared(FAR const uint8_t *secret, FAR const uint8_t *peer,
                        FAR uint8_t *shared);

/****************************************************************************
 * Name: pnut_x25519_public, pnut_x25519_shared
 *
 * Description:
 *   X25519 (RFC 7748): the public key of a secret one (32 bytes of
 *   pnut_random(), for a new one), and the secret shared with a peer.  The
 *   shared secret is hashed, or used as its protocol says, before it is a
 *   key.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL when the peer's key would give a secret of zeros.
 *
 ****************************************************************************/

int pnut_x25519_public(FAR const uint8_t *secret, FAR uint8_t *pub);
int pnut_x25519_shared(FAR const uint8_t *secret, FAR const uint8_t *peer,
                       FAR uint8_t *shared);

#endif /* __PNUT_OS_LIB_PNUT_CRYPTO_H */

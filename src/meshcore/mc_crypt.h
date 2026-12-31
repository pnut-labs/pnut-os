/****************************************************************************
 * pnut-os/src/meshcore/mc_crypt.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* MeshCore's cryptography, on libpnut's (pnut/crypto.h): the secret shared
 * with a node, the seal of what only one node, or one channel, may read, a
 * receipt's value, an advert's signature.
 *
 * Every size is in bytes.  A call that can fail returns zero, or a length,
 * or a negated errno value: -EINVAL for a size or a key it cannot take,
 * -E2BIG for no room, -EBADMSG for what its sender did not make.  After an
 * error the output holds nothing to use.
 *
 * Nothing is kept between calls, and nothing allocated.  A secret is the
 * caller's to wipe (pnut_wipe()).
 *
 * mc_crypt_shared(), mc_crypt_sign() and mc_crypt_verify() are slow, and
 * take up to 3.5 KB of stack: on the worker alone.  The others may be
 * called on the loop.
 */

#ifndef __PNUT_OS_MESHCORE_MC_CRYPT_H
#define __PNUT_OS_MESHCORE_MC_CRYPT_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/crypto.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A secret to seal with: a node's, from mc_crypt_shared(), or a channel's,
 * its key of 16 bytes and then 16 zeros (mc_channel.h has it so)
 */

#define MC_CRYPT_SECRET       32

/* What is sealed: its check, then whole blocks.  The most a packet has room
 * for behind its one or two hashes, and what that holds when it is opened.
 */

#define MC_CRYPT_CHECK        2
#define MC_CRYPT_PLAIN_MAX    (11 * PNUT_AES_BLOCK)
#define MC_CRYPT_SEALED_MAX   (MC_CRYPT_CHECK + MC_CRYPT_PLAIN_MAX)

/* A text's inside before its text: the time, then its type and try */

#define MC_CRYPT_TEXT_HEAD    5

/* A receipt's value */

#define MC_CRYPT_RECEIPT      4

/* What an advert says after its signature, at most: MeshCore signs, and
 * reads, no more of it
 */

#define MC_CRYPT_APP_MAX      32

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mc_crypt_shared
 *
 * Description:
 *   The secret shared with a node: the same on both sides, and the same
 *   each time, so it is made once for a node and kept.
 *
 *   Two things are the caller's to look at: whether the key is the owner's
 *   own, which no text is sent to; and whether it begins with 00 or FF,
 *   which MeshCore keeps for itself, so that the owner may not have such a
 *   one.  Both give a secret here.
 *
 * Input Parameters:
 *   secret - The owner's secret key, PNUT_ED25519_SECRET bytes.
 *   peer   - The node's public key, PNUT_ED25519_PUBLIC bytes.
 *   shared - MC_CRYPT_SECRET bytes.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL when the peer's key is none, as a typing error most
 *   often is, or the owner's is none.
 *
 ****************************************************************************/

int mc_crypt_shared(FAR const uint8_t *secret, FAR const uint8_t *peer,
                    FAR uint8_t *shared);

/****************************************************************************
 * Name: mc_crypt_seal
 *
 * Description:
 *   Encrypt a text's inside, or a returned path's, and put its check
 *   before it: what stands in a packet after its hashes.  It is filled up
 *   with zeros to whole blocks, and its length is not sent.
 *
 * Input Parameters:
 *   secret - MC_CRYPT_SECRET bytes.
 *   plain  - It may lie in out.
 *   len    - 1 to MC_CRYPT_PLAIN_MAX.
 *   out    - MC_CRYPT_SEALED_MAX bytes hold any.
 *   size   - Out's.
 *
 * Returned Value:
 *   The length of what is in out; -EINVAL; -E2BIG.
 *
 ****************************************************************************/

int mc_crypt_seal(FAR const uint8_t *secret, FAR const uint8_t *plain,
                  size_t len, FAR uint8_t *out, size_t size);

/****************************************************************************
 * Name: mc_crypt_open
 *
 * Description:
 *   Look at the check, then decrypt.  The packet says by one byte alone
 *   whose it may be, and several nodes or channels can have that byte: each
 *   one's secret is tried, until one opens it and its inside can be read.
 *
 *   The check is of two bytes, so one packet in 65,536 opens with a secret
 *   that is not its own: nothing inside is to be trusted because it opened.
 *   Whoever stops at the first that opens loses such a text: where its
 *   inside makes no sense, the next secret is tried.
 *
 * Input Parameters:
 *   secret - MC_CRYPT_SECRET bytes.
 *   sealed - All that follows the packet's hashes.
 *   len    - Sealed's.
 *   plain  - MC_CRYPT_PLAIN_MAX bytes hold any.  Not sealed itself.
 *   size   - Plain's.
 *
 * Returned Value:
 *   The length of what is in plain, whole blocks: what was sealed, then up
 *   to 15 zeros.  With none of them there is no zero after a text: its
 *   reader keeps to this length.  -EINVAL for a length that nothing sealed
 *   has; -EBADMSG for another's secret, or a packet changed on its way;
 *   -E2BIG.  After an error plain is as it was.
 *
 ****************************************************************************/

int mc_crypt_open(FAR const uint8_t *secret, FAR const uint8_t *sealed,
                  size_t len, FAR uint8_t *plain, size_t size);

/****************************************************************************
 * Name: mc_crypt_receipt
 *
 * Description:
 *   The value that says a text to a node arrived: the node sends it back,
 *   and its sender compares it with its own.  Each try has another, since
 *   the try's number is in it.  Values of zeros are as good as any other.
 *
 * Input Parameters:
 *   plain   - The text's inside, as it is sealed or as it was opened: the
 *             head, the text, and whatever follows the text's first zero,
 *             which does not count.  Not what is shown of it: the bytes as
 *             they came.
 *   len     - Plain's: MC_CRYPT_TEXT_HEAD to MC_CRYPT_PLAIN_MAX.
 *   sender  - The public key of the text's sender, on both sides: never
 *             the one's who sends the receipt.
 *   receipt - MC_CRYPT_RECEIPT bytes.
 *
 * Returned Value:
 *   Zero (OK); -EINVAL.
 *
 ****************************************************************************/

int mc_crypt_receipt(FAR const uint8_t *plain, size_t len,
                     FAR const uint8_t *sender, FAR uint8_t *receipt);

/****************************************************************************
 * Name: mc_crypt_sign, mc_crypt_verify
 *
 * Description:
 *   An advert's signature: of its node's public key, its time and what it
 *   says after the signature.  Verifying is the slowest thing a stranger
 *   can make the provider do: a repeat, or an advert older than the last,
 *   is dropped first.
 *
 *   To verify, all that the packet holds after the signature is given: only
 *   the first MC_CRYPT_APP_MAX bytes of it are signed, and only they are to
 *   be read.
 *
 * Input Parameters:
 *   secret    - The owner's secret key, PNUT_ED25519_SECRET bytes.
 *   pub       - The node's public key, PNUT_ED25519_PUBLIC bytes; to sign,
 *               the owner's own, as the advert carries it.
 *   time      - Seconds since 1970, as in the packet.
 *   app, len  - What follows the signature; to sign, MC_CRYPT_APP_MAX bytes
 *               at most.  NULL and 0 for nothing.
 *   signature - PNUT_ED25519_SIGNATURE bytes.
 *
 * Returned Value:
 *   Zero (OK).  To sign, -EINVAL for a longer app, a secret key that is
 *   none, and a public one that is not the secret's; to verify, -EBADMSG
 *   for a signature that is not this node's, of this advert.
 *
 ****************************************************************************/

int mc_crypt_sign(FAR const uint8_t *secret, FAR const uint8_t *pub,
                  uint32_t time, FAR const uint8_t *app, size_t len,
                  FAR uint8_t *signature);
int mc_crypt_verify(FAR const uint8_t *pub, uint32_t time,
                    FAR const uint8_t *app, size_t len,
                    FAR const uint8_t *signature);

#endif /* __PNUT_OS_MESHCORE_MC_CRYPT_H */

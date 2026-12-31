/****************************************************************************
 * pnut-os/src/meshcore/mc_text.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The inside of MeshCore's texts, once decrypted: to a node (a direct
 * message), and to a channel, whose text starts with its sender's name.
 * Read, written, and made fit to show; and the key that tells one that came
 * already.
 *
 * Nothing is kept, nothing is allocated.  What is read points into the
 * bytes it was read from.
 */

#ifndef __PNUT_OS_MESHCORE_MC_TEXT_H
#define __PNUT_OS_MESHCORE_MC_TEXT_H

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

#define MC_TEXT_HEAD      5       /* Before the text: its time, its type */
#define MC_TEXT_MAX       160     /* A text we send, at most; in a channel,
                                   * our name and ": " with it */
#define MC_TEXT_HEARD     171     /* One that can be heard: a packet full */
#define MC_TEXT_PLAIN     (MC_TEXT_HEAD + MC_TEXT_MAX)
                                  /* The inside of one we send, before its
                                   * padding */
#define MC_TEXT_NAME      31      /* A node's name, on the air */

/* Sizes with the NUL */

#define MC_TEXT_KEY       45      /* mc_text_node_key() */
#define MC_TEXT_SHOWN     256     /* Room for a text, and for a channel's */
#define MC_TEXT_SENDER    65      /* sender, as the mesh layer takes them */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A text, its bytes as they came: with no zero at their end, and not yet
 * fit to show (mc_text_clean()).
 *
 * The receipt and the key against duplicates are made of these bytes.  A
 * receipt covers the first MC_TEXT_HEAD + len bytes of the inside, then the
 * sender's public key.
 */

struct mc_text_s
{
  uint32_t time;                  /* Seconds since 1970, by the sender's
                                   * clock, which may be wrong */
  uint8_t attempt;                /* The try's number, from 0; not told of a
                                   * channel's text, which has one try */
  uint8_t len;                    /* Of text: to MC_TEXT_HEARD, or 0 */
  uint8_t namelen;                /* Of a channel's text: its first bytes,
                                   * the sender's name; 0: unknown */
  uint8_t bodylen;                /* Of body */
  FAR const uint8_t *text;        /* All of it, a channel's name too */
  FAR const uint8_t *body;        /* What the sender wrote: text, without
                                   * the name and ": " */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mc_text_node_read, mc_text_channel_read
 *
 * Description:
 *   A text to a node, or to a channel, from its decrypted bytes, padding and
 *   all.  One to a node passes MeshCore's check first, as on any of its
 *   nodes (mc_utf8_text()); a channel's has none.
 *
 *   A channel's sender is what stands before the first ": ".  Nobody checked
 *   it: whoever has the channel's key writes any name.  One that is empty,
 *   or longer than a node's can be (MC_TEXT_NAME), is none, and all of the
 *   text is its body.
 *
 * Returned Value:
 *   Zero (OK); -ENOTSUP for another kind of text (a command, its answer, a
 *   room's post); -EBADMSG for what is none.  Both are dropped, without a
 *   receipt.
 *
 ****************************************************************************/

int mc_text_node_read(FAR const uint8_t *plain, size_t len,
                      FAR struct mc_text_s *text);
int mc_text_channel_read(FAR const uint8_t *plain, size_t len,
                         FAR struct mc_text_s *text);

/****************************************************************************
 * Name: mc_text_node_write, mc_text_channel_write
 *
 * Description:
 *   The inside of a text of ours, without its padding, in plain: size is
 *   MC_TEXT_PLAIN or more.  A text's tries have one time and one text, and
 *   attempt 0, 1, 2; from 4 on (MeshCore's own nodes go so far) the text
 *   holds 2 bytes less.
 *
 *   In a channel the name goes before the text, as our adverts carry it: a
 *   longer one than MC_TEXT_NAME, or one with ": " in it, is read by others
 *   as mc_text_channel_read() says.
 *
 *   Nothing is cut: the caller tells the owner that the text cannot go.
 *
 * Returned Value:
 *   The length; -EINVAL for a text that is too long, or that MeshCore's
 *   nodes would drop; -E2BIG with no room.
 *
 ****************************************************************************/

int mc_text_node_write(uint32_t time, uint8_t attempt, FAR const char *text,
                       FAR uint8_t *plain, size_t size);
int mc_text_channel_write(uint32_t time, FAR const char *name,
                          FAR const char *text, FAR uint8_t *plain,
                          size_t size);

/****************************************************************************
 * Name: mc_text_clean
 *
 * Description:
 *   Bytes from the air as a text to show, valid UTF-8 with a NUL: each run
 *   of bytes that are no character, or a control character, is one U+FFFD.
 *   In a text of several lines tab and new line stay, and a carriage return
 *   is a new line, one with the new line after it.  In a line, such as a
 *   name, they are control characters as well: the mesh layer refuses a name
 *   with one.
 *
 *   Control characters are those under U+0020 and U+007F to U+009F, and no
 *   others.  The mesh layer's check has to be the same: a stricter one would
 *   drop a text that was put right here.
 *
 *   It may grow: a byte can become three.  What does not fit is cut at a
 *   whole character.  Never the receipt's or the key's: those are made of
 *   the bytes as they came.
 *
 * Input Parameters:
 *   in, len   - The bytes.
 *   lines     - Whether it may have several lines.
 *   out, size - The text, and its room with the NUL, 1 at least.
 *
 * Returned Value:
 *   The text's length.
 *
 ****************************************************************************/

size_t mc_text_clean(FAR const uint8_t *in, size_t len, bool lines,
                     FAR char *out, size_t size);

/****************************************************************************
 * Name: mc_text_node_key, mc_text_channel_key
 *
 * Description:
 *   The key against duplicates, in key, of MC_TEXT_KEY bytes: the same for
 *   every try of a text, another for another sender or channel, second or
 *   text.  Messages keeps the keys, so their form never changes:
 *
 *     d:<the sender's id, 16 digits>:<time, 8>:<SHA-256 of the text, 16>
 *     c:<the channel's id, 16 digits>:<time, 8>:<the same>
 *
 *   in small letters, the time as a number.
 *
 * Input Parameters:
 *   sender  - The sender's public key, PNUT_ED25519_PUBLIC bytes.
 *   channel - The channel's id, as in pnut/mesh.proto: "ch:" and its 16
 *             digits, in small letters.  It goes into the key as it is: the
 *             same digits in capitals would be another channel's.
 *
 ****************************************************************************/

void mc_text_node_key(FAR const uint8_t *sender,
                      FAR const struct mc_text_s *text, FAR char *key);
void mc_text_channel_key(FAR const char *channel,
                         FAR const struct mc_text_s *text, FAR char *key);

#endif /* __PNUT_OS_MESHCORE_MC_TEXT_H */

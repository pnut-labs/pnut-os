/****************************************************************************
 * pnut-os/src/meshcore/mc_packet.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* MeshCore's packets, read and written: the frame, and what each kind of
 * payload has in the clear.
 *
 *   [header 1] [region codes 4, two ways only] [path length 1] [path]
 *   [payload]
 *
 * Nothing is kept, nothing is allocated, and no key is needed.  What is
 * read points into the bytes it was read from, and is good for as long as
 * they are.  A reader answers -EBADMSG for bytes that are not such a thing,
 * and reads none past their end; what it left in its struct then is not to
 * be used.
 *
 * What is encrypted is opened and sealed elsewhere (mc_crypt.h).  Inside is
 * a text (mc_text.h) or a returned path (mc_packet_returned_read()); an
 * advert's data is read by mc_advert.h.
 */

#ifndef __PNUT_OS_MESHCORE_MC_PACKET_H
#define __PNUT_OS_MESHCORE_MC_PACKET_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/crypto.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Sizes, in bytes */

#define MC_PACKET_CODES     4     /* The region codes, both */
#define MC_PACKET_PATH      64    /* A path, at most */
#define MC_PACKET_PAYLOAD   184   /* A payload, at most */
#define MC_PACKET_MAX       (1 + MC_PACKET_CODES + 1 + MC_PACKET_PATH + \
                             MC_PACKET_PAYLOAD)

#define MC_PACKET_ID        8     /* A packet's identity */
#define MC_PACKET_RECEIPT   4     /* Of a receipt, what counts */

/* What is encrypted: a check of 2 bytes, then 1 to 11 blocks of 16 */

#define MC_PACKET_CHECK     2
#define MC_PACKET_BLOCK     PNUT_AES_BLOCK
#define MC_PACKET_PLAIN     176
#define MC_PACKET_SEALED    (MC_PACKET_CHECK + MC_PACKET_PLAIN)

/* An advert's data after its signature, at most */

#define MC_PACKET_APP       32

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The way a packet goes: to everyone, each repeater passing it on once and
 * adding itself to the path; or along the path it carries, each repeater
 * taking itself off, so that none is left where it ends
 */

enum mc_packet_way_e
{
  MC_PACKET_FLOOD_CODES = 0,      /* To everyone, with region codes */
  MC_PACKET_FLOOD,
  MC_PACKET_DIRECT,
  MC_PACKET_DIRECT_CODES
};

/* The payloads we take; every other type is somebody else's */

enum mc_packet_type_e
{
  MC_PACKET_TEXT = 2,             /* To a node */
  MC_PACKET_ACK = 3,              /* A receipt */
  MC_PACKET_ADVERT = 4,
  MC_PACKET_CHANNEL = 5,          /* A text to a channel */
  MC_PACKET_RETURNED = 8,         /* A returned path */
  MC_PACKET_MULTI = 10            /* One of several, today a receipt sent
                                   * twice; we send none */
};

/* What a returned path has after the path */

enum mc_packet_extra_e
{
  MC_PACKET_EXTRA_RESPONSE = 1,   /* Not for us */
  MC_PACKET_EXTRA_RECEIPT = 3,
  MC_PACKET_EXTRA_NONE = 15       /* Random bytes, which only make the
                                   * packet unlike others */
};

/* A frame.
 *
 * pathlen is no length: its low 6 bits count the hops, its top 2 are the
 * size of a repeater's hash less 1 (mc_packet_hops() and the functions
 * beside it).  So a path of no hops may be 0x40 or 0x80 as well as 0.  A
 * route is kept and sent back with this byte as it came.
 */

struct mc_packet_s
{
  uint8_t way;                    /* enum mc_packet_way_e */
  uint8_t type;                   /* enum mc_packet_type_e, or another */
  uint8_t codes[MC_PACKET_CODES]; /* As on the air; zeros for a way without
                                   * them, which does not send them */
  uint8_t pathlen;
  uint8_t len;                    /* The payload's bytes, 1 at least */
  FAR const uint8_t *path;
  FAR const uint8_t *payload;
};

/* A payload that is encrypted: a text to a node, a text to a channel, a
 * returned path.  One byte names each side, so several nodes and channels
 * may fit: only the check tells which one it is.
 */

struct mc_packet_sealed_s
{
  uint8_t to;                     /* The first byte of the receiver's key;
                                   * or the channel's hash */
  uint8_t from;                   /* The first byte of the sender's key; 0
                                   * in a channel, where it is not sent */
  uint8_t len;                    /* Of sealed: MC_PACKET_CHECK and whole
                                   * blocks */
  FAR const uint8_t *sealed;      /* The check, then the blocks */
};

/* An advert's payload */

struct mc_packet_advert_s
{
  uint32_t time;                  /* Seconds since 1970, by its clock */
  uint8_t len;                    /* Of app: 1 to MC_PACKET_APP */
  FAR const uint8_t *key;         /* PNUT_ED25519_PUBLIC bytes: its id */
  FAR const uint8_t *signature;   /* PNUT_ED25519_SIGNATURE bytes */
  FAR const uint8_t *app;         /* mc_advert_read() */
};

/* A returned path, once decrypted: the way to its sender, as our own packet
 * came to them.  It is sent back, and used, as it is, never turned round.
 */

struct mc_packet_returned_s
{
  uint8_t pathlen;                /* As a frame's */
  uint8_t extra;                  /* enum mc_packet_extra_e, or another */
  uint8_t len;                    /* Of bytes.  Read, the padding is in it:
                                   * how many were sent is not told */
  FAR const uint8_t *path;
  FAR const uint8_t *bytes;       /* A receipt's first MC_PACKET_RECEIPT
                                   * count, and are there */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mc_packet_hops, mc_packet_hash_size, mc_packet_path_bytes,
 *       mc_packet_pathlen
 *
 * Description:
 *   A path length byte taken apart: its hops, 0 to 63; the bytes each takes,
 *   1 to 3; and all of them together, or -EINVAL for a byte that no path
 *   has (hashes of 4 bytes, more than MC_PACKET_PATH together).  And one
 *   made: of no hops, for a packet that starts to everyone.  For a size
 *   other than 1 to 3 it is a byte that no path has, and mc_packet_write()
 *   refuses it.
 *
 ****************************************************************************/

uint8_t mc_packet_hops(uint8_t pathlen);
uint8_t mc_packet_hash_size(uint8_t pathlen);
int mc_packet_path_bytes(uint8_t pathlen);
uint8_t mc_packet_pathlen(uint8_t hops, uint8_t size);

/****************************************************************************
 * Name: mc_packet_read
 *
 * Description:
 *   A frame, from a packet as Radio gave it, of any length.  Its payload is
 *   not looked at yet, and may be of a type nobody has given a meaning.
 *
 * Returned Value:
 *   Zero (OK); -EBADMSG for one that is cut short, too long, without a
 *   payload, or of another version of the protocol.
 *
 ****************************************************************************/

int mc_packet_read(FAR const uint8_t *raw, size_t len,
                   FAR struct mc_packet_s *packet);

/****************************************************************************
 * Name: mc_packet_write
 *
 * Description:
 *   A frame, as Radio takes it: MC_PACKET_MAX bytes at most.
 *
 * Returned Value:
 *   Its length; -EINVAL for one that mc_packet_read() would refuse, -E2BIG
 *   with no room for it.
 *
 ****************************************************************************/

int mc_packet_write(FAR const struct mc_packet_s *packet, FAR uint8_t *raw,
                    size_t size);

/* How a packet came:
 *
 *   flooded     by everyone, so its hops are known, and its path is the
 *               sender's route to us; a direct one's hops are not known
 *   on its way  direct, with repeaters still to pass it on.  We overheard
 *               it, and it is not remembered as seen: the last repeater
 *               brings the same packet again.  Of these only a
 *               MC_PACKET_ACK is looked at
 *   shared      an advert that another node passed on, so its signal and
 *               its hops are that node's
 */

bool mc_packet_flooded(FAR const struct mc_packet_s *packet);
bool mc_packet_on_its_way(FAR const struct mc_packet_s *packet);
bool mc_packet_shared(FAR const struct mc_packet_s *packet);

/****************************************************************************
 * Name: mc_packet_id
 *
 * Description:
 *   A packet's identity, which tells a repeat: MC_PACKET_ID bytes, made of
 *   the payload and its type alone.  So it is the same whichever way the
 *   packet came, and for a text sent twice in one second.  Of a payload
 *   longer than MC_PACKET_PAYLOAD, which mc_packet_read() never gives, only
 *   the first bytes count.
 *
 ****************************************************************************/

void mc_packet_id(FAR const struct mc_packet_s *packet, FAR uint8_t *id);

/****************************************************************************
 * Name: mc_packet_whole
 *
 * Description:
 *   Whether the payload is of a type we take, and its length right for it:
 *   the readers below take it then.  Asked before a packet is remembered as
 *   seen.
 *
 ****************************************************************************/

bool mc_packet_whole(FAR const struct mc_packet_s *packet);

/****************************************************************************
 * Name: mc_packet_receipt
 *
 * Description:
 *   A receipt sent alone (MC_PACKET_ACK, or MC_PACKET_MULTI with one): its
 *   MC_PACKET_RECEIPT bytes, or NULL when the packet has none.  Any four
 *   bytes can be one, zeros too.  To write one there is no call: the
 *   payload is the receipt, then the try's number and a random byte, which
 *   make the packet unlike others.
 *
 ****************************************************************************/

FAR const uint8_t *mc_packet_receipt(FAR const struct mc_packet_s *packet);

/****************************************************************************
 * Name: mc_packet_sealed_read, mc_packet_sealed_write
 *
 * Description:
 *   The payload of a MC_PACKET_TEXT, MC_PACKET_CHANNEL or
 *   MC_PACKET_RETURNED.  To write one, sealed may stand in the payload at
 *   its own place already, 2 bytes from its start, or 1 in a channel's.
 *
 * Returned Value:
 *   Read: zero (OK) or -EBADMSG.  Written: the payload's length, -EINVAL
 *   for another type or a length that is not right, or -E2BIG with no room.
 *
 ****************************************************************************/

int mc_packet_sealed_read(FAR const struct mc_packet_s *packet,
                          FAR struct mc_packet_sealed_s *sealed);
int mc_packet_sealed_write(uint8_t type,
                           FAR const struct mc_packet_sealed_s *sealed,
                           FAR uint8_t *payload, size_t size);

/****************************************************************************
 * Name: mc_packet_advert_read, mc_packet_advert_write
 *
 * Description:
 *   The payload of a MC_PACKET_ADVERT.  Nothing is believed of one read
 *   before its signature was checked (mc_crypt.h), which covers the key, the
 *   time and the data.  Of more than MC_PACKET_APP bytes of data only those
 *   are read: they are all that a signature covers.
 *
 * Returned Value:
 *   As mc_packet_sealed_read() and mc_packet_sealed_write().
 *
 ****************************************************************************/

int mc_packet_advert_read(FAR const struct mc_packet_s *packet,
                          FAR struct mc_packet_advert_s *advert);
int mc_packet_advert_write(FAR const struct mc_packet_advert_s *advert,
                           FAR uint8_t *payload, size_t size);

/****************************************************************************
 * Name: mc_packet_returned_read, mc_packet_returned_write
 *
 * Description:
 *   The inside of a MC_PACKET_RETURNED, decrypted, with its padding.  A
 *   path, or a receipt, that would go on past the end is refused whole.  To
 *   write, bytes has a receipt as mc_packet_receipt() says, or, for
 *   MC_PACKET_EXTRA_NONE, four random ones.
 *
 * Returned Value:
 *   Read: zero (OK) or -EBADMSG.  Written: the length, without padding;
 *   -EINVAL for one that would be refused, -E2BIG with no room.
 *
 ****************************************************************************/

int mc_packet_returned_read(FAR const uint8_t *plain, size_t len,
                            FAR struct mc_packet_returned_s *returned);
int mc_packet_returned_write(FAR const struct mc_packet_returned_s *returned,
                             FAR uint8_t *plain, size_t size);

#endif /* __PNUT_OS_MESHCORE_MC_PACKET_H */

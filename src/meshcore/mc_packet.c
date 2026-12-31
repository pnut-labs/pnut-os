/****************************************************************************
 * pnut-os/src/meshcore/mc_packet.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* MeshCore's packets, read and written (mc_packet.h).  Its numbers are
 * little endian.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "mc_packet.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A header: the way, the type and the protocol's version, of which there is
 * only 0 so far
 */

#define PACKET_WAY(header)     ((header) & 0x03)
#define PACKET_TYPE(header)    ((header) >> 2 & 0x0f)
#define PACKET_VERSION(header) ((header) >> 6)

#define PACKET_HOPS            0x3f    /* Of a path length byte */
#define PACKET_HASH_MAX        3       /* A repeater's hash; 4 is reserved */

/* An advert's payload: where its parts are */

#define ADVERT_AT_TIME         PNUT_ED25519_PUBLIC
#define ADVERT_AT_SIGNATURE    (ADVERT_AT_TIME + 4)
#define ADVERT_AT_APP          (ADVERT_AT_SIGNATURE + PNUT_ED25519_SIGNATURE)

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* Whether packets that go this way have region codes */

static bool packet_codes(uint8_t way)
{
  return way == MC_PACKET_FLOOD_CODES || way == MC_PACKET_DIRECT_CODES;
}

/* Where the encrypted part of a payload of this type begins; 0 for a type
 * that has none
 */

static size_t packet_sealed_at(uint8_t type)
{
  switch (type)
    {
      case MC_PACKET_TEXT:
      case MC_PACKET_RETURNED:
        return 2;

      case MC_PACKET_CHANNEL:
        return 1;

      default:
        return 0;
    }
}

/* Whether an encrypted part may be so long: the check and whole blocks */

static bool packet_sealed_len(size_t len)
{
  return len > MC_PACKET_CHECK && len <= MC_PACKET_SEALED &&
         (len - MC_PACKET_CHECK) % MC_PACKET_BLOCK == 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_packet_hops, mc_packet_hash_size, mc_packet_path_bytes,
 *       mc_packet_pathlen
 ****************************************************************************/

uint8_t mc_packet_hops(uint8_t pathlen)
{
  return pathlen & PACKET_HOPS;
}

uint8_t mc_packet_hash_size(uint8_t pathlen)
{
  return (pathlen >> 6) + 1;
}

int mc_packet_path_bytes(uint8_t pathlen)
{
  int size  = mc_packet_hash_size(pathlen);
  int bytes = mc_packet_hops(pathlen) * size;

  return size > PACKET_HASH_MAX || bytes > MC_PACKET_PATH ? -EINVAL : bytes;
}

uint8_t mc_packet_pathlen(uint8_t hops, uint8_t size)
{
  /* The size less 1; for one that no hash has, the bits that are reserved */

  uint8_t bits = size >= 1 && size <= PACKET_HASH_MAX ? size - 1 :
                                                        PACKET_HASH_MAX;

  return (uint8_t)(bits << 6 | (hops & PACKET_HOPS));
}

/****************************************************************************
 * Name: mc_packet_read
 ****************************************************************************/

int mc_packet_read(FAR const uint8_t *raw, size_t len,
                   FAR struct mc_packet_s *packet)
{
  size_t at = 1;
  int path;

  if (len < 1 || PACKET_VERSION(raw[0]) != 0)
    {
      return -EBADMSG;
    }

  memset(packet, 0, sizeof(*packet));
  packet->way  = PACKET_WAY(raw[0]);
  packet->type = PACKET_TYPE(raw[0]);

  if (packet_codes(packet->way))
    {
      if (len < at + MC_PACKET_CODES)
        {
          return -EBADMSG;
        }

      memcpy(packet->codes, &raw[at], MC_PACKET_CODES);
      at += MC_PACKET_CODES;
    }

  if (len <= at)
    {
      return -EBADMSG;
    }

  packet->pathlen = raw[at++];
  packet->path    = &raw[at];
  path            = mc_packet_path_bytes(packet->pathlen);

  /* At least one byte of payload after the path */

  if (path < 0 || len <= at + path || len > at + path + MC_PACKET_PAYLOAD)
    {
      return -EBADMSG;
    }

  packet->payload = &raw[at + path];
  packet->len     = (uint8_t)(len - at - path);
  return OK;
}

/****************************************************************************
 * Name: mc_packet_write
 ****************************************************************************/

int mc_packet_write(FAR const struct mc_packet_s *packet, FAR uint8_t *raw,
                    size_t size)
{
  int path     = mc_packet_path_bytes(packet->pathlen);
  size_t codes = packet_codes(packet->way) ? MC_PACKET_CODES : 0;
  size_t at    = 0;

  if (packet->way > MC_PACKET_DIRECT_CODES || packet->type > 0x0f ||
      path < 0 || packet->len < 1 || packet->len > MC_PACKET_PAYLOAD)
    {
      return -EINVAL;
    }

  if (size < 1 + codes + 1 + path + packet->len)
    {
      return -E2BIG;
    }

  raw[at++] = (uint8_t)(packet->type << 2 | packet->way);
  memcpy(&raw[at], packet->codes, codes);
  at       += codes;
  raw[at++] = packet->pathlen;
  if (path > 0)
    {
      memcpy(&raw[at], packet->path, path);
      at += path;
    }

  memcpy(&raw[at], packet->payload, packet->len);
  return (int)(at + packet->len);
}

/****************************************************************************
 * Name: mc_packet_flooded, mc_packet_on_its_way, mc_packet_shared
 ****************************************************************************/

bool mc_packet_flooded(FAR const struct mc_packet_s *packet)
{
  return packet->way == MC_PACKET_FLOOD ||
         packet->way == MC_PACKET_FLOOD_CODES;
}

bool mc_packet_on_its_way(FAR const struct mc_packet_s *packet)
{
  return !mc_packet_flooded(packet) && mc_packet_hops(packet->pathlen) > 0;
}

bool mc_packet_shared(FAR const struct mc_packet_s *packet)
{
  static const uint8_t none[MC_PACKET_CODES];

  return packet->way == MC_PACKET_DIRECT_CODES &&
         memcmp(packet->codes, none, sizeof(none)) == 0;
}

/****************************************************************************
 * Name: mc_packet_id
 ****************************************************************************/

void mc_packet_id(FAR const struct mc_packet_s *packet, FAR uint8_t *id)
{
  uint8_t bytes[1 + MC_PACKET_PAYLOAD];
  uint8_t hash[PNUT_SHA256_BYTES];
  size_t len = packet->len < MC_PACKET_PAYLOAD ? packet->len :
                                                 MC_PACKET_PAYLOAD;

  bytes[0] = packet->type;
  memcpy(&bytes[1], packet->payload, len);
  pnut_sha256(bytes, 1 + len, hash);
  memcpy(id, hash, MC_PACKET_ID);
}

/****************************************************************************
 * Name: mc_packet_whole
 ****************************************************************************/

bool mc_packet_whole(FAR const struct mc_packet_s *packet)
{
  struct mc_packet_sealed_s sealed;
  struct mc_packet_advert_s advert;

  switch (packet->type)
    {
      case MC_PACKET_TEXT:
      case MC_PACKET_CHANNEL:
      case MC_PACKET_RETURNED:
        return mc_packet_sealed_read(packet, &sealed) == OK;

      case MC_PACKET_ADVERT:
        return mc_packet_advert_read(packet, &advert) == OK;

      default:
        return mc_packet_receipt(packet) != NULL;
    }
}

/****************************************************************************
 * Name: mc_packet_receipt
 ****************************************************************************/

FAR const uint8_t *mc_packet_receipt(FAR const struct mc_packet_s *packet)
{
  if (packet->type == MC_PACKET_ACK && packet->len >= MC_PACKET_RECEIPT)
    {
      return packet->payload;
    }

  /* One of several: a byte with how many are left, and the type of each */

  if (packet->type == MC_PACKET_MULTI &&
      packet->len >= 1 + MC_PACKET_RECEIPT &&
      (packet->payload[0] & 0x0f) == MC_PACKET_ACK)
    {
      return &packet->payload[1];
    }

  return NULL;
}

/****************************************************************************
 * Name: mc_packet_sealed_read
 ****************************************************************************/

int mc_packet_sealed_read(FAR const struct mc_packet_s *packet,
                          FAR struct mc_packet_sealed_s *sealed)
{
  size_t at = packet_sealed_at(packet->type);

  if (at == 0 || packet->len < at || !packet_sealed_len(packet->len - at))
    {
      return -EBADMSG;
    }

  sealed->to     = packet->payload[0];
  sealed->from   = at > 1 ? packet->payload[1] : 0;
  sealed->len    = (uint8_t)(packet->len - at);
  sealed->sealed = &packet->payload[at];
  return OK;
}

/****************************************************************************
 * Name: mc_packet_sealed_write
 ****************************************************************************/

int mc_packet_sealed_write(uint8_t type,
                           FAR const struct mc_packet_sealed_s *sealed,
                           FAR uint8_t *payload, size_t size)
{
  size_t at = packet_sealed_at(type);

  if (at == 0 || !packet_sealed_len(sealed->len))
    {
      return -EINVAL;
    }

  if (size < at + sealed->len)
    {
      return -E2BIG;
    }

  memmove(&payload[at], sealed->sealed, sealed->len);
  payload[0] = sealed->to;
  if (at > 1)
    {
      payload[1] = sealed->from;
    }

  return (int)(at + sealed->len);
}

/****************************************************************************
 * Name: mc_packet_advert_read
 ****************************************************************************/

int mc_packet_advert_read(FAR const struct mc_packet_s *packet,
                          FAR struct mc_packet_advert_s *advert)
{
  FAR const uint8_t *p = packet->payload;
  size_t len;

  if (packet->type != MC_PACKET_ADVERT || packet->len <= ADVERT_AT_APP)
    {
      return -EBADMSG;
    }

  len               = packet->len - ADVERT_AT_APP;
  advert->time      = (uint32_t)p[ADVERT_AT_TIME] |
                      (uint32_t)p[ADVERT_AT_TIME + 1] << 8 |
                      (uint32_t)p[ADVERT_AT_TIME + 2] << 16 |
                      (uint32_t)p[ADVERT_AT_TIME + 3] << 24;
  advert->len       = len > MC_PACKET_APP ? MC_PACKET_APP : (uint8_t)len;
  advert->key       = p;
  advert->signature = &p[ADVERT_AT_SIGNATURE];
  advert->app       = &p[ADVERT_AT_APP];
  return OK;
}

/****************************************************************************
 * Name: mc_packet_advert_write
 ****************************************************************************/

int mc_packet_advert_write(FAR const struct mc_packet_advert_s *advert,
                           FAR uint8_t *payload, size_t size)
{
  if (advert->len < 1 || advert->len > MC_PACKET_APP)
    {
      return -EINVAL;
    }

  if (size < (size_t)ADVERT_AT_APP + advert->len)
    {
      return -E2BIG;
    }

  memcpy(payload, advert->key, PNUT_ED25519_PUBLIC);
  payload[ADVERT_AT_TIME]     = (uint8_t)advert->time;
  payload[ADVERT_AT_TIME + 1] = (uint8_t)(advert->time >> 8);
  payload[ADVERT_AT_TIME + 2] = (uint8_t)(advert->time >> 16);
  payload[ADVERT_AT_TIME + 3] = (uint8_t)(advert->time >> 24);
  memcpy(&payload[ADVERT_AT_SIGNATURE], advert->signature,
         PNUT_ED25519_SIGNATURE);
  memcpy(&payload[ADVERT_AT_APP], advert->app, advert->len);
  return ADVERT_AT_APP + advert->len;
}

/****************************************************************************
 * Name: mc_packet_returned_read
 ****************************************************************************/

int mc_packet_returned_read(FAR const uint8_t *plain, size_t len,
                            FAR struct mc_packet_returned_s *returned)
{
  int path;
  size_t at;

  if (len < 1 || len > MC_PACKET_PLAIN)
    {
      return -EBADMSG;
    }

  path = mc_packet_path_bytes(plain[0]);
  if (path < 0 || len < 1 + (size_t)path + 1)
    {
      return -EBADMSG;
    }

  at                = 1 + path;
  returned->pathlen = plain[0];
  returned->path    = &plain[1];
  returned->extra   = plain[at++] & 0x0f;
  returned->bytes   = &plain[at];
  returned->len     = (uint8_t)(len - at);

  return returned->extra == MC_PACKET_EXTRA_RECEIPT &&
         returned->len < MC_PACKET_RECEIPT ? -EBADMSG : OK;
}

/****************************************************************************
 * Name: mc_packet_returned_write
 ****************************************************************************/

int mc_packet_returned_write(FAR const struct mc_packet_returned_s *returned,
                             FAR uint8_t *plain, size_t size)
{
  int path = mc_packet_path_bytes(returned->pathlen);
  size_t at;

  if (path < 0 || returned->extra > MC_PACKET_EXTRA_NONE ||
      (returned->extra == MC_PACKET_EXTRA_RECEIPT &&
       returned->len < MC_PACKET_RECEIPT) ||
      1 + path + 1 + returned->len > MC_PACKET_PLAIN)
    {
      return -EINVAL;
    }

  if (size < 1 + (size_t)path + 1 + returned->len)
    {
      return -E2BIG;
    }

  plain[0] = returned->pathlen;
  if (path > 0)
    {
      memcpy(&plain[1], returned->path, path);
    }

  /* MeshCore has all 8 bits set where nothing follows */

  at          = 1 + path;
  plain[at++] = returned->extra == MC_PACKET_EXTRA_NONE ? 0xff :
                                                          returned->extra;
  if (returned->len > 0)
    {
      memcpy(&plain[at], returned->bytes, returned->len);
    }

  return (int)(at + returned->len);
}

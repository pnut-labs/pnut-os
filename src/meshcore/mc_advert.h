/****************************************************************************
 * pnut-os/src/meshcore/mc_advert.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What a MeshCore node tells of itself: the data after an advert's
 * signature (mc_packet_advert_read()), read and written; and the name of the
 * owner's node, made from its key.
 */

#ifndef __PNUT_OS_MESHCORE_MC_ADVERT_H
#define __PNUT_OS_MESHCORE_MC_ADVERT_H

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

/* A name, with its NUL, as the mesh layer takes one.  On the air it has 31
 * bytes at most; a broken one grows as it is put right.
 */

#define MC_ADVERT_NAME      41

/* The name made from a key, with its NUL */

#define MC_ADVERT_KEY_NAME  7

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct mc_advert_s
{
  uint8_t kind;                   /* MeshNodeKind (pnut/mesh.proto), whose
                                   * numbers are MeshCore's; read,
                                   * MESH_NODE_UNKNOWN for any other */
  bool position;                  /* lat and lon are there.  Read, not set
                                   * for one that is nowhere on Earth */
  int32_t lat;                    /* Millionths of a degree */
  int32_t lon;
  char name[MC_ADVERT_NAME];      /* Read, one line of valid UTF-8, never
                                   * empty; nobody checked whose it is */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: mc_advert_read
 *
 * Description:
 *   An advert's data, once its signature was found right.  A name with
 *   broken or control characters is put right (mc_text_clean()), and a kind
 *   or a position that cannot be is left out: the node is one all the same.
 *
 * Returned Value:
 *   Zero (OK); -EBADMSG for data cut short, or without a name.
 *
 ****************************************************************************/

int mc_advert_read(FAR const uint8_t *app, size_t len,
                   FAR struct mc_advert_s *advert);

/****************************************************************************
 * Name: mc_advert_write
 *
 * Description:
 *   The data of an advert of ours, MC_PACKET_APP bytes at most.  There is
 *   room for 31 bytes of the name, 23 beside a position: a longer one is cut
 *   at a whole character.
 *
 * Returned Value:
 *   The length; -EINVAL for what mc_advert_read() would leave out or put
 *   right: no kind, or one it does not know; a position nowhere on Earth; no
 *   name, or one with a broken or a control character in any place; -E2BIG
 *   with no room.
 *
 ****************************************************************************/

int mc_advert_write(FAR const struct mc_advert_s *advert, FAR uint8_t *app,
                    size_t size);

/****************************************************************************
 * Name: mc_advert_key_name
 *
 * Description:
 *   A node's name made from its public key, for one that the owner gave
 *   none: "M-" and the key's first four digits in capitals ("M-7F3A").
 *   name has MC_ADVERT_KEY_NAME bytes.
 *
 ****************************************************************************/

void mc_advert_key_name(FAR const uint8_t *key, FAR char *name);

#endif /* __PNUT_OS_MESHCORE_MC_ADVERT_H */

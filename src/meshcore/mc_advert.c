/****************************************************************************
 * pnut-os/src/meshcore/mc_advert.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* What a MeshCore node tells of itself (mc_advert.h):
 *
 *   [flags | kind 1] [latitude 4, longitude 4] [2] [2] [name]
 *
 * the kind in the low 4 bits.  A flag says of each part after it whether it
 * is there, and the name goes to the end, with no zero after it.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "pnut/mesh.pb.h"

#include "mc_advert.h"
#include "mc_packet.h"
#include "mc_text.h"
#include "mc_utf8.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define ADVERT_KIND       0x0f
#define ADVERT_POSITION   0x10
#define ADVERT_LATER1     0x20     /* MeshCore keeps two fields for later: */
#define ADVERT_LATER2     0x40     /* skipped */
#define ADVERT_NAME       0x80

#define ADVERT_LAT_MAX    90000000
#define ADVERT_LON_MAX    180000000

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int32_t advert_get(FAR const uint8_t *p)
{
  return (int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 |
                   (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24);
}

static void advert_put(FAR uint8_t *p, int32_t value)
{
  uint32_t v = (uint32_t)value;

  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

static bool advert_on_earth(int32_t lat, int32_t lon)
{
  return lat >= -ADVERT_LAT_MAX && lat <= ADVERT_LAT_MAX &&
         lon >= -ADVERT_LON_MAX && lon <= ADVERT_LON_MAX;
}

/* Whether a name is one line of valid text, with nothing in it that would be
 * put right where it is heard
 */

static bool advert_name(FAR const char *name)
{
  char clean[MC_ADVERT_NAME];
  size_t len = strnlen(name, MC_ADVERT_NAME);

  return len > 0 &&
         mc_text_clean((FAR const uint8_t *)name, len, false, clean,
                       sizeof(clean)) == len &&
         memcmp(clean, name, len) == 0;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mc_advert_read
 ****************************************************************************/

int mc_advert_read(FAR const uint8_t *app, size_t len,
                   FAR struct mc_advert_s *advert)
{
  FAR const uint8_t *position = NULL;
  size_t at = 1;

  if (len < 1 || (app[0] & ADVERT_NAME) == 0)
    {
      return -EBADMSG;
    }

  if ((app[0] & ADVERT_POSITION) != 0)
    {
      position = &app[at];
      at      += 8;
    }

  at += (app[0] & ADVERT_LATER1) != 0 ? 2 : 0;
  at += (app[0] & ADVERT_LATER2) != 0 ? 2 : 0;
  if (len <= at || app[at] == '\0')
    {
      return -EBADMSG;
    }

  memset(advert, 0, sizeof(*advert));
  advert->kind = app[0] & ADVERT_KIND;
  if (advert->kind > PNUT_MESH_NODE_KIND_MESH_NODE_SENSOR)
    {
      advert->kind = PNUT_MESH_NODE_KIND_MESH_NODE_UNKNOWN;
    }

  if (position != NULL)
    {
      advert->lat = advert_get(position);
      advert->lon = advert_get(position + 4);
      if (advert_on_earth(advert->lat, advert->lon))
        {
          advert->position = true;
        }
      else
        {
          advert->lat = 0;
          advert->lon = 0;
        }
    }

  mc_text_clean(&app[at], strnlen((FAR const char *)&app[at], len - at),
                false, advert->name, sizeof(advert->name));
  return OK;
}

/****************************************************************************
 * Name: mc_advert_write
 ****************************************************************************/

int mc_advert_write(FAR const struct mc_advert_s *advert, FAR uint8_t *app,
                    size_t size)
{
  size_t at = advert->position ? 9 : 1;
  size_t len;

  if (advert->kind < PNUT_MESH_NODE_KIND_MESH_NODE_PERSON ||
      advert->kind > PNUT_MESH_NODE_KIND_MESH_NODE_SENSOR ||
      (advert->position && !advert_on_earth(advert->lat, advert->lon)) ||
      !advert_name(advert->name))
    {
      return -EINVAL;
    }

  len = mc_utf8_prefix(advert->name, MC_PACKET_APP - at);
  if (size < at + len)
    {
      return -E2BIG;
    }

  app[0] = ADVERT_NAME | advert->kind;
  if (advert->position)
    {
      app[0] |= ADVERT_POSITION;
      advert_put(&app[1], advert->lat);
      advert_put(&app[5], advert->lon);
    }

  memcpy(&app[at], advert->name, len);
  return (int)(at + len);
}

/****************************************************************************
 * Name: mc_advert_key_name
 ****************************************************************************/

void mc_advert_key_name(FAR const uint8_t *key, FAR char *name)
{
  snprintf(name, MC_ADVERT_KEY_NAME, "M-%02X%02X", key[0], key[1]);
}

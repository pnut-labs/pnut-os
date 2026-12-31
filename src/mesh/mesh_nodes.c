/****************************************************************************
 * pnut-os/src/mesh/mesh_nodes.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The nodes kept of one mesh, in memory (mesh_nodes.h).
 *
 * Who was heard before whom is told by an order that only counts up, never
 * by a time: the device's clock may be set back.  A node never heard needs
 * an order too, since a screen's pages go by it; it is below every heard
 * one's (NODES_HEARD).  Who was talked with before whom is told by a time,
 * kept in order (nodes_talk_time()).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "mesh_nodes.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NODES_HEARD        0x01000000u  /* The first node heard has the
                                         * order after this one */
#define NODES_ORDER_MAX    0x7fffffffu  /* None that comes from a file is
                                         * higher: one heard each second gets
                                         * there in 67 years */

#define NODES_HOUR_MS      3600000
#define NODES_CHANGED_MS   60000        /* A change waits for others */
#define NODES_APART_MS     600000       /* From one write to the next */

#define NODES_ROWS(page)   (sizeof((page)->nodes) / sizeof((page)->nodes[0]))

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int nodes_place(FAR const struct mesh_nodes_s *nodes,
                       FAR const char *id)
{
  int i;

  for (i = 0; i < nodes->max; i++)
    {
      if (strcmp(nodes->table[i].node.id, id) == 0)
        {
          return i;
        }
    }

  return -ENOENT;
}

static bool nodes_used(FAR const struct mesh_nodes_s *nodes, uint32_t place)
{
  return nodes->table[place].node.id[0] != '\0';
}

/* A time to mark a node with: zero is never */

static int64_t nodes_time(FAR const struct mesh_when_s *when)
{
  return when->clock > 0 ? when->clock : 1;
}

/****************************************************************************
 * Name: nodes_talk_time
 *
 * Description:
 *   The time to mark a node talked with: the clock's, but later than any
 *   there is, since it says who makes room first and the clock may have
 *   been set back.
 *
 ****************************************************************************/

static int64_t nodes_talk_time(FAR const struct mesh_nodes_s *nodes,
                               FAR const struct mesh_when_s *when)
{
  int64_t at = nodes_time(when);
  int64_t talked;
  int i;

  for (i = 0; i < nodes->max; i++)
    {
      talked = nodes->table[i].talked;
      if (talked >= at && talked < INT64_MAX)
        {
          at = talked + 1;
        }
    }

  return at;
}

/* Whether a makes room before b does */

static bool nodes_before(FAR const pnut_mesh_node_record_t *a,
                         FAR const pnut_mesh_node_record_t *b)
{
  if (a->node.contact != b->node.contact)
    {
      return b->node.contact;
    }

  if ((a->talked != 0) != (b->talked != 0))
    {
      return b->talked != 0;
    }

  return a->talked != b->talked ? a->talked < b->talked :
                                  a->node.order < b->node.order;
}

/* The place of the node that makes room next, or -ENOSPC where all are
 * contacts'
 */

static int nodes_next_out(FAR const struct mesh_nodes_s *nodes)
{
  int out = 0;
  int i;

  for (i = 1; i < nodes->max; i++)
    {
      if (nodes_before(&nodes->table[i], &nodes->table[out]))
        {
          out = i;
        }
    }

  return nodes->table[out].node.contact ? -ENOSPC : out;
}

/* Whether an advert alone may push one more node out now */

static bool nodes_may_push(FAR struct mesh_nodes_s *nodes, uint64_t ms)
{
  if (nodes->npushed < MESH_NODES_HOUR)
    {
      nodes->pushed[nodes->npushed++] = ms;
      return true;
    }

  if (ms - nodes->pushed[nodes->oldest] < NODES_HOUR_MS)
    {
      return false;
    }

  nodes->pushed[nodes->oldest] = ms;
  nodes->oldest = (nodes->oldest + 1) % MESH_NODES_HOUR;
  return true;
}

/* The order of a node never heard: after those there are of them */

static uint32_t nodes_never(FAR const struct mesh_nodes_s *nodes)
{
  uint32_t order = 0;
  int i;

  for (i = 0; i < nodes->max; i++)
    {
      if (nodes->table[i].node.order < NODES_HEARD &&
          nodes->table[i].node.order > order)
        {
          order = nodes->table[i].node.order;
        }
    }

  return order + 1;
}

/****************************************************************************
 * Name: nodes_get
 *
 * Description:
 *   A node's place; for one that is not there, a new one, never heard, in a
 *   place that is free or made free.
 *
 * Input Parameters:
 *   advert  - It is there by an advert alone.
 *   changed - Where to add what changed, as MESH_NODES_* bits.
 *
 * Returned Value:
 *   The place; -EINVAL for no id; -ENOSPC.
 *
 ****************************************************************************/

static int nodes_get(FAR struct mesh_nodes_s *nodes, FAR const char *id,
                     bool advert, uint64_t ms, FAR int *changed)
{
  FAR pnut_mesh_node_record_t *r;
  uint32_t order;
  int place;

  if (id[0] == '\0')
    {
      return -EINVAL;
    }

  place = nodes_place(nodes, id);
  if (place >= 0)
    {
      return place;
    }

  if (nodes->count < nodes->max)
    {
      place = nodes_place(nodes, "");
      nodes->count++;
    }
  else
    {
      place = nodes_next_out(nodes);
      if (place < 0 || (advert && !nodes_may_push(nodes, ms)))
        {
          return -ENOSPC;
        }

      *changed |= MESH_NODES_GONE;
    }

  order = nodes_never(nodes);
  r     = &nodes->table[place];
  memset(r, 0, sizeof(*r));
  r->has_node   = true;
  r->node.order = order;
  strlcpy(r->node.id, id, sizeof(r->node.id));
  *changed |= MESH_NODES_NEW;
  return place;
}

/* A record of a node that is there already: pushed out and added again
 * while the file was written, it is there twice.  It is as it was heard
 * later, with the marks of both.
 */

static void nodes_join(FAR pnut_mesh_node_record_t *r,
                       FAR const pnut_mesh_node_record_t *record)
{
  bool contact = r->node.contact || record->node.contact;
  int64_t talked = r->talked > record->talked ? r->talked : record->talked;

  if (record->node.order > r->node.order)
    {
      *r = *record;
    }

  r->node.contact = contact;
  r->talked       = talked;
}

/* What changed is to be written, and since when it waits */

static void nodes_dirty(FAR struct mesh_nodes_s *nodes, int changed,
                        uint64_t ms)
{
  if ((changed & ~MESH_NODES_SIGNAL) != 0 && !nodes->changed)
    {
      nodes->changed    = true;
      nodes->changed_ms = ms;
    }

  if (!nodes->aged)
    {
      nodes->aged    = true;
      nodes->aged_ms = ms;
    }
}

/* What was heard of a node, taken over: what changed */

static int nodes_take(FAR pnut_mesh_node_t *node,
                      FAR const pnut_mesh_provider_heard_request_t *heard)
{
  int changed = 0;

  if (heard->name[0] != '\0' && strcmp(node->name, heard->name) != 0)
    {
      strlcpy(node->name, heard->name, sizeof(node->name));
      changed |= MESH_NODES_CHANGED;
    }

  if (heard->kind != PNUT_MESH_NODE_KIND_MESH_NODE_UNKNOWN &&
      node->kind != heard->kind)
    {
      node->kind = heard->kind;
      changed   |= MESH_NODES_CHANGED;
    }

  if (heard->has_hops && (!node->has_hops || node->hops != heard->hops))
    {
      node->has_hops = true;
      node->hops     = heard->hops;
      changed       |= MESH_NODES_SIGNAL;
    }

  if (heard->has_rssi_dbm &&
      (!node->has_rssi_dbm || node->rssi_dbm != heard->rssi_dbm))
    {
      node->has_rssi_dbm = true;
      node->rssi_dbm     = heard->rssi_dbm;
      changed           |= MESH_NODES_SIGNAL;
    }

  if (heard->has_snr_cdb &&
      (!node->has_snr_cdb || node->snr_cdb != heard->snr_cdb))
    {
      node->has_snr_cdb = true;
      node->snr_cdb     = heard->snr_cdb;
      changed          |= MESH_NODES_SIGNAL;
    }

  return changed;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int mesh_nodes_init(FAR struct mesh_nodes_s *nodes, uint16_t max)
{
  memset(nodes, 0, sizeof(*nodes));
  if (max == 0)
    {
      return -EINVAL;
    }

  nodes->table = calloc(max, sizeof(nodes->table[0]));
  if (nodes->table == NULL)
    {
      return -ENOMEM;
    }

  nodes->max   = max;
  nodes->order = NODES_HEARD;
  return OK;
}

void mesh_nodes_free(FAR struct mesh_nodes_s *nodes)
{
  free(nodes->table);
  memset(nodes, 0, sizeof(*nodes));
}

int mesh_nodes_load(FAR struct mesh_nodes_s *nodes,
                    FAR const pnut_mesh_node_record_t *record)
{
  int place;

  if (!record->has_node || record->node.id[0] == '\0' ||
      record->node.order == 0 || record->node.order > NODES_ORDER_MAX)
    {
      return -EINVAL;
    }

  place = nodes_place(nodes, record->node.id);
  if (place >= 0)
    {
      nodes_join(&nodes->table[place], record);
    }
  else if (nodes->count < nodes->max)
    {
      place = nodes_place(nodes, "");
      nodes->count++;
      nodes->table[place] = *record;
    }
  else
    {
      place = nodes_next_out(nodes);
      if (place < 0 || nodes_before(record, &nodes->table[place]))
        {
          return -ENOSPC;
        }

      nodes->table[place] = *record;
    }

  if (record->node.order > nodes->order)
    {
      nodes->order = record->node.order;
    }

  return OK;
}

int mesh_nodes_heard(FAR struct mesh_nodes_s *nodes,
                     FAR const pnut_mesh_provider_heard_request_t *heard,
                     FAR const struct mesh_when_s *when)
{
  FAR pnut_mesh_node_t *node;
  int changed = 0;
  int place;

  if (heard->key_changed)
    {
      place = heard->id[0] != '\0' ? nodes_place(nodes, heard->id) : -EINVAL;
      if (place < 0 || nodes->table[place].node.key_changed)
        {
          return place < 0 ? place : 0;
        }

      nodes->table[place].node.key_changed = true;
      nodes_dirty(nodes, MESH_NODES_CHANGED, when->ms);
      return MESH_NODES_CHANGED;
    }

  place = nodes_get(nodes, heard->id, true, when->ms, &changed);
  if (place < 0)
    {
      return place;
    }

  node = &nodes->table[place].node;
  if (changed != 0)
    {
      nodes_take(node, heard);
    }
  else
    {
      changed  = nodes_take(node, heard);
      changed |= node->heard == 0 ? MESH_NODES_CHANGED : 0;
    }

  if (heard->announced != 0)
    {
      nodes->table[place].announced = heard->announced;
    }

  node->heard = nodes_time(when);
  node->order = ++nodes->order;
  nodes_dirty(nodes, changed, when->ms);
  return changed;
}

int mesh_nodes_wrote(FAR struct mesh_nodes_s *nodes,
                     FAR const pnut_mesh_provider_heard_request_t *heard,
                     FAR const struct mesh_when_s *when)
{
  int changed = mesh_nodes_talked(nodes, heard->id, when);

  return changed < 0 ? changed :
                       changed | mesh_nodes_heard(nodes, heard, when);
}

int mesh_nodes_talked(FAR struct mesh_nodes_s *nodes, FAR const char *id,
                      FAR const struct mesh_when_s *when)
{
  int changed = 0;
  int place = nodes_get(nodes, id, false, when->ms, &changed);

  if (place < 0)
    {
      return place;
    }

  if (nodes->table[place].talked == 0)
    {
      changed |= MESH_NODES_CHANGED;
    }

  nodes->table[place].talked = nodes_talk_time(nodes, when);
  nodes_dirty(nodes, changed, when->ms);
  return changed;
}

int mesh_nodes_contact(FAR struct mesh_nodes_s *nodes, FAR const char *id,
                       bool contact, FAR const struct mesh_when_s *when)
{
  FAR pnut_mesh_node_record_t *r;
  int changed = 0;
  int place;

  if (contact)
    {
      place = nodes_get(nodes, id, false, when->ms, &changed);
    }
  else
    {
      place = id[0] != '\0' ? nodes_place(nodes, id) : -EINVAL;
      if (place == -ENOENT)
        {
          return 0;
        }
    }

  if (place < 0)
    {
      return place;
    }

  r = &nodes->table[place];
  if (r->node.contact == contact)
    {
      return changed;
    }

  r->node.contact = contact;
  changed        |= MESH_NODES_CHANGED;
  if (!contact && r->node.heard == 0 && r->talked == 0)
    {
      memset(r, 0, sizeof(*r));
      nodes->count--;
      changed |= MESH_NODES_GONE;
    }

  nodes_dirty(nodes, changed, when->ms);
  return changed;
}

int mesh_nodes_contacts(FAR struct mesh_nodes_s *nodes,
                        FAR const char (*ids)[PNUT_NODE_ID_MAX],
                        size_t count, FAR const struct mesh_when_s *when)
{
  FAR pnut_mesh_node_t *node;
  int changed = 0;
  bool contact;
  size_t k;
  int ret;
  int i;

  /* Those that are there first: one no longer among them may leave room, and
   * one that is among them has its mark before another could push it out
   */

  for (i = 0; i < nodes->max; i++)
    {
      node = &nodes->table[i].node;
      for (k = 0; k < count && strcmp(ids[k], node->id) != 0; k++)
        {
        }

      contact = k < count;
      if (nodes_used(nodes, i) && node->contact != contact)
        {
          changed |= mesh_nodes_contact(nodes, node->id, contact, when);
        }
    }

  for (k = 0; k < count; k++)
    {
      ret = mesh_nodes_contact(nodes, ids[k], true, when);
      if (ret > 0)
        {
          changed |= ret;
        }
    }

  return changed;
}

FAR const pnut_mesh_node_record_t *
mesh_nodes_find(FAR const struct mesh_nodes_s *nodes, FAR const char *id)
{
  int place = id[0] != '\0' ? nodes_place(nodes, id) : -EINVAL;

  return place >= 0 ? &nodes->table[place] : NULL;
}

void mesh_nodes_list(FAR const struct mesh_nodes_s *nodes, uint32_t after,
                     FAR pnut_mesh_nodes_t *out)
{
  uint16_t rows[NODES_ROWS(out)];
  uint32_t order;
  size_t n = 0;
  size_t k;
  int i;

  memset(out, 0, sizeof(*out));
  out->count = nodes->count;

  for (i = 0; i < nodes->max; i++)
    {
      order = nodes->table[i].node.order;
      if (!nodes_used(nodes, i) || (after != 0 && order >= after))
        {
          continue;
        }

      /* Its row among those found so far, the highest order first */

      for (k = n; k > 0 && nodes->table[rows[k - 1]].node.order < order; k--)
        {
          if (k < NODES_ROWS(out))
            {
              rows[k] = rows[k - 1];
            }
        }

      if (n < NODES_ROWS(out))
        {
          n++;
        }
      else
        {
          out->more = true;
        }

      if (k < NODES_ROWS(out))
        {
          rows[k] = (uint16_t)i;
        }
    }

  for (k = 0; k < n; k++)
    {
      out->nodes[k] = nodes->table[rows[k]].node;
    }

  out->nodes_count = (pb_size_t)n;
}

void mesh_nodes_known(FAR const struct mesh_nodes_s *nodes, uint32_t from,
                      FAR pnut_mesh_provider_known_nodes_t *out)
{
  FAR pnut_mesh_provider_known_node_t *known;
  FAR const pnut_mesh_node_record_t *r;
  uint32_t i;

  memset(out, 0, sizeof(*out));
  for (i = from; i < nodes->max; i++)
    {
      if (!nodes_used(nodes, i))
        {
          continue;
        }

      if (out->nodes_count == NODES_ROWS(out))
        {
          out->next = i;
          return;
        }

      r     = &nodes->table[i];
      known = &out->nodes[out->nodes_count++];
      strlcpy(known->id, r->node.id, sizeof(known->id));
      known->kind      = r->node.kind;
      known->announced = r->announced;
      known->kept      = r->node.contact || r->talked != 0;
    }
}

size_t mesh_nodes_records(FAR const struct mesh_nodes_s *nodes,
                          FAR uint32_t *place,
                          FAR pnut_mesh_node_record_t *records, size_t max)
{
  size_t n = 0;

  for (; *place < nodes->max && n < max; (*place)++)
    {
      if (nodes_used(nodes, *place))
        {
          records[n++] = nodes->table[*place];
        }
    }

  return n;
}

uint32_t mesh_nodes_count_heard(FAR const struct mesh_nodes_s *nodes)
{
  FAR const pnut_mesh_node_t *node;
  uint32_t n = nodes->count;
  int i;

  for (i = 0; i < nodes->max; i++)
    {
      node = &nodes->table[i].node;
      n   -= node->contact && node->heard == 0;
    }

  return n;
}

int32_t mesh_nodes_due(FAR const struct mesh_nodes_s *nodes, uint64_t ms)
{
  uint64_t at = UINT64_MAX;
  uint64_t t;

  if (nodes->changed)
    {
      at = nodes->changed_ms + NODES_CHANGED_MS;
      t  = nodes->saved_ms + NODES_APART_MS;
      at = nodes->saved && t > at ? t : at;
    }

  if (nodes->aged)
    {
      t  = nodes->aged_ms + NODES_HOUR_MS;
      at = t < at ? t : at;
    }

  if (at == UINT64_MAX)
    {
      return -1;
    }

  return at > ms ? (int32_t)(at - ms) : 0;
}

void mesh_nodes_saving(FAR struct mesh_nodes_s *nodes, uint64_t ms)
{
  nodes->changed  = false;
  nodes->aged     = false;
  nodes->saved    = true;
  nodes->saved_ms = ms;
}

void mesh_nodes_unsaved(FAR struct mesh_nodes_s *nodes, uint64_t ms)
{
  nodes_dirty(nodes, MESH_NODES_CHANGED, ms);
}

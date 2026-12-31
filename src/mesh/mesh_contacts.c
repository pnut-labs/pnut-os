/****************************************************************************
 * pnut-os/src/mesh/mesh_contacts.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The contacts' nodes (mesh_contacts.h).
 *
 * A change says that something changed, never what (RFC 0005), so all of
 * them are read each time: Contacts' list of those with a node, page after
 * page, and each contact of a page, one call after another.  What came of it
 * is compared with what was given last, since most changes are of a name or
 * a number.
 *
 * A contact changed while they are read: they are read once more.  Until a
 * whole reading is done nothing is given, since a node that is not in it
 * loses its mark.  With a contact that cannot be read none is whole: a few
 * are tried, for a flash that failed, and then one is given without it, for
 * a file that is damaged.  From then on it is not waited for again, unless
 * more of them cannot be read than were.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#include "mesh_contacts.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CONTACTS_TIMEOUT  10000   /* Contacts may be reading its store */
#define CONTACTS_TRIES    5       /* Readings without a contact */
#define CONTACTS_ROOM     16      /* Ids that a list grows by */

/****************************************************************************
 * Private Function Prototypes
 ****************************************************************************/

static void contacts_later(FAR struct mesh_contacts_s *c, uint32_t ms);
static void contacts_next(FAR struct mesh_contacts_s *c);

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void contacts_free(FAR struct mesh_contacts_ids_s *list)
{
  free(list->ids);
  memset(list, 0, sizeof(*list));
}

/****************************************************************************
 * Name: contacts_add
 *
 * Description:
 *   A node's id into a list, unless it is there: two contacts may have the
 *   same.
 *
 ****************************************************************************/

static int contacts_add(FAR struct mesh_contacts_ids_s *list,
                        FAR const char *id, uint16_t max)
{
  FAR void *ids;
  int i;

  for (i = 0; i < list->count; i++)
    {
      if (strcmp(list->ids[i], id) == 0)
        {
          return 0;
        }
    }

  if (list->count >= max)
    {
      return 0;
    }

  if (list->count == list->room)
    {
      ids = realloc(list->ids, (size_t)(list->room + CONTACTS_ROOM) *
                               sizeof(list->ids[0]));
      if (ids == NULL)
        {
          return -ENOMEM;
        }

      list->ids   = ids;
      list->room += CONTACTS_ROOM;
    }

  strlcpy(list->ids[list->count++], id, sizeof(list->ids[0]));
  return 0;
}

static int contacts_order(FAR const void *a, FAR const void *b)
{
  return strcmp(a, b);
}

static bool contacts_same(FAR const struct mesh_contacts_ids_s *a,
                          FAR const struct mesh_contacts_ids_s *b)
{
  int i;

  for (i = 0; i < a->count && i < b->count; i++)
    {
      if (strcmp(a->ids[i], b->ids[i]) != 0)
        {
          return false;
        }
    }

  return a->count == b->count;
}

/****************************************************************************
 * Name: contacts_drop
 *
 * Description:
 *   A reading ends; what it found so far goes.
 *
 ****************************************************************************/

static void contacts_drop(FAR struct mesh_contacts_s *c)
{
  int i;

  c->reading = false;
  for (i = 0; i < c->nmeshes; i++)
    {
      contacts_free(&c->meshes[i].next);
    }
}

/****************************************************************************
 * Name: contacts_failed
 *
 * Description:
 *   Contacts gave no answer, or not every contact, or no memory is left:
 *   all of it again, later each time.
 *
 ****************************************************************************/

static void contacts_failed(FAR struct mesh_contacts_s *c, int why)
{
  uint32_t ms = c->wait;

  contacts_drop(c);
  pnut_log(c->module, c->failing ? PNUT_LOG_DEBUG : PNUT_LOG_WARNING,
           "Contacts' nodes not read: %d; again in %" PRIu32 " ms", why, ms);
  c->failing = true;
  c->wait    = ms < MESH_CONTACTS_WAIT_MAX / 2 ? 2 * ms :
                                                 MESH_CONTACTS_WAIT_MAX;
  contacts_later(c, ms);
}

/****************************************************************************
 * Name: contacts_give
 *
 * Description:
 *   All were read: each mesh is given those on it, if they are others than
 *   before.
 *
 ****************************************************************************/

static void contacts_give(FAR struct mesh_contacts_s *c)
{
  FAR struct mesh_contacts_mesh_s *m;
  int n = c->nmeshes;             /* One named from inside is not read yet */
  int i;

  if (c->missing > c->without)
    {
      pnut_log(c->module, PNUT_LOG_WARNING,
               "Contacts' nodes without those that cannot be read: %u",
               (unsigned)c->missing);
    }

  c->reading = false;
  c->failing = false;
  c->without = c->missing;
  c->tries   = 0;
  c->wait    = c->config.retry;
  for (i = 0; i < n && i < c->nmeshes; i++)
    {
      m = &c->meshes[i];
      if (m->next.count > 0)
        {
          qsort(m->next.ids, m->next.count, sizeof(m->next.ids[0]),
                contacts_order);
        }

      if (m->given && contacts_same(&m->next, &m->last))
        {
          contacts_free(&m->next);
          continue;
        }

      contacts_free(&m->last);
      m->last  = m->next;
      m->given = true;
      memset(&m->next, 0, sizeof(m->next));
      pnut_log(c->module, PNUT_LOG_INFO, "%s: %u nodes of contacts",
               m->mesh, (unsigned)m->last.count);
      c->config.nodes(c->config.arg, m->mesh,
                      (FAR const char (*)[PNUT_NODE_ID_MAX])m->last.ids,
                      m->last.count);
    }
}

/****************************************************************************
 * Name: contacts_stale
 *
 * Description:
 *   Whether a contact changed while they are read: then from the beginning.
 *
 ****************************************************************************/

static bool contacts_stale(FAR struct mesh_contacts_s *c)
{
  if (!c->again)
    {
      return false;
    }

  contacts_drop(c);
  contacts_later(c, c->config.settle);
  return true;
}

/****************************************************************************
 * Name: contacts_got, contacts_listed
 ****************************************************************************/

static void contacts_got(FAR struct pnut_contacts_client_s *client,
                         int status, FAR const pnut_contacts_contact_t *out,
                         FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mesh_contacts_s *c = arg;
  char id[PNUT_NODE_ID_MAX];
  int ret = 0;
  int i;
  int k;

  if (contacts_stale(c))
    {
      return;
    }

  if (status == PNUT_STATUS_BUSY || status == PNUT_STATUS_UNAVAILABLE ||
      status == PNUT_STATUS_TIMEOUT || status == PNUT_STATUS_DENIED)
    {
      contacts_failed(c, status);
      return;
    }

  /* Not found: deleted since the page.  Any other: its file is damaged, or
   * the flash fails, which is no reason to go without the other contacts'.
   */

  if (out == NULL && status != PNUT_STATUS_NOTFOUND)
    {
      c->missing++;
    }

  for (i = 0; out != NULL && i < out->nodes_count; i++)
    {
      for (k = 0; k < c->nmeshes; k++)
        {
          if (strcmp(c->meshes[k].mesh, out->nodes[i].mesh) == 0 &&
              pnut_node_id(out->nodes[i].mesh, out->nodes[i].id, id,
                           sizeof(id)) == 0 && ret == 0)
            {
              ret = contacts_add(&c->meshes[k].next, id, c->config.max);
            }
        }
    }

  if (ret < 0)
    {
      contacts_failed(c, ret);
      return;
    }

  contacts_next(c);
}

static void contacts_listed(FAR struct pnut_contacts_client_s *client,
                            int status, FAR const pnut_contacts_page_t *out,
                            FAR const pnut_error_t *err, FAR void *arg)
{
  FAR struct mesh_contacts_s *c = arg;
  int i;

  if (contacts_stale(c))
    {
      return;
    }

  if (status != PNUT_STATUS_OK || out == NULL)
    {
      contacts_failed(c, status);
      return;
    }

  c->row   = 0;
  c->nrows = (uint8_t)out->rows_count;
  c->more  = out->more && out->rows_count > 0;
  for (i = 0; i < c->nrows; i++)
    {
      c->rows[i] = out->rows[i].id;
    }

  if (c->nrows > 0)
    {
      c->page.after           = out->rows[c->nrows - 1].id;
      c->page.after_favourite = out->rows[c->nrows - 1].favourite;
      strlcpy(c->page.after_name, out->rows[c->nrows - 1].name,
              sizeof(c->page.after_name));
    }

  contacts_next(c);
}

/****************************************************************************
 * Name: contacts_next
 *
 * Description:
 *   The reading goes on: the page's next contact, or the next page.
 *
 ****************************************************************************/

static void contacts_next(FAR struct mesh_contacts_s *c)
{
  pnut_contacts_get_request_t get;
  int ret;

  if (c->row < c->nrows)
    {
      memset(&get, 0, sizeof(get));
      get.id = c->rows[c->row++];
      ret = pnut_contacts_get(&c->client, &get, CONTACTS_TIMEOUT,
                              contacts_got, c);
    }
  else if (c->more)
    {
      ret = pnut_contacts_list(&c->client, &c->page, CONTACTS_TIMEOUT,
                               contacts_listed, c);
    }
  else if (c->missing > c->without && ++c->tries < CONTACTS_TRIES)
    {
      ret = -EIO;
    }
  else
    {
      contacts_give(c);
      return;
    }

  if (ret < 0)
    {
      contacts_failed(c, ret);
    }
}

/****************************************************************************
 * Name: contacts_begin, contacts_later, contacts_changed
 *
 * Description:
 *   Read them all; in ms from now, whatever was planned; because something
 *   changed.
 *
 ****************************************************************************/

static void contacts_begin(FAR struct pnut_loop_s *loop,
                           FAR struct pnut_timer_s *timer, FAR void *arg)
{
  FAR struct mesh_contacts_s *c = arg;

  c->timer = NULL;
  if (!c->connected || c->nmeshes == 0)
    {
      return;                     /* Its connection, or a mesh, begins it */
    }

  c->reading = true;
  c->again   = false;
  c->missing = 0;
  c->row     = 0;
  c->nrows   = 0;
  c->more    = true;
  memset(&c->page, 0, sizeof(c->page));
  c->page.nodes = true;
  contacts_next(c);
}

static void contacts_later(FAR struct mesh_contacts_s *c, uint32_t ms)
{
  int ret;

  if (c->timer != NULL)
    {
      pnut_timer_cancel(c->module->loop, c->timer);
    }

  ret = pnut_timer_start(c->module->loop, ms, 0, contacts_begin, c,
                         &c->timer);
  if (ret < 0)
    {
      c->timer = NULL;
      pnut_log(c->module, PNUT_LOG_ERROR,
               "No timer for Contacts' nodes: %d", ret);
    }
}

static void contacts_changed(FAR struct mesh_contacts_s *c)
{
  if (c->reading)
    {
      c->again = true;
      return;
    }

  contacts_later(c, c->config.settle);
}

/****************************************************************************
 * Name: contacts_topic, contacts_state
 ****************************************************************************/

static void contacts_topic(FAR struct pnut_contacts_change_reader_s *reader,
                           FAR const pnut_contacts_change_t *msg,
                           FAR void *arg)
{
  FAR struct mesh_contacts_s *c = arg;

  /* The count begins with 1, so the first word is a change too */

  if (msg->contacts != c->seq)
    {
      c->seq = msg->contacts;
      contacts_changed(c);
    }
}

static void contacts_state(FAR struct pnut_contacts_client_s *client,
                           bool connected, FAR void *arg)
{
  FAR struct mesh_contacts_s *c = arg;

  c->connected = connected;
  if (connected)
    {
      c->wait = c->config.retry;
      contacts_changed(c);        /* What changed meanwhile nobody says */
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/****************************************************************************
 * Name: mesh_contacts_start, mesh_contacts_stop
 ****************************************************************************/

int mesh_contacts_start(FAR struct mesh_contacts_s *contacts,
                        FAR struct pnut_module_s *module,
                        FAR const struct mesh_contacts_config_s *config)
{
  int ret;

  memset(contacts, 0, sizeof(*contacts));
  contacts->module = module;
  contacts->config = *config;
  if (config->settle == 0)
    {
      contacts->config.settle = MESH_CONTACTS_SETTLE;
    }

  if (config->retry == 0)
    {
      contacts->config.retry = MESH_CONTACTS_RETRY;
    }

  contacts->wait = contacts->config.retry;
  ret = pnut_contacts_connect(module->loop, config->service, contacts_state,
                              contacts, &contacts->client);
  if (ret < 0)
    {
      return ret;
    }

  contacts->started = true;
  ret = pnut_contacts_change_subscribe(module->loop, contacts_topic,
                                       contacts, &contacts->changes);
  if (ret < 0)
    {
      pnut_log(module, PNUT_LOG_WARNING,
               "No topic contacts: %d; a change is seen at a start alone",
               ret);
    }

  contacts->subscribed = ret >= 0;
  return 0;
}

void mesh_contacts_stop(FAR struct mesh_contacts_s *contacts)
{
  int i;

  if (!contacts->started)
    {
      return;
    }

  contacts->started = false;
  if (contacts->timer != NULL)
    {
      pnut_timer_cancel(contacts->module->loop, contacts->timer);
      contacts->timer = NULL;
    }

  if (contacts->subscribed)
    {
      pnut_contacts_change_unsubscribe(&contacts->changes);
      contacts->subscribed = false;
    }

  pnut_contacts_disconnect(&contacts->client);
  contacts_drop(contacts);
  for (i = 0; i < contacts->nmeshes; i++)
    {
      contacts_free(&contacts->meshes[i].last);
    }

  contacts->nmeshes = 0;
}

/****************************************************************************
 * Name: mesh_contacts_mesh
 ****************************************************************************/

int mesh_contacts_mesh(FAR struct mesh_contacts_s *contacts,
                       FAR const char *mesh)
{
  FAR struct mesh_contacts_mesh_s *m;
  int i;

  if (!contacts->started)
    {
      return -EAGAIN;
    }

  if (mesh[0] == '\0' || strlen(mesh) >= sizeof(m->mesh))
    {
      return -EINVAL;
    }

  for (i = 0; i < contacts->nmeshes; i++)
    {
      if (strcmp(contacts->meshes[i].mesh, mesh) == 0)
        {
          break;
        }
    }

  if (i == MESH_CONTACTS_MESHES)
    {
      return -ENOSPC;
    }

  m = &contacts->meshes[i];
  if (i == contacts->nmeshes)
    {
      strlcpy(m->mesh, mesh, sizeof(m->mesh));
      contacts->nmeshes++;
    }

  m->given = false;
  contacts_changed(contacts);
  return 0;
}


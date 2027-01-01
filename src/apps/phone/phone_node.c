/****************************************************************************
 * pnut-os/src/apps/phone/phone_node.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A contact's LoRa nodes (RFC 0038), behind Edit's node rows: a node's key,
 * typed or changed, or a link to it; and the keys a contact has, whole, to
 * compare with another phone's.  The two pages are Messages' too
 * (../common/nodepage.h); here is what this app does with them: which node
 * of the contact it is, what is typed read back, and where Next goes.
 *
 * A node added here is MeshCore's, the one mesh whose ids have a form yet
 * (RFC 0039); one of another mesh is shown, changed and removed as its id
 * is written.  Ids are never logged.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#include "phoneapp.h"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The mesh of the node typed: that of the one changed, or MeshCore */

static FAR const char *phone_node_mesh(FAR const struct phoneapp_s *d)
{
  return d->node < d->edit.nodes_count ? d->edit.nodes[d->node].mesh :
                                         PNUT_NODE_MESHCORE;
}

/* What is typed changed: the line, and Next, as they are now; behind, once
 * the page is shown again
 */

static void phone_node_follow(FAR struct phoneapp_s *d)
{
  while (!d->hidden && nodepage_follow(&d->node_page, &d->update))
    {
      phoneapp_change(d);
    }
}

/* Next: the node into the contact being edited, in the place of the one
 * changed, or as one more, and Edit again.  One the contact has already is
 * not put twice.  A key not whole after all (Next pressed as it was typed
 * into): the page again, its line saying so.
 */

static void phone_node_next(FAR struct phoneapp_s *d)
{
  FAR pnut_contacts_contact_t *c = &d->edit;
  pnut_contacts_node_t typed;
  bool change = d->node < c->nodes_count;
  int i;

  memset(&typed, 0, sizeof(typed));
  strlcpy(typed.mesh, phone_node_mesh(d), sizeof(typed.mesh));
  if (pnut_node_typed(typed.mesh, d->node_page.text, typed.id,
                      sizeof(typed.id), NULL) < 0)
    {
      phoneapp_go(d, PHONEAPP_NODE);
      return;
    }

  for (i = 0; i < c->nodes_count; i++)
    {
      if (strcmp(c->nodes[i].mesh, typed.mesh) == 0 &&
          strcmp(c->nodes[i].id, typed.id) == 0)
        {
          break;
        }
    }

  if (i == c->nodes_count && (change || i < PHONEAPP_NODES))
    {
      i = change ? d->node : c->nodes_count++;
      c->nodes[i] = typed;
      d->changed  = true;
    }
  else if (change && i != d->node)
    {
      phoneapp_node_remove(c, d->node);     /* Changed into another it has */
      d->changed = true;
      i -= d->node < i ? 1 : 0;
    }

  d->edit_focus = PHONEAPP_ROW_NODE + i;
  phoneapp_go(d, PHONEAPP_EDIT);
}

/* What the owner typed, read back: followed, or, by Next, taken.  Read for
 * a page left since: dropped.  A text too long for any key or link leaves
 * the one before it.
 */

static void phone_node_read(FAR struct edtext_s *ed, int status,
                            FAR const pnut_ui_edited_t *ev,
                            FAR const char *text, size_t len)
{
  FAR struct phoneapp_s *d = ed->arg;

  if (d->screen != PHONEAPP_NODE || d->leaving)
    {
      return;
    }

  if (status != PNUT_STATUS_OK)
    {
      if (status != PNUT_STATUS_NOTFOUND)
        {
          phoneapp_log(d, PNUT_LOG_WARNING, "text not read", status);
        }

      if (ev->why == PNUT_UI_EDITED_WHY_DONE)
        {
          phoneapp_go(d, PHONEAPP_NODE);    /* Next is answered by a Show */
        }

      return;
    }

  memcpy(d->node_page.text, text, len + 1);
  d->node_page.cursor = ev->cursor;
  if (ev->why == PNUT_UI_EDITED_WHY_DONE)
    {
      phone_node_next(d);
    }
  else
    {
      phone_node_follow(d);
    }
}

/* An Editor's text written down: a page asked for meanwhile, now */

static void phone_node_written(FAR struct edtext_s *ed, int status)
{
  FAR struct phoneapp_s *d = ed->arg;

  if (status != PNUT_STATUS_OK)
    {
      phoneapp_log(d, PNUT_LOG_WARNING, "text not written", status);
    }

  if (d->text_owed && !d->leaving &&
      (d->screen == PHONEAPP_NODE || d->screen == PHONEAPP_KEY))
    {
      phoneapp_go(d, d->screen);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void phoneapp_node_init(FAR struct phoneapp_s *d)
{
  edtext_init(&d->ed, &d->ui, d->node_page.up, sizeof(d->node_page.up),
              phone_node_written, phone_node_read, d);
}

void phoneapp_node_remove(FAR pnut_contacts_contact_t *c, int i)
{
  memmove(&c->nodes[i], &c->nodes[i + 1],
          (c->nodes_count - i - 1) * sizeof(c->nodes[0]));
  c->nodes_count--;
}

/* The page opened from Edit: on the node of that index, its key in it, to
 * change; or, past the contact's nodes, to add one
 */

void phoneapp_node_open(FAR struct phoneapp_s *d, int i)
{
  d->node = i;
  nodepage_start(&d->node_page, phone_node_mesh(d),
                 i < d->edit.nodes_count ? d->edit.nodes[i].id : NULL);
  phoneapp_go(d, PHONEAPP_NODE);
}

void phoneapp_build_node(FAR struct phoneapp_s *d)
{
  nodepage_build(&d->node_page, phone_node_mesh(d),
                 d->node < d->edit.nodes_count, PHONEAPP_NODE, &d->show);
}

/* The page's text sent up: read back */

void phoneapp_node_edited(FAR struct phoneapp_s *d,
                          FAR const pnut_ui_edited_t *ev)
{
  edtext_edited(&d->ed, ev);
}

/* The keys of the contact on the screen */

void phoneapp_build_key(FAR struct phoneapp_s *d)
{
  nodepage_build_keys(&d->node_page, d->contact.nodes,
                      d->contact.nodes_count, PHONEAPP_KEY, &d->show);
}

/* Either page shown, its text written after it; while the one before is
 * still being written, once it is
 */

void phoneapp_text_go(FAR struct phoneapp_s *d, uint8_t screen)
{
  int ret;

  d->screen    = screen;
  d->text_owed = false;
  if (screen == PHONEAPP_KEY)
    {
      phoneapp_build_key(d);
    }
  else
    {
      phoneapp_build_node(d);
    }

  ret = edtext_show(&d->ed, &d->show, d->node_page.text,
                    strlen(d->node_page.text));
  if (ret == -EBUSY)
    {
      d->text_owed = true;
    }
  else if (ret < 0)
    {
      phoneapp_log(d, PNUT_LOG_WARNING, "show", ret);
    }

  phoneapp_place(d);
}

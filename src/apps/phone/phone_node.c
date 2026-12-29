/****************************************************************************
 * pnut-os/src/apps/phone/phone_node.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A contact's LoRa nodes (RFC 0038), behind Edit's node rows: a node's key,
 * typed or changed, or a link to it, in an Editor (the mesh mockups' 4a and
 * 4b), whose line counts the digits as they come and whose Next comes with
 * a whole key; and the keys a contact has, whole, to compare with another
 * phone's.  What an id looks like, and what a link holds, is pnut/node.h's.
 *
 * A node added here is MeshCore's, the one mesh whose ids have a form yet
 * (RFC 0039); one of another mesh is shown, changed and removed as its id
 * is written.  Ids are never logged.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <pnut/log.h>
#include <pnut/msg.h>

#include "phoneapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A whole key's lines: half the digits a line of the screen can hold, so
 * that each line is as long as the next
 */

#define PHONE_KEY_LINE  20        /* 16 digits in fours, and a space */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The mesh of the node typed: that of the one changed, or MeshCore */

static FAR const char *phone_node_mesh(FAR const struct phoneapp_s *d)
{
  return d->node < d->edit.nodes_count ? d->edit.nodes[d->node].mesh :
                                         PNUT_NODE_MESHCORE;
}

/* The line under what is typed, and whether it is a whole id: the digits so
 * far, what is wrong with it, or that writing needs the other side too (a
 * MeshCore node drops what comes from a key it does not know)
 */

static bool phone_node_line(FAR const struct phoneapp_s *d, FAR char *out,
                            size_t size)
{
  struct pnut_node_typed_s t;
  char id[PNUT_NODE_ID_MAX];
  int ret;

  ret = pnut_node_typed(phone_node_mesh(d), d->node_text, id, sizeof(id),
                        &t);
  if (t.whole == 0)
    {
      out[0] = '\0';              /* Another mesh's: any text */
    }
  else if (ret == 0)
    {
      strlcpy(out, _("Whole key \xc2\xb7 they need yours too"), size);
    }
  else if (t.link)
    {
      snprintf(out, size,
               _("Not a whole link: its key has %u digits, not %u"),
               t.digits, t.whole);
    }
  else if (t.wrong)
    {
      strlcpy(out, _("Not a key: only 0\xe2\x80\x93" "9 and "
                     "A\xe2\x80\x93" "F"), size);
    }
  else if (t.digits > t.whole)
    {
      snprintf(out, size, _("Key has %u digits, not %u"), t.digits,
               t.whole);
    }
  else
    {
      snprintf(out, size,
               _("%u of %u digits \xc2\xb7 or a meshcore:// link"),
               t.digits, t.whole);
    }

  return ret == 0;
}

/* What is typed changed: the line, and Next, as they are now; behind, once
 * the page is shown again
 */

static void phone_node_follow(FAR struct phoneapp_s *d)
{
  char line[sizeof(d->node_line)];
  bool whole;

  if (d->hidden)
    {
      return;
    }

  whole = phone_node_line(d, line, sizeof(line));
  if (strcmp(line, d->node_line) != 0)
    {
      strlcpy(d->node_line, line, sizeof(d->node_line));
      memset(&d->update, 0, sizeof(d->update));
      d->update.screen = PHONEAPP_NODE;
      d->update.which_change = PNUT_UI_UPDATE_REQUEST_LINE_TAG;
      strlcpy(d->update.change.line, line, sizeof(d->update.change.line));
      phoneapp_change(d);
    }

  if (whole != d->node_whole)
    {
      d->node_whole = whole;
      memset(&d->update, 0, sizeof(d->update));
      d->update.screen = PHONEAPP_NODE;
      d->update.which_change = PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG;
      strlcpy(d->update.change.middle.label, _("Next"),
              sizeof(d->update.change.middle.label));
      d->update.change.middle.off = !whole;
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
  if (pnut_node_typed(typed.mesh, d->node_text, typed.id, sizeof(typed.id),
                      NULL) < 0)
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

  memcpy(d->node_text, text, len + 1);
  d->node_cursor = ev->cursor;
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
  edtext_init(&d->ed, &d->ui, d->node_up, sizeof(d->node_up),
              phone_node_written, phone_node_read, d);
}

size_t phoneapp_node_label(FAR const char *mesh, FAR char *out, size_t size)
{
  FAR const char *name = pnut_node_mesh(mesh);

  if (name == NULL)
    {
      return strlcpy(out, _("LoRa node"), size);
    }

  snprintf(out, size, _("%s node"), name);
  return strlen(out);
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
  FAR const pnut_contacts_node_t *node;

  d->node = i;
  d->node_text[0] = '\0';
  if (i < d->edit.nodes_count)
    {
      node = &d->edit.nodes[i];
      pnut_node_spaced(node->mesh, node->id, d->node_text,
                       sizeof(d->node_text));
    }

  d->node_cursor = strlen(d->node_text);
  phoneapp_go(d, PHONEAPP_NODE);
}

void phoneapp_build_node(FAR struct phoneapp_s *d)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_editor_t *e = &in->content.editor;

  memset(in, 0, sizeof(*in));
  in->screen = PHONEAPP_NODE;
  if (d->node < d->edit.nodes_count)
    {
      phoneapp_node_label(d->edit.nodes[d->node].mesh, in->title,
                          sizeof(in->title));
    }
  else
    {
      strlcpy(in->title, _("Add by key or link"), sizeof(in->title));
    }

  d->node_whole = phone_node_line(d, d->node_line, sizeof(d->node_line));
  strlcpy(in->middle, _("Next"), sizeof(in->middle));
  in->middle_off    = !d->node_whole;
  in->which_content = PNUT_UI_SHOW_REQUEST_EDITOR_TAG;
  e->size       = strlen(d->node_text);
  e->live       = true;
  e->has_cursor = true;
  e->cursor     = d->node_cursor;
  strlcpy(e->line, d->node_line, sizeof(e->line));
}

/* The page's text sent up: read back */

void phoneapp_node_edited(FAR struct phoneapp_s *d,
                          FAR const pnut_ui_edited_t *ev)
{
  edtext_edited(&d->ed, ev);
}

/* The keys of the contact on the screen, each under its mesh, in lines of
 * 16 digits
 */

void phoneapp_build_key(FAR struct phoneapp_s *d)
{
  FAR const pnut_contacts_contact_t *c = &d->contact;
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR const pnut_contacts_node_t *node;
  FAR char *text = d->node_text;
  char key[PNUT_NODE_SPACED_MAX];
  char label[sizeof(((FAR pnut_ui_item_t *)0)->label)];
  size_t n = 0;
  size_t k;
  int i;

  text[0] = '\0';
  for (i = 0; i < c->nodes_count; i++)
    {
      node = &c->nodes[i];
      phoneapp_node_label(node->mesh, label, sizeof(label));
      pnut_node_spaced(node->mesh, node->id, key, sizeof(key));
      for (k = PHONE_KEY_LINE - 1; pnut_node_mesh(node->mesh) != NULL &&
           k < strlen(key); k += PHONE_KEY_LINE)
        {
          key[k] = '\n';
        }

      snprintf(text + n, sizeof(d->node_text) - n, "%s%s\n%s",
               i > 0 ? "\n\n" : "", label, key);
      n += strlen(text + n);
    }

  memset(in, 0, sizeof(*in));
  in->screen = PHONEAPP_KEY;
  strlcpy(in->title, _("Whole key"), sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_EDITOR_TAG;
  in->content.editor.size      = n;
  in->content.editor.read_only = true;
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

  ret = edtext_show(&d->ed, &d->show, d->node_text, strlen(d->node_text));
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

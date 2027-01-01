/****************************************************************************
 * pnut-os/src/apps/common/nodepage.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* A LoRa node's key typed, and keys written whole (nodepage.h) */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include <pnut/node.h>

#include "nodepage.h"

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Translated in the domain of the app that shows the page: both apps'
 * catalogues have them (the Makefile's I18N_COMMON)
 */

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  define _(s)          gettext(s)
#else
#  define _(s)          (s)
#endif

/* A whole key's lines: half the digits a line of the screen can hold, so
 * that each line is as long as the next
 */

#define NODEPAGE_KEY_LINE  20     /* 16 digits in fours, and a space */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The line under what is typed, and whether it is a whole id: the digits so
 * far, what is wrong with it, or that writing needs the other side too (a
 * MeshCore node drops what comes from a key it does not know)
 */

static bool nodepage_line(FAR const struct nodepage_s *p, FAR char *out,
                          size_t size)
{
  struct pnut_node_typed_s t;
  char id[PNUT_NODE_ID_MAX];
  int ret;

  ret = pnut_node_typed(p->mesh, p->text, id, sizeof(id), &t);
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

/****************************************************************************
 * Public Functions
 ****************************************************************************/

size_t nodepage_label(FAR const char *mesh, FAR char *out, size_t size)
{
  FAR const char *name = pnut_node_mesh(mesh);

  if (name == NULL)
    {
      return strlcpy(out, _("LoRa node"), size);
    }

  snprintf(out, size, _("%s node"), name);
  return strlen(out);
}

void nodepage_start(FAR struct nodepage_s *p, FAR const char *mesh,
                    FAR const char *id)
{
  p->text[0] = '\0';
  if (id != NULL)
    {
      pnut_node_spaced(mesh, id, p->text, sizeof(p->text));
    }

  p->cursor = strlen(p->text);
}

void nodepage_build(FAR struct nodepage_s *p, FAR const char *mesh,
                    bool change, uint32_t screen,
                    FAR pnut_ui_show_request_t *in)
{
  FAR pnut_ui_editor_t *e = &in->content.editor;

  p->mesh   = mesh;
  p->screen = screen;
  memset(in, 0, sizeof(*in));
  in->screen = screen;
  if (change)
    {
      nodepage_label(mesh, in->title, sizeof(in->title));
    }
  else
    {
      strlcpy(in->title, _("Add by key or link"), sizeof(in->title));
    }

  p->whole = nodepage_line(p, p->line, sizeof(p->line));
  strlcpy(in->middle, _("Next"), sizeof(in->middle));
  in->middle_off    = !p->whole;
  in->which_content = PNUT_UI_SHOW_REQUEST_EDITOR_TAG;
  e->size       = strlen(p->text);
  e->live       = true;
  e->has_cursor = true;
  e->cursor     = p->cursor;
  strlcpy(e->line, p->line, sizeof(e->line));
}

bool nodepage_follow(FAR struct nodepage_s *p,
                     FAR pnut_ui_update_request_t *in)
{
  char line[sizeof(p->line)];
  bool whole = nodepage_line(p, line, sizeof(line));

  memset(in, 0, sizeof(*in));
  in->screen = p->screen;
  if (strcmp(line, p->line) != 0)
    {
      strlcpy(p->line, line, sizeof(p->line));
      in->which_change = PNUT_UI_UPDATE_REQUEST_LINE_TAG;
      strlcpy(in->change.line, line, sizeof(in->change.line));
      return true;
    }

  if (whole != p->whole)
    {
      p->whole = whole;
      in->which_change = PNUT_UI_UPDATE_REQUEST_MIDDLE_TAG;
      strlcpy(in->change.middle.label, _("Next"),
              sizeof(in->change.middle.label));
      in->change.middle.off = !whole;
      return true;
    }

  return false;
}

/* In lines of 16 digits */

void nodepage_build_keys(FAR struct nodepage_s *p,
                         FAR const pnut_contacts_node_t *nodes, int n,
                         uint32_t screen, FAR pnut_ui_show_request_t *in)
{
  FAR const pnut_contacts_node_t *node;
  FAR char *text = p->text;
  char key[PNUT_NODE_SPACED_MAX];
  char label[sizeof(((FAR pnut_ui_item_t *)0)->label)];
  size_t len = 0;
  size_t k;
  int i;

  text[0] = '\0';
  for (i = 0; i < n; i++)
    {
      node = &nodes[i];
      nodepage_label(node->mesh, label, sizeof(label));
      pnut_node_spaced(node->mesh, node->id, key, sizeof(key));
      for (k = NODEPAGE_KEY_LINE - 1; pnut_node_mesh(node->mesh) != NULL &&
           k < strlen(key); k += NODEPAGE_KEY_LINE)
        {
          key[k] = '\n';
        }

      snprintf(text + len, sizeof(p->text) - len, "%s%s\n%s",
               i > 0 ? "\n\n" : "", label, key);
      len += strlen(text + len);
    }

  memset(in, 0, sizeof(*in));
  in->screen = screen;
  strlcpy(in->title, _("Whole key"), sizeof(in->title));
  in->which_content = PNUT_UI_SHOW_REQUEST_EDITOR_TAG;
  in->content.editor.size      = len;
  in->content.editor.read_only = true;
}

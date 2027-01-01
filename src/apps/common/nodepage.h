/****************************************************************************
 * pnut-os/src/apps/common/nodepage.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_COMMON_NODEPAGE_H
#define __PNUT_OS_APPS_COMMON_NODEPAGE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "pnut/contacts.pnut.h"
#include "pnut/ui.pnut.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Two pages about LoRa nodes (RFC 0038), for the apps that name them, Phone
 * and Messages.  Where a node's key is typed, or a link to it (the mesh
 * mockups' 4a and 4b): an Editor whose line counts the digits as they come
 * and whose Next comes with a whole key.  And keys written whole, to
 * compare with another phone's: an Editor to read.
 *
 * What a page holds and says is here.  The app shows it with its text
 * (edtext_show(), p->text), reads back what is typed (edtext_init() with
 * p->up) into p->text and p->cursor, and has nodepage_follow() say what
 * changed; where Next goes is its own.  What an id looks like, and what a
 * link holds, is pnut/node.h's.  Ids are never logged.
 */

/* A key as it is typed, or a link with one, whose name another phone's owner
 * chose; or a contact's keys, whole, each under its mesh
 */

#define NODEPAGE_TEXT  513

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct nodepage_s
{
  FAR const char *mesh;           /* Whose key is typed: the app's text */
  uint32_t screen;                /* The app's id for the page */
  char text[NODEPAGE_TEXT];       /* As typed, or the keys to read */
  char up[NODEPAGE_TEXT];         /* What is typed, as it is read back */
  uint32_t cursor;                /* In the text */

  /* The line under the text, and whether Next is on, as last sent */

  char line[sizeof(((FAR pnut_ui_editor_t *)0)->line)];
  bool whole;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: nodepage_label
 *
 * Description:
 *   What a node is called by its mesh: "MeshCore node"; "LoRa node" for a
 *   mesh not known.
 *
 * Returned Value:
 *   The text's length, cut to size.
 *
 ****************************************************************************/

size_t nodepage_label(FAR const char *mesh, FAR char *out, size_t size);

/****************************************************************************
 * Name: nodepage_start
 *
 * Description:
 *   The text the page opens with: a node's id, to change; or none (id
 *   NULL), to add one.
 *
 ****************************************************************************/

void nodepage_start(FAR struct nodepage_s *p, FAR const char *mesh,
                    FAR const char *id);

/****************************************************************************
 * Name: nodepage_build
 *
 * Description:
 *   The page where a key of mesh is typed, as it is now, into in, a Show of
 *   the app's for that screen.  It is titled by the mesh where a node's key
 *   is changed, else "Add by key or link".  mesh is kept: it stays as it is
 *   while the page is open.
 *
 ****************************************************************************/

void nodepage_build(FAR struct nodepage_s *p, FAR const char *mesh,
                    bool change, uint32_t screen,
                    FAR pnut_ui_show_request_t *in);

/****************************************************************************
 * Name: nodepage_follow
 *
 * Description:
 *   What is typed changed: the page's line, and Next, as they are now.  Each
 *   is an Update of its own, so call it, and send the Update, until it says
 *   there is none.
 *
 * Returned Value:
 *   Whether in holds an Update to send.
 *
 ****************************************************************************/

bool nodepage_follow(FAR struct nodepage_s *p,
                     FAR pnut_ui_update_request_t *in);

/****************************************************************************
 * Name: nodepage_build_keys
 *
 * Description:
 *   The page with the keys of n nodes, whole, each under its mesh, into in,
 *   a Show of the app's for that screen; its text in p->text.
 *
 ****************************************************************************/

void nodepage_build_keys(FAR struct nodepage_s *p,
                         FAR const pnut_contacts_node_t *nodes, int n,
                         uint32_t screen, FAR pnut_ui_show_request_t *in);

#endif /* __PNUT_OS_APPS_COMMON_NODEPAGE_H */

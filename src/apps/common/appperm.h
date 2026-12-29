/****************************************************************************
 * pnut-os/src/apps/common/appperm.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_COMMON_APPPERM_H
#define __PNUT_OS_APPS_COMMON_APPPERM_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "pnut/ui.pnut.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* An app's permissions, the internet (RFC 0015) and approximate location
 * (RFC 0035), as the owner answered them on the system UI's sheet: asked,
 * kept while the app runs, and followed when the owner changes one in
 * Settings.  One struct appperm_s in the app's state:
 *
 *   appperm_init(&d->perm, &d->ui, app_permitted, d);   at its start
 *   appperm_event(&d->perm, ev);        each event of Open's stream
 *   appperm_lost(&d->perm);             its connection gone
 *
 * and, before the first request on the internet or call to Location:
 *
 *   if (!appperm_allowed(&d->perm, APPPERM_INTERNET))
 *     {
 *       appperm_ask(&d->perm, APPPERM_INTERNET);  app_permitted() follows
 *       return;
 *     }
 *
 *   request.allowed = appperm_allowed(&d->perm, APPPERM_INTERNET);
 *
 * Nothing is allowed until the system UI said so in this run: a fetch
 * takes its answer from here (pnut/fetch.h's allowed), never a constant.
 * Nor does Location check yet, so the same holds before a call to it.
 *
 * The app may ask at each need, and keeps nothing of when it asked: the
 * system UI does.  A sheet the owner closed with Back comes again only
 * once they opened the app anew, from Home, Menu or a notification, kept
 * warm or not; until then each ask is answered ASK at once, nothing shown,
 * and the app does without.
 */

#define APPPERM_INTERNET PNUT_UI_PERMISSION_KIND_UI_PERMISSION_INTERNET
#define APPPERM_LOCATION PNUT_UI_PERMISSION_KIND_UI_PERMISSION_LOCATION
#define APPPERM_KINDS    2

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The owner's answer to a permission of the app's: allowed or denied, as
 * asked or as Settings changed it since; or ASK: not answered, the sheet
 * closed with Back (now, or earlier in this visit), or the app not open.
 * The app shows that it does without, and asks again when it next needs
 * it, the owner coming back to it (Shown) or using what needs it: never
 * from here, which would be answered ASK at once, over and over.
 */

typedef CODE void (*appperm_answered_t)(int kind, pnut_ui_answer_t answer,
                                        FAR void *arg);

struct appperm_s
{
  FAR struct pnut_ui_client_s *ui;
  appperm_answered_t answered;
  FAR void *arg;
  uint8_t answer[APPPERM_KINDS];  /* By kind less one */
  bool asking[APPPERM_KINDS];     /* Asked, its answer to come */
  bool failed;                    /* Told ASK since the system UI gave no
                                   * answer: the owner took nothing back */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: appperm_init
 *
 * Description:
 *   Nothing asked, nothing allowed.  ui is the app's client, which it
 *   connects itself; answered is told each answer, on the app's loop.
 *
 ****************************************************************************/

void appperm_init(FAR struct appperm_s *p, FAR struct pnut_ui_client_s *ui,
                  appperm_answered_t answered, FAR void *arg);

/****************************************************************************
 * Name: appperm_allowed
 *
 * Description:
 *   Whether the owner allowed it, as the system UI last said.
 *
 ****************************************************************************/

bool appperm_allowed(FAR const struct appperm_s *p, int kind);

/****************************************************************************
 * Name: appperm_ask
 *
 * Description:
 *   Ask for a permission the app's manifest names.  answered is told the
 *   answer: at once for one the owner gave before, or for ASK with no
 *   sheet to come; or once they answer the sheet, or close it.  Asked
 *   while an answer is to come, nothing more is sent.
 *
 * Returned Value:
 *   Zero (OK): answered will be told, unless the connection is lost;
 *   -EINVAL for no such permission; or the client's error, and answered
 *   is not told.
 *
 ****************************************************************************/

int appperm_ask(FAR struct appperm_s *p, int kind);

/****************************************************************************
 * Name: appperm_event
 *
 * Description:
 *   An event of Open's stream: Permission's answer taken, and answered
 *   told; any other is none of its own.
 *
 ****************************************************************************/

void appperm_event(FAR struct appperm_s *p, FAR const pnut_ui_event_t *ev);

/****************************************************************************
 * Name: appperm_lost
 *
 * Description:
 *   The connection to the system UI is gone, with its asks: nothing is
 *   allowed until it is asked again.  answered is not told.
 *
 ****************************************************************************/

void appperm_lost(FAR struct appperm_s *p);

#endif /* __PNUT_OS_APPS_COMMON_APPPERM_H */

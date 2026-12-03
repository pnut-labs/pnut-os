/****************************************************************************
 * pnut-os/src/data/contacts_notify.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_DATA_CONTACTS_NOTIFY_H
#define __PNUT_OS_DATA_CONTACTS_NOTIFY_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/module.h>

#include "pnut/notifications.pnut.h"

#include "contacts.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The app a missed call is posted for (RFC 0038: Contacts posts it, with
 * the name, as the Phone app's; the owner's choice of 2026-12-01), its
 * channel (the app's manifest), and the notification's action, which
 * opens Recent on the call (src/apps/phone)
 */

#define CNOTIFY_APP      "org.pnut.phone"
#define CNOTIFY_CHANNEL  "missed"
#define CNOTIFY_ACTION   "recent"

/* Missed calls kept while Notifications is not reached, the newest */

#define CNOTIFY_WAITING  4

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A missed call to post: what its notification says */

struct cnotify_call_s
{
  uint32_t call;
  char name[CSTORE_NAME_MAX];
  char number[CSTORE_NUMBER_MAX];
  int64_t began;
};

struct cnotify_s
{
  struct pnut_module_s module;    /* First: the library's */
  FAR const char *service;        /* Notifications' service */
  struct pnut_notifications_client_s notifs;
  bool open;

  /* Missed calls waiting for Notifications, the oldest first */

  struct cnotify_call_s waiting[CNOTIFY_WAITING];
  uint8_t nwaiting;

  pnut_notifications_post_request_t post;  /* About 2 KB: the heap's */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: cnotify_init
 *
 * Description:
 *   The missed calls' notifications, a module to add to the data
 *   program's loop: Notifications reached on the service named.
 *
 ****************************************************************************/

void cnotify_init(FAR struct cnotify_s *n, FAR const char *service);

/****************************************************************************
 * Name: cnotify_missed
 *
 * Description:
 *   Contacts' missed hook (contacts_config_s's missed, its arg the
 *   cnotify_s): the call posted for the Phone app, titled with the
 *   contact's name, else the number, else "Unknown caller"; its initials
 *   for a lead; "Missed call" and when it rang; opened, Recent on that
 *   call.  Kept until Notifications is reached, the newest four.  Neither
 *   the name nor the number is logged.
 *
 ****************************************************************************/

void cnotify_missed(FAR void *arg, FAR const struct contacts_missed_s *m);

#endif /* __PNUT_OS_DATA_CONTACTS_NOTIFY_H */

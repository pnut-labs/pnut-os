/****************************************************************************
 * pnut-os/src/data/main.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <pnut/loop.h>
#include <pnut/module.h>

#include "contacts.h"
#include "contacts_feed.h"
#include "contacts_notify.h"
#include "messages.h"
#include "storage.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Service states' and Board's services, in the system program */

#define DATA_SERVICES     "services"
#define DATA_BOARD        "board"
#define DATA_NOTIFICATIONS "notifications"
#define DATA_TELEPHONY    "telephony"

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* The data program (RFC 0007): Messages, Storage's first part, and
 * Contacts; later Packages.  It starts once the system program is ready.
 */

int main(int argc, FAR char *argv[])
{
  struct pnut_loop_config_s config;
  struct messages_config_s mconfig;
  struct storage_config_s sconfig;
  struct contacts_config_s cconfig;
  FAR struct contacts_s *contacts;
  FAR struct cnotify_s *cnotify;
  FAR struct cfeed_s *cfeed;
  FAR struct messages_s *messages;
  FAR struct storage_s *storage;
  FAR struct pnut_loop_s *loop;
  int ret;

  /* Large (the store's work holds a page of messages): on the heap */

  messages = calloc(1, sizeof(*messages));
  storage  = calloc(1, sizeof(*storage));
  contacts = calloc(1, sizeof(*contacts));
  cnotify  = calloc(1, sizeof(*cnotify));
  cfeed    = calloc(1, sizeof(*cfeed));
  if (messages == NULL || storage == NULL || contacts == NULL ||
      cnotify == NULL || cfeed == NULL)
    {
      fprintf(stderr, "pnut_data: no memory\n");
      free(messages);
      free(storage);
      free(contacts);
      free(cnotify);
      free(cfeed);
      return EXIT_FAILURE;
    }

  pnut_loop_defaults(&config);
  config.name      = "data";
  config.levels    = true;
  config.stacksize = CONFIG_PNUT_DATA_WORKER_STACKSIZE;

  /* Contacts' own: its listener, its Service states client and the time
   * topic, and its callers' connections (the system UI, Phone, Messages,
   * the shell) beside Messages'
   */

  config.fds       = CONFIG_PNUT_LIB_FDS + 8;

  /* The missed calls' Notifications client; the calls' feed's Telephony
   * client and its call topic
   */

  config.fds      += 3;

  ret = pnut_loop_create(&config, &loop);
  if (ret < 0)
    {
      fprintf(stderr, "pnut_data: no loop: %d\n", ret);
      free(messages);
      free(storage);
      free(contacts);
      free(cnotify);
      free(cfeed);
      return EXIT_FAILURE;
    }

  memset(&mconfig, 0, sizeof(mconfig));
  mconfig.dir      = CONFIG_PNUT_MESSAGES_DIR;
  mconfig.limit    = (uint64_t)CONFIG_PNUT_MESSAGES_LIMIT * 1024;
  mconfig.segmax   = STORE_SEGMENT_MAX;
  mconfig.services = DATA_SERVICES;
  mconfig.notifications = "notifications";
  messages_init(messages, &mconfig);

  memset(&sconfig, 0, sizeof(sconfig));
  sconfig.board = DATA_BOARD;
  sconfig.media = CONFIG_PNUT_STORAGE_MEDIA;
  storage_init(storage, &sconfig);

  /* A missed call posted for the Phone app, with the contact's name (RFC
   * 0038, the owner's choice of 2026-12-01)
   */

  cnotify_init(cnotify, DATA_NOTIFICATIONS);

  memset(&cconfig, 0, sizeof(cconfig));
  cconfig.dir      = CONFIG_PNUT_CONTACTS_DIR;
  cconfig.country  = CONFIG_PNUT_CONTACTS_COUNTRY;
  cconfig.services = DATA_SERVICES;
  cconfig.missed   = cnotify_missed;
  cconfig.missed_arg = cnotify;
  contacts_init(contacts, &cconfig);

  /* The call history, fed from Telephony's call topic and CallInfo */

  cfeed_init(cfeed, contacts, DATA_TELEPHONY);

  ret = pnut_module_add(loop, &messages->module);
  if (ret >= 0)
    {
      ret = pnut_module_add(loop, &storage->module);
    }

  if (ret >= 0)
    {
      ret = pnut_module_add(loop, &contacts->module);
    }

  if (ret >= 0)
    {
      ret = pnut_module_add(loop, &cnotify->module);
    }

  if (ret >= 0)
    {
      ret = pnut_module_add(loop, &cfeed->module);
    }

  if (ret >= 0)
    {
      ret = pnut_loop_run(loop);
    }

  pnut_loop_destroy(loop);
  messages_deinit(messages);
  contacts_deinit(contacts);
  free(messages);
  free(storage);
  free(contacts);
  free(cnotify);
  free(cfeed);
  return ret < 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}

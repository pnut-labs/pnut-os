/****************************************************************************
 * pnut-os/src/system/notifications.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_SYSTEM_NOTIFICATIONS_H
#define __PNUT_OS_SYSTEM_NOTIFICATIONS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include <pnut/compiler.h>
#include <pnut/module.h>
#include <pnut/timer.h>

#include "pnut/haptics.pnut.h"
#include "pnut/manifest.pb.h"
#include "pnut/notifications.pnut.h"
#include "pnut/notifications.settings.h"

#include "notifs_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Apps waiting for the owner's answer, and what each holds meanwhile */

#define NOTIFICATIONS_ASKING     8
#define NOTIFICATIONS_HELD       4

/* The answers' and the channels' levels' slots, as the settings have
 * them (proto/pnut/notifications.proto)
 */

#define NOTIFICATIONS_APP_SLOTS  64
#define NOTIFICATIONS_CHAN_SLOTS 63

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* Who calls: zero (OK) and its program, -EAGAIN when it cannot be told
 * now, -ESRCH for a task that is no program (Settings' kind)
 */

typedef CODE int (*notifications_who_t)(FAR void *arg, pid_t pid,
                                        FAR const char **programp);

struct notifications_config_s
{
  FAR const char *dir;            /* The store: /var/lib/notifications */
  FAR const char *apps;           /* The manifests: /etc/apps */

  /* Who calls (Service states); a task that is no program, the program
   * that started it, a shell of shells (separated by spaces) being as the
   * system UI (RFC 0012), but that it allows no app to notify (RFC 0027).
   * Without who, every caller is the system UI.
   */

  notifications_who_t who;
  notifications_who_t origin;
  FAR void *identity;
  FAR const char *shells;

  /* The time, in seconds since 1970, and whether the clock is set */

  CODE int64_t (*now)(FAR void *arg);
  CODE bool (*clock_set)(FAR void *arg);
  FAR void *clock;

  uint32_t gather_ms;             /* One alert in so long; 0: 5000 */
};

/* An app waiting for the owner's answer, or for the settings to be read,
 * and its notifications held meanwhile
 */

struct notifications_waiting_s
{
  char app[65];
  char channel[33];               /* The first one's */
  bool asked;                     /* The owner is asked (not waiting for
                                   * the settings) */
  uint32_t posted;                /* The topic's held at its latest post */
  uint8_t nheld;
  FAR pnut_notification_t *held[NOTIFICATIONS_HELD];
  bool quiet[NOTIFICATIONS_HELD]; /* Each posted quietly */
};

/* The answers' and the levels' slots, mirrored: written through at once,
 * a slot's value read back from Settings once its write was answered
 */

struct notifications_app_slot_s
{
  char app[65];
  uint8_t answer;                 /* pnut_notification_answer_t */
  uint8_t pending;                /* Writes not answered yet */
};

struct notifications_chan_slot_s
{
  char key[98];                   /* "<app>/<channel>"; empty: free */
  uint8_t level;                  /* pnut_notification_level_t */
  uint8_t pending;
};

struct notifications_s
{
  struct pnut_module_s module;    /* First */
  struct notifications_config_s config;

  struct pnut_notifications_server_s server;
  bool serving;
  FAR struct pnut_publisher_s *topic;
  uint32_t version;
  uint32_t held;                  /* Posts held for an answer, ever */
  uint32_t arrived;               /* Posts that alerted, ever (Normal
                                   * and louder, not quiet) */
  uint8_t arrived_level;          /* The last one's level */
  uint32_t arrived_id;            /* And its id */

  struct pnut_notifications_settings_s settings;
  bool settings_open;

  struct pnut_haptics_client_s haptics;
  bool haptics_open;
  uint64_t alerted;               /* The last alert, ms; 0: none */

  struct notifs_store_s store;
  bool store_open;
  bool no_room_told;              /* A post refused for no room logged:
                                   * again once a post was taken (R31) */
  FAR struct pnut_timer_s *expiry;

  struct notifications_waiting_s waiting[NOTIFICATIONS_ASKING];
  struct notifications_app_slot_s apps[NOTIFICATIONS_APP_SLOTS];
  struct notifications_chan_slot_s chans[NOTIFICATIONS_CHAN_SLOTS];
  bool typing;

  pnut_app_manifest_t manifest;   /* One read, for a moment */
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The module, served on "notifications" (RFC 0020) */

void notifications_init(FAR struct notifications_s *n,
                        FAR const struct notifications_config_s *config);

#endif /* __PNUT_OS_SYSTEM_NOTIFICATIONS_H */

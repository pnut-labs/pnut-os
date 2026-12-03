/****************************************************************************
 * pnut-os/src/ui/notif.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_NOTIF_H
#define __PNUT_OS_UI_NOTIF_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/timer.h>

#include "pnut/notifications.pnut.h"
#include "pnut/notifications.topics.h"

#include "manifest.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Arrivals gathered into one redraw of the status bar at most so often
 * (RFC 0020's starting value)
 */

#define NOTIF_GATHER_MS   5000

/* The indicator: so many apps' icons at most, then the moon */

#define NOTIF_NOTES       3

/* A notification's time before this (2024-01-01) was stamped before the
 * clock was set: no time is shown for it, never 1970
 */

#define NOTIF_TIME_KNOWN  1704067200

/* Apps' icons and names kept, so many: a manifest is read from flash once,
 * not for each line drawn
 */

#define NOTIF_APPS_KEPT   8

/* Apps sent away with Back, remembered: as many as Questions names */

#define NOTIF_DECLINED    8

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct ui_s;

/* What the header shows of the notifications (Cat-Notify) */

struct notif_view_s
{
  char notes[(NOTIF_NOTES + 1) * 4 + 1];  /* The apps' icons, the moon */
  bool banner;
  char icon[5];                   /* The app's icon */
  char sender[129];
  char text[129];
  bool private;                   /* text is its public text: a lock */
};

/* The system UI's side of Notifications (RFC 0020): the topic read, the
 * newest lines asked for, arrivals gathered into a banner, the indicator
 * kept, typing told
 */

/* An app the owner sent away with Back, and the topic's held then: asked
 * again once its question's held passes it (it posted after the Back)
 */

struct notif_declined_s
{
  char app[65];
  uint32_t held;
};

/* An app's icon and name, from its manifest */

struct notif_app_s
{
  char app[65];
  char icon[5];
  char name[sizeof(((FAR struct manifest_s *)0)->name)];
};

struct notif_s
{
  FAR struct ui_s *ui;
  struct pnut_notifications_client_s client;
  bool open;
  struct pnut_notifications_info_reader_s reader;
  bool reading;

  pnut_notifications_info_t info; /* The last topic's */
  bool has_info;
  bool listing;                   /* A List out */
  bool again;                     /* The topic moved meanwhile */
  bool unread;                    /* A read failed, at any of its pages,
                                   * with the line of an arrival still to
                                   * find: read once more, at the next
                                   * change or by relist */
  FAR struct pnut_timer_s *relist;

  /* Arrivals since the last banner: how many, the highest level, the last
   * one's id (the one the banner shows), its line once found, its app,
   * and when the last banner went up
   */

  uint8_t arrivals;
  uint8_t level;
  uint32_t alert_id;
  bool has_alert;
  pnut_notification_line_t alert;
  char app[65];
  uint64_t shown;
  FAR struct pnut_timer_s *gather;
  bool typing;

  struct notif_view_s view;
  uint64_t glass;                 /* When the glass shows the banner; 0:
                                   * not drawn yet */

  /* Asking (Proto-Perm-Notif): Questions out (at the topic's held and
   * asking then), the sheet up for an app (its question's held); the apps
   * the owner sent away with Back, each not asked again until it posts
   * again; every app waiting sent away, at the topic's held and asking
   * Questions was sent at: not asked again until they move
   */

  bool questioning;
  uint32_t asked_held;
  uint32_t asked_asking;
  bool sheet;
  char ask_app[65];
  uint32_t ask_held;
  struct notif_declined_s declined[NOTIF_DECLINED];
  bool none_left;
  uint32_t none_held;
  uint32_t none_asking;
  FAR struct pnut_timer_s *reask;
  char ask_title[160];
  char ask_text[400];

  struct notif_app_s apps[NOTIF_APPS_KEPT];
  uint8_t apps_next;              /* The one replaced next */

  /* A notification opened whose app is not on top yet (D3): its id (0:
   * none), its app, and the centre it was opened from (its serial); while
   * a newer Open is handed to the host, which may give that one up for it
   */

  uint32_t opening;
  char opening_app[65];
  uint32_t opening_centre;
  bool superseding;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Reach Notifications (service: its service's name) and read its topic */

int notif_start(FAR struct notif_s *n, FAR struct ui_s *ui,
                FAR const char *service);
void notif_stop(FAR struct notif_s *n);

/* A text field has the keys, or no longer: Notifications told, and the
 * banner held while it has
 */

void notif_typing(FAR struct notif_s *n, bool typing);

/* A draw with the header went to the screen: the glass shows it then
 * (ms, monotonic)
 */

void notif_drawn(FAR struct notif_s *n, uint64_t glass);

/* The owner pressed a key or tapped: a banner the glass has shown goes
 * with the redraw it causes; one not shown yet stays
 */

void notif_key(FAR struct notif_s *n);

/* An Options menu closed, or a screen of layer 5 went (the SIM PIN, an
 * alarm ringing): an app waiting is asked now
 */

void notif_options_closed(FAR struct notif_s *n);

/* An app came on screen: an arrival of its waiting is dropped */

void notif_seen_app(FAR struct notif_s *n, FAR const char *app);

/* An app's icon, from its manifest; the alert's when it has none, or
 * names one outside the set
 */

FAR const char *notif_icon(FAR struct notif_s *n, FAR const char *app);

/* An app's name from its manifest, as drawn; its id without one */

void notif_app_name(FAR struct notif_s *n, FAR const char *app,
                    FAR char *buf, size_t size);

#endif /* __PNUT_OS_UI_NOTIF_H */

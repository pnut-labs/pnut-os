/****************************************************************************
 * pnut-os/src/system/alarms_post.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_SYSTEM_ALARMS_POST_H
#define __PNUT_OS_SYSTEM_ALARMS_POST_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/tz.h>

#include "pnut/alarms.pb.h"
#include "pnut/notifications.pnut.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* What waits for Notifications: posts and take-backs, oldest first, 40
 * at most (184 bytes each on the device: the poster, about 14 KB, is on
 * the heap).  Many reminders due at once (Reminders' with no time, at
 * 09:00; after a restart, every one overdue) never push out Clock's posts
 * and take-backs, nor another app's reminders:
 *
 *   - A notify alarm's waits only while fewer than QUEUE - RING_KEEP do,
 *     and while fewer than APP_MAX of its app's do; else it goes, the
 *     newest.
 *   - A ring alarm's (a post or a take-back) takes any place; with the
 *     queue full, the oldest notify alarm's goes, or, with none, the
 *     oldest; never the one sent, waiting for its answer.
 *
 * Those gone are counted, the count logged once Notifications is reached.
 */

#define ALARMS_POST_QUEUE     40
#define ALARMS_POST_RING_KEEP 8
#define ALARMS_POST_APP_MAX   16

/* One not taken now (the caller not known yet, Notifications not ready
 * or full, no answer) is sent again after a while, so many times at most
 */

#define ALARMS_POST_RETRY   2000
#define ALARMS_POST_TRIES   5

/* The channels of a ring alarm's app's manifest it posts on; a notify
 * alarm's is its own (Alarm.channel)
 */

#define ALARMS_POST_SNOOZED "snoozed"
#define ALARMS_POST_MISSED  "missed"

/* The notifications' actions, each with the alarm's id (4 bytes,
 * little-endian): a ring alarm opened; its snooze stopped (the Stop
 * button); a notify alarm's notification opened (Calendar's CALAPP_ACTION,
 * Reminders' REMAPP_ACTION_OPEN), which is also its group's name before
 * the id ("alarm-7")
 */

#define ALARMS_POST_OPEN    "open"
#define ALARMS_POST_STOP    "stop"
#define ALARMS_POST_ALARM   "alarm"

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The poster of an alarm's notifications: Time's alarms tell it of each
 * event as it happens (alarms_config_s's event), and it posts for the
 * alarm's app, through Notifications.  A ring alarm's (Clock 5,
 * clock.md): "Snoozed until 07:25", ongoing, with a Stop button, while
 * one is snoozed; "Missed alarm" for one missed.  Ringing again, stopped,
 * removed or replaced: the snoozed one taken back.  A timer's (countdown)
 * are its app's own.  A notify alarm's (Calendar's reminders, Reminders'
 * due alerts), as it goes off: on its channel, titled with its label, or
 * the time it was due; quietly once more than 15 minutes late (missed),
 * carrying when it was due.  With Notifications not reached yet (Time's
 * alarms start first, and tell of the alarms missed meanwhile at once),
 * they wait (ALARMS_POST_QUEUE), and are sent one at a time, each kept
 * until it is answered: one not taken now is sent again after a while.
 * A post refused for no such app or channel is logged, with the app's id;
 * a label is never logged.
 */

struct alarms_post_op_s
{
  bool cancel;                    /* Take back the snoozed one, or post */
  bool notify;                    /* Post: a notify alarm's, or a ring's */
  bool missed;                    /* Post: missed, or snoozed (notify: due) */
  char app[sizeof(((FAR pnut_alarm_t *)0)->app)];
  char channel[sizeof(((FAR pnut_alarm_t *)0)->channel)];  /* Notify */
  char label[sizeof(((FAR pnut_alarm_t *)0)->label)];
  uint32_t id;
  int64_t at;                     /* Snoozed until, or when it was due */
};

struct alarms_post_config_s
{
  FAR const char *notifications;  /* The service's name */

  /* The zone in use, Time's; UTC when NULL */

  CODE FAR const struct pnut_tz_s *(*zone)(FAR void *arg);
  FAR void *clock;
};

struct alarms_post_s
{
  struct pnut_module_s module;    /* First: the module is the poster */
  struct alarms_post_config_s config;
  struct pnut_notifications_client_s client;
  bool started;
  bool connected;
  bool inflight;                  /* The oldest sent, not answered yet */
  uint8_t tries;                  /* ... times sent */
  FAR struct pnut_timer_s *retry; /* ... sent again after */
  struct pnut_tz_s utc;

  struct alarms_post_op_s queue[ALARMS_POST_QUEUE];
  uint8_t head;
  uint8_t count;
  uint32_t dropped;               /* Gone for no room, not logged yet */

  /* The requests, built here, off the stack */

  pnut_notifications_post_request_t post;
  pnut_notifications_cancel_request_t cancel;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: alarms_post_init
 *
 * Description:
 *   Set up the poster, a module to add to the program's loop; its event
 *   handler is alarms_post_event, with the poster as its argument.
 *
 ****************************************************************************/

void alarms_post_init(FAR struct alarms_post_s *post,
                      FAR const struct alarms_post_config_s *config);

/****************************************************************************
 * Name: alarms_post_event
 *
 * Description:
 *   Time's alarms' event handler (alarms_event_t): what happened to an
 *   alarm, its record as it was then, and when it was due.  It never
 *   calls the alarms back.
 *
 ****************************************************************************/

void alarms_post_event(FAR void *arg, FAR const pnut_alarm_t *alarm,
                       uint8_t what, int64_t due);

#endif /* __PNUT_OS_SYSTEM_ALARMS_POST_H */

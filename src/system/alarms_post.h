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

/* What waits for Notifications: posts and take-backs, oldest first; past
 * them the oldest goes
 */

#define ALARMS_POST_QUEUE   12

/* One not taken now (the caller not known yet, Notifications not ready
 * or full, no answer) is sent again after a while, so many times at most
 */

#define ALARMS_POST_RETRY   2000
#define ALARMS_POST_TRIES   5

/* The channels of a ring alarm's app's manifest it posts on */

#define ALARMS_POST_SNOOZED "snoozed"
#define ALARMS_POST_MISSED  "missed"

/* The notifications' actions, each with the alarm's id (4 bytes,
 * little-endian): the alarm opened; its snooze stopped (the Stop button)
 */

#define ALARMS_POST_OPEN    "open"
#define ALARMS_POST_STOP    "stop"

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* The poster of a ring alarm's notifications (Clock 5, clock.md): Time's
 * alarms tell it of each event as it happens (alarms_config_s's event),
 * and it posts for the alarm's app, through Notifications: "Snoozed until
 * 07:25", ongoing, with a Stop button, while one is snoozed; "Missed
 * alarm" for one missed.  Ringing again, stopped, removed or replaced:
 * the snoozed one taken back.  Timers (countdown) and notify alarms are
 * not its own.  With Notifications not reached yet (Time's alarms start
 * first, and tell of the alarms missed meanwhile at once), they wait,
 * and are sent one at a time, each kept until it is answered: one not
 * taken now is sent again after a while.  A label is never logged.
 */

struct alarms_post_op_s
{
  bool cancel;                    /* Take back the snoozed one, or post */
  bool missed;                    /* Post: missed, or snoozed */
  char app[sizeof(((FAR pnut_alarm_t *)0)->app)];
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
  uint32_t dropped;               /* Past the queue, since the start */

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

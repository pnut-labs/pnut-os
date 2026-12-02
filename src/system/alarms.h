/****************************************************************************
 * pnut-os/src/system/alarms.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_SYSTEM_ALARMS_H
#define __PNUT_OS_SYSTEM_ALARMS_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#include <pnut/module.h>
#include <pnut/topic.h>
#include <pnut/tz.h>

#include "pnut/alarms.pnut.h"
#include "pnut/alarms.topics.h"
#include "pnut/haptics.pnut.h"

#include "alarms_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The alarms' socket, in the run directory */

#define ALARMS_SERVICE  "alarms"

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* Who calls (RFC 0006): a task's program, -ESRCH for a task that is none,
 * -EAGAIN when it cannot be told now; as Time's (wallclock.h)
 */

typedef CODE int (*alarms_who_t)(FAR void *arg, pid_t pid,
                                 FAR const char **programp);

/* Time's alarms (proto/pnut/alarms.proto), a module of the system program
 * beside Time, before their RFC: every app's alarms in one file, written
 * on a worker beside the old one and renamed over it after each change;
 * one timer for the nearest, armed two minutes early, then to the second,
 * and again whenever Time tells of a step of the clock or a change of the
 * zone (alarms_clock()); each going off, snoozing, stopping or missed on
 * the alarm topic, and told to the program's poster first; Haptics' alarm
 * effect while one rings.  The poster, of a notify alarm's notification,
 * comes with Notifications, and the ringing screen, the topic's reader,
 * later.
 */

struct alarms_config_s
{
  FAR const char *path;           /* The file, or NULL: none kept */
  uint16_t max;                   /* Every app's alarms; 0: ALARMS_MAX */
  FAR const char *haptics;        /* Haptics' service, or NULL */

  /* Who calls; without who, every caller is the system UI.  A task that
   * is no program, whose origin is one of shells (separated by spaces),
   * is the developer's shell, which may do what the system UI may.
   */

  alarms_who_t who;
  alarms_who_t origin;
  FAR void *identity;
  FAR const char *shells;

  /* The wall clock, and the zone in use: Time's.  The kernel's clock and
   * UTC when NULL.
   */

  CODE int (*gettime)(FAR void *arg, FAR struct timespec *ts);
  CODE FAR const struct pnut_tz_s *(*zone)(FAR void *arg);
  FAR void *clock;

  /* Told of each event as it happens, before the alarm topic, with the
   * alarm's record as it was then, valid during the call only: the
   * program's poster of a notify alarm's notification and of "Missed
   * alarm".  The topic may miss events, and a notify alarm is gone from
   * List once it went off, so no reader of the topic can be the poster.
   * It must not call the alarms back.  NULL: nobody.
   */

  alarms_event_t event;
  FAR void *event_arg;
};

/* The file's write, on a worker: the content encoded on the loop */

struct alarms_save_s
{
  FAR const char *path;
  FAR uint8_t *buf;
  int len;
  int ret;
  bool finished;                  /* Set by the worker as it ends
                                   * (__atomic, release) */
};

struct alarms_s
{
  struct pnut_module_s module;    /* First: the module is the alarms */
  struct alarms_config_s config;
  struct alarms_store_s store;
  struct pnut_tz_s utc;           /* The zone without Time's */

  struct pnut_alarms_server_s server;
  bool serving;
  pnut_alarms_page_t page;        /* List's answer, off the stack */
  FAR struct pnut_publisher_s *events;
  uint32_t seq;                   /* The last event's */
  FAR struct pnut_timer_s *timer;
  bool started;

  /* Haptics' alarm effect, asked while one rings */

  struct pnut_haptics_client_s haptics;
  bool haptics_open;
  bool buzzing;                   /* Asked to play, not stopped since */
  bool no_motor;                  /* Told already */

  /* The file's write: one at a time, a later one asked for meanwhile
   * written after it
   */

  struct alarms_save_s save;
  bool save_running;
  bool save_again;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: alarms_init
 *
 * Description:
 *   Set up the module, to be added to the program's loop after Time.
 *   Returns -ENOMEM if there is no room for the alarms.
 *
 ****************************************************************************/

int alarms_init(FAR struct alarms_s *alarms,
                FAR const struct alarms_config_s *config);
void alarms_deinit(FAR struct alarms_s *alarms);

/****************************************************************************
 * Name: alarms_changed
 *
 * Description:
 *   Time's word: the clock stepped (step seconds), or the zone changed
 *   (step 0).  Alarms due by now go off, and the timer is armed again.
 *   Harmless before the module starts.
 *
 ****************************************************************************/

void alarms_changed(FAR struct alarms_s *alarms, int64_t step);

#endif /* __PNUT_OS_SYSTEM_ALARMS_H */

/****************************************************************************
 * pnut-os/src/system/alarms_store.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_SYSTEM_ALARMS_STORE_H
#define __PNUT_OS_SYSTEM_ALARMS_STORE_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/tz.h>

#include "pnut/alarms.pb.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define ALARMS_PER_APP   32         /* An app's alarms */
#define ALARMS_LATE      900        /* Seconds late an alarm still goes off */
#define ALARMS_RING      600        /* Seconds one rings unanswered */
#define ALARMS_SNOOZES   3          /* Snoozes after it went off */
#define ALARMS_EARLY     120        /* The timer's first wake, in seconds
                                     * before the time */
#define ALARMS_ARM_MAX   43200000u  /* The timer's longest wait, in ms */
#define ALARMS_MAX       96         /* Every app's, when not configured */

/* The latest instant: 31 December 2099, 23:59:59 UTC, in the last year a
 * date may have.  A step of the clock keeps the times it moves within 1
 * and it.
 */

#define ALARMS_AT_MAX    INT64_C(4102444799)

/* The file: a header, then each alarm as a length-delimited pnut.Alarm,
 * so that fields appended later read back
 */

#define ALARMS_MAGIC     "palm"
#define ALARMS_VERSION   1
#define ALARMS_HEADER    8          /* Magic, version, a byte, the count */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* What happened to an alarm, for the alarm topic: its record as it was
 * then (a removed one's last), what (pnut_alarm_event_what_t), and when it
 * was due
 */

typedef CODE void (*alarms_event_t)(FAR void *arg,
                                    FAR const pnut_alarm_t *alarm,
                                    uint8_t what, int64_t due);

/* Time's alarms (proto/pnut/alarms.proto): every app's records, by app
 * and id, with when each goes off next, what rings and what is snoozed.
 * Times are seconds since 1970, UTC; wall times are in the zone given.
 * The functions say what happens through the event handler, and mark the
 * store changed for its file.
 */

struct alarms_store_s
{
  FAR pnut_alarm_t *alarms;       /* Sorted by app, then id */

  /* For each, whether its times were taken by this run's clock (set,
   * snoozed or gone off since the store was read), so that a step of
   * the clock moves them.  Not kept in the file: after a power loss the
   * clock starts behind, and its first step is the time the phone was
   * off, which a time read back must not move with.
   */

  FAR uint8_t *moves;
  uint16_t count;
  uint16_t max;
  bool changed;                   /* Since the file was last written */
  alarms_event_t event;
  FAR void *arg;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Make the store, of up to max alarms (0: ALARMS_MAX); -ENOMEM */

int alarms_store_init(FAR struct alarms_store_s *store, uint16_t max,
                      alarms_event_t event, FAR void *arg);
void alarms_store_deinit(FAR struct alarms_store_s *store);

/* An app's id that may name alarms: letters, digits, '.', '_', '-' */

bool alarms_app_valid(FAR const char *app);

/* One alarm, or NULL; and how many an app has */

FAR pnut_alarm_t *alarms_find(FAR struct alarms_store_s *store,
                              FAR const char *app, uint32_t id);
int alarms_app_count(FAR const struct alarms_store_s *store,
                     FAR const char *app);

/* The first time an alarm goes off after a time: its instant, or its
 * dated wall time, whichever side it falls; 0 for one that never does
 */

int64_t alarms_next(FAR const pnut_alarm_t *alarm,
                    FAR const struct pnut_tz_s *tz, int64_t after);

/* Set an alarm, or replace the app's one of its id, ending its ring or
 * snooze: Time's fields are its own.  -EINVAL for one that does not make
 * sense (an instant past ALARMS_AT_MAX too), -ERANGE for one more than
 * ALARMS_LATE in the past, -ENOSPC for an app's 33rd, -ENOMEM past the
 * store's max.
 */

int alarms_put(FAR struct alarms_store_s *store,
               FAR const pnut_alarm_t *in, FAR const struct pnut_tz_s *tz,
               int64_t now);

/* Remove one of an app's alarms, or all (id 0); -ENOENT for none */

int alarms_remove(FAR struct alarms_store_s *store, FAR const char *app,
                  uint32_t id);

/* End the ring or the snooze of one alarm, or of every one (app NULL),
 * or an app's (id 0): how many ended; -ENOENT for no such alarm
 */

int alarms_stop(FAR struct alarms_store_s *store, FAR const char *app,
                uint32_t id);

/* Snooze one that rings or is snoozed, for minutes (0: its own): -ENOENT,
 * -EALREADY for neither, -EPERM for no snooze left
 */

int alarms_snooze(FAR struct alarms_store_s *store, FAR const char *app,
                  uint32_t id, uint32_t minutes, int64_t now);

/* Whatever is due by now goes off: up to ALARMS_LATE late it rings or is
 * announced, older it is missed; a ring ALARMS_RING old snoozes, or with
 * no snooze left ends as missed
 */

void alarms_due(FAR struct alarms_store_s *store,
                FAR const struct pnut_tz_s *tz, int64_t now);

/* The clock stepped (step seconds; 0 for a change of the zone): timers'
 * and snoozes' times, and when one went off, taken in this run move with
 * it, kept within 1 and ALARMS_AT_MAX; wall times follow the zone.  A
 * wall time that went off, by the clock as put back, more than
 * ALARMS_LATE before its time comes again, unless that time is more than
 * ALARMS_LATE past: the clock was ahead.  Then call alarms_due().
 */

void alarms_clock(FAR struct alarms_store_s *store, int64_t step,
                  FAR const struct pnut_tz_s *tz, int64_t now);

/* Whether any rings; when the store next needs a look, 0 for never */

bool alarms_ringing(FAR const struct alarms_store_s *store);
int64_t alarms_wake(FAR const struct alarms_store_s *store);

/* How long the timer waits for a wake at a time, from now (seconds and
 * nanoseconds): ALARMS_EARLY before it, then to it; ALARMS_ARM_MAX at most
 */

uint32_t alarms_delay(int64_t wake, int64_t now, long nsec);

/* The file's content: its length in buf, or -ENOSPC; and the store read
 * back from it, dropping what does not fit (-EINVAL for no such file)
 */

int alarms_encode(FAR const struct alarms_store_s *store, FAR uint8_t *buf,
                  size_t size);
int alarms_decode(FAR struct alarms_store_s *store, FAR const uint8_t *buf,
                  size_t len);

/* The largest file the store's max makes */

size_t alarms_file_max(FAR const struct alarms_store_s *store);

/* The file, written beside and renamed over; read, its ".new" if a crash
 * left only that: the length, or a negated errno (-ENOENT none)
 */

int alarms_write(FAR const char *path, FAR const uint8_t *buf, size_t len);
int alarms_read(FAR const char *path, FAR uint8_t *buf, size_t size);

#endif /* __PNUT_OS_SYSTEM_ALARMS_STORE_H */

/****************************************************************************
 * pnut-os/src/ui/ring.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_RING_H
#define __PNUT_OS_UI_RING_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

#include "pnut/alarms.pnut.h"
#include "pnut/alarms.topics.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Alarms ringing at once, kept; Time's answer awaited so long */

#define RING_MAX         4
#define RING_TIMEOUT_MS  3000

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct ui_s;
struct screen_class_s;

/* An alarm that rings: its app and id, its label (the owner's text: never
 * logged above debug), when it went off; whether it is a timer's, whether
 * it may be snoozed (its snooze on, fewer than three used; a timer's +1
 * min, fewer than three used)
 */

struct ring_alarm_s
{
  char app[65];
  uint32_t id;
  char label[65];
  int64_t at;
  bool timer;
  bool snooze;
};

/* The ringing screen's side of Time's alarms (proto/pnut/alarms.proto):
 * the alarm topic read, the alarms that ring now kept, the newest shown
 * full screen over every other (RFC 0037, layer 5), until Time says it
 * stopped, was snoozed or missed.  Any key or tap snoozes it, Enter or
 * the middle softkey held a second stops it (Clock-Ringing); a timer's,
 * the left softkey rings it again in a minute (+1 min, Time's Snooze of
 * one minute), any other key or tap stops it (clock.md, Timer ringing);
 * each asked once of Time with the Alarms client.  The topic keeps 4
 * events and a new reader gets the last one, however old: on the first,
 * on a gap in their count, and as the client connects, Time's List says
 * what rings.  Time vibrates while one rings (Haptics' alarm effect), not
 * the UI; no sound until Audio.
 */

struct ring_s
{
  FAR struct ui_s *ui;
  struct pnut_alarm_event_reader_s reader;
  bool reading;
  struct pnut_alarms_client_s client;
  bool open;
  bool connected;

  /* Those ringing, oldest first: the last is shown */

  struct ring_alarm_s alarms[RING_MAX];
  uint8_t count;

  /* The topic's last event's count; List's pages read so far, what they
   * found; another List owed once this one ends, or once connected
   */

  uint32_t seq;
  bool seen;
  bool listing;
  bool relist;
  bool stale;
  pnut_alarms_list_request_t page;
  struct ring_alarm_s found[RING_MAX];
  uint8_t nfound;

  /* A Stop or a Snooze asked of Time, not answered yet: one per ring, as
   * Time counts each Snooze
   */

  bool asked;
  char asked_app[65];
  uint32_t asked_id;
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

extern const struct screen_class_s g_scr_ring;

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Read the alarm topic and connect to Time's alarms (service); stop */

int ring_start(FAR struct ring_s *r, FAR struct ui_s *ui,
               FAR const char *service);
void ring_stop(FAR struct ring_s *r);

/* The ringing screen as the alarms stand: on top while one rings (the
 * newest), off once none does; once Home is there (the screen open)
 */

void ring_check(FAR struct ring_s *r);

/* A call came while an alarm rings (callscr.c): the one shown answered as
 * any key on its screen would answer it, a snooze (a timer's: stopped)
 */

void ring_snooze(FAR struct ring_s *r);

#endif /* __PNUT_OS_UI_RING_H */

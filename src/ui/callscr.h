/****************************************************************************
 * pnut-os/src/ui/callscr.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_UI_CALLSCR_H
#define __PNUT_OS_UI_CALLSCR_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/timer.h>

#include "pnut/contacts.pnut.h"
#include "pnut/telephony.pnut.h"
#include "pnut/telephony.topics.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* An answer awaited so long; the first draw of a call waits so long for
 * its name (the design note, 8.2: to spare a second redraw)
 */

#define CALLSCR_TIMEOUT_MS  5000
#define CALLSCR_NAME_MS     300

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct ui_s;
struct screen_class_s;

/* The call screen's side of Telephony's calls (RFC 0030; RFC 0037, layer
 * 5; the design note's 8.2): the call topic read, the call under way
 * shown full screen over every other, the alarm's ringing screen too,
 * until it ends.  The other end's number is CallInfo's, asked at each
 * new call and again when the topic says it is known; the name is
 * Contacts' Match on it.  Answer, HangUp go to Telephony.  The topic
 * keeps 4 events and a new reader gets the last one, however old: a call
 * under way is shown, one that ended before is not.
 */

struct callscr_s
{
  FAR struct ui_s *ui;
  struct pnut_telephony_call_reader_s reader;
  bool reading;
  struct pnut_telephony_client_s tel;
  bool tel_open;
  bool tel_up;
  struct pnut_contacts_client_s contacts;
  bool contacts_open;
  bool contacts_up;

  /* The topic's last event; the last call seen under way (0: none), whose
   * end may be shown
   */

  pnut_telephony_call_t call;
  uint32_t live;

  /* The other end, of the call live: its number as CallInfo gave it (never
   * logged above debug), its name as Match gave it (empty: none); a
   * CallInfo out, another owed after it (the number came meanwhile) or
   * once Telephony is reached; a Match out, of that number, another owed
   */

  char number[33];
  char name[65];
  bool asking;
  bool ask_owed;
  bool matching;
  bool match_owed;
  char matched[33];

  /* The first draw of a call waits for its name, CALLSCR_NAME_MS at most;
   * the minute's tick of a call answered
   */

  bool waiting;
  FAR struct pnut_timer_s *wait;
  FAR struct pnut_timer_s *minute;
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

extern const struct screen_class_s g_scr_call;

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Read the call topic and connect to Telephony (service) and Contacts;
 * stop
 */

int callscr_start(FAR struct callscr_s *cs, FAR struct ui_s *ui,
                  FAR const char *service);
void callscr_stop(FAR struct callscr_s *cs);

/* The call screen as the call stands: on top while one is under way, off
 * once it ended; once Home is there (the screen open)
 */

void callscr_check(FAR struct callscr_s *cs);

#endif /* __PNUT_OS_UI_CALLSCR_H */

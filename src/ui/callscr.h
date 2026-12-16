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
#include <time.h>

#include <pnut/compiler.h>
#include <pnut/timer.h>

#include "pnut/audio.pnut.h"
#include "pnut/contacts.pnut.h"
#include "pnut/haptics.pnut.h"
#include "pnut/telephony.pnut.h"
#include "pnut/telephony.topics.h"

#include "setting.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* An answer awaited so long; the first draw of a call waits so long for
 * its name (the design note, 8.2: to spare a second redraw)
 */

#define CALLSCR_TIMEOUT_MS  5000
#define CALLSCR_NAME_MS     300

/* The ring played again so often (never looped: a ring cannot outlive the
 * system UI); Call ended shown so long
 */

#define CALLSCR_RING_MS     2500
#define CALLSCR_ENDED_MS    5000

/* Telephony not reached so long after the UI started: a call the topic
 * left under way is taken as lost
 */

#define CALLSCR_REACH_MS    5000

/* The keypad's tones kept for the call, the last so many (shown, never
 * written anywhere nor logged: often a bank's or a voicemail's PIN)
 */

#define CALLSCR_TONES       32

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct ui_s;
struct screen_s;
struct screen_class_s;

/* The call screen's side of Telephony's calls (RFC 0030; RFC 0037, layer
 * 5; the design note's 8.2): the call topic read, the call under way
 * shown full screen over every other, the alarm's ringing screen too,
 * until it ends.  The other end's number is CallInfo's, asked at each
 * new call and again when the topic says it is known; the name is
 * Contacts' Match on it.  Answer, HangUp, Mute, Hold and the keypad's
 * tones (SendTones) go to Telephony; the ring to Audio and Haptics; the
 * call volume is Audio's setting volume.call, read and written through
 * Settings.  The topic keeps 4 events and a new reader gets the last one,
 * however old: a call under way is shown, one that ended before is not.
 * Once a call shown ends, Call ended shows for CALLSCR_ENDED_MS (none for
 * one missed or declined).
 */

struct callscr_s
{
  FAR struct ui_s *ui;
  struct pnut_telephony_call_reader_s reader;
  bool reading;
  struct pnut_telephony_client_s tel;
  bool tel_open;
  bool tel_up;
  FAR struct pnut_timer_s *reach; /* Telephony not reached yet */
  struct pnut_contacts_client_s contacts;
  bool contacts_open;
  bool contacts_up;
  struct pnut_audio_client_s audio;
  bool audio_open;
  struct pnut_haptics_client_s haptics;
  bool haptics_open;

  /* The topic's last event; the last call seen under way (0: none), whose
   * end may be shown
   */

  pnut_telephony_call_t call;
  uint32_t live;

  /* The calls seen under way, counted here (Telephony's ids start from 1
   * again when it restarts): an answer about another call than the one
   * it was asked for is dropped
   */

  uint32_t calls;

  /* The call whose Call ended is shown, and the one whose screen is over
   * (Call ended closed); its closing, after CALLSCR_ENDED_MS
   */

  uint32_t ended;
  uint32_t over;
  FAR struct pnut_timer_s *close;

  /* The ring: on while a call rings here, Do not disturb off; played
   * again every CALLSCR_RING_MS; the last sound's handle (0: none), a
   * Play out, the vibration on (or owed until Haptics is reached)
   */

  bool ringing;
  FAR struct pnut_timer_s *ring;
  uint32_t sound;
  bool playing;
  bool buzz_owed;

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
  uint32_t matched_call;

  /* The first draw of a call waits for its name, CALLSCR_NAME_MS at most;
   * the minute's tick of a call answered, at the minutes of the answered
   * time it was started for; that time by the wall clock, worked out once
   * for the topic's answered (0: not yet)
   */

  bool waiting;
  FAR struct pnut_timer_s *wait;
  FAR struct pnut_timer_s *minute;
  uint64_t minute_for;
  uint64_t answered_for;
  time_t answered_wall;

  /* The tile focused (Mute, Volume, Hold) */

  uint8_t focus;

  /* The call volume, 0 to 10, as the setting says, or as asked while
   * changes are out (-1: not known yet); the changes out; the setting
   * watched
   */

  int8_t volume;
  uint8_t volume_out;
  struct setting_s setting;
  struct setting_watch_s watch;
  bool watch_open;

  /* The keypad (PH21) over the call, and the tones sent from it in this
   * call
   */

  bool keypad;
  char tones[CALLSCR_TONES + 1];
};

/****************************************************************************
 * Public Data
 ****************************************************************************/

extern const struct screen_class_s g_scr_call;

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* Read the call topic, connect to Telephony (service) and Contacts,
 * watch the call volume; stop
 */

int callscr_start(FAR struct callscr_s *cs, FAR struct ui_s *ui,
                  FAR const char *service);
void callscr_stop(FAR struct callscr_s *cs);

/* The call screen as the call stands: on top while one is under way, off
 * once it ended; once Home is there (the screen open)
 */

void callscr_check(FAR struct callscr_s *cs);

/* For tests: a tile's value as drawn (0 Mute, 1 Volume, 2 Hold), and
 * whether it is drawn grey; whether the Keypad softkey is
 */

FAR const char *callscr_value(FAR struct screen_s *s, int tile);
bool callscr_tile_grey(FAR struct screen_s *s, int tile);
bool callscr_keypad_grey(FAR struct screen_s *s);

#endif /* __PNUT_OS_UI_CALLSCR_H */

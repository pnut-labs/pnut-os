/****************************************************************************
 * pnut-os/src/apps/clock/clockapp.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_CLOCK_CLOCKAPP_H
#define __PNUT_OS_APPS_CLOCK_CLOCKAPP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <pnut/language.h>
#include <pnut/module.h>
#include <pnut/tz.h>

#include "pnut/alarms.pnut.h"
#include "pnut/alarms.topics.h"
#include "pnut/time.topics.h"
#include "pnut/ui.pnut.h"

#ifdef CONFIG_LIBC_LOCALE_GETTEXT   /* The configuration: pnut/module.h's */
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The app's id (its service's name), and the services it uses: the
 * system UI, and Time's alarms (proto/pnut/alarms.proto)
 */

#define CLOCKAPP_ID       "org.pnut.clock"
#define CLOCKAPP_UI       "ui"
#define CLOCKAPP_ALARMS   "alarms"

/* The catalogue level it is built for: Form, Choice and Time are level
 * 3's
 */

#define CLOCKAPP_LEVEL    3

/* Its strings, English, translated in its own domain, its id (RFC 0037);
 * N_() marks one kept in a table, translated where it is used.  Without
 * gettext (the tests), the English.
 */

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  define _(s)            gettext(s)
#else
#  define _(s)            (s)
#endif

#ifndef N_
#  define N_(s)           s
#endif

#define NG_(s, p, n)      pnut_language_ngettext(s, p, n)

/* The alarms Clock keeps in Time (clock.md: 24 of an app's 32; the other
 * 8 are its timers): wall times that ring, ids 1 to 24.  Timers, which
 * count down, are its 8 saved ones, each with an id of its own in Time
 * from CLOCKAPP_TIMER_FIRST while it runs; the Alarms view leaves them
 * out.
 */

#define CLOCKAPP_MAX          24
#define CLOCKAPP_TIMER_FIRST  101
#define CLOCKAPP_TIMERS       8

/* A page of rows to the system UI, as ui.proto's UiList holds */

#define CLOCKAPP_ROWS     20

/* Its screens' ids, and its sheets': a sheet's differs from the screen
 * beneath
 */

#define CLOCKAPP_ALARMS_SCR   1   /* Alarms: a List (CL1) */
#define CLOCKAPP_EDIT_SCR     2   /* An alarm: a Form (CL2) */
#define CLOCKAPP_REPEAT_SCR   3   /* Its Repeat: a Form of 7 switches */
#define CLOCKAPP_WATCH_SCR    4   /* Stopwatch: a List (CL5) */
#define CLOCKAPP_TIMER_SCR    5   /* Timer: a List (CL4) */
#define CLOCKAPP_TIMER_EDIT   6   /* A timer: a Form */
#define CLOCKAPP_TIME_SHEET   11  /* The alarm's time (Cat-Time) */
#define CLOCKAPP_SNOOZE_SHEET 12  /* Snooze: a Choice */
#define CLOCKAPP_SOUND_SHEET  13  /* Sound: a Choice */
#define CLOCKAPP_ASK_SHEET    14  /* A Confirm */
#define CLOCKAPP_MINUTES_SHEET 15 /* A timer's minutes: a Number */

/* The Alarms list's last row, Add an alarm; the others are the alarms'
 * ids
 */

#define CLOCKAPP_ROW_ADD  1000

/* An alarm's Form's rows (CL2) */

#define CLOCKAPP_ROW_TIME    1
#define CLOCKAPP_ROW_REPEAT  2
#define CLOCKAPP_ROW_SOUND   3
#define CLOCKAPP_ROW_SNOOZE  4
#define CLOCKAPP_ROW_LABEL   5

/* The Options, each screen's own; the views are the header's (U-V), each
 * known by its screen's id
 */

#define CLOCKAPP_OPT_TOGGLE  1    /* Alarms: Turn on/off */
#define CLOCKAPP_OPT_DELETE  2    /* Alarms, an alarm: Delete alarm */
#define CLOCKAPP_OPT_SAVE    5    /* An alarm: Save */
#define CLOCKAPP_OPT_STOP    6    /* Stopwatch: Stop */
#define CLOCKAPP_OPT_RESET   7    /* Stopwatch: Reset */
#define CLOCKAPP_OPT_CANCEL  8    /* Timer: Cancel timer */
#define CLOCKAPP_OPT_DEL_TIMER 9  /* Timer, a timer: Delete timer */

/* What a Confirm asks */

#define CLOCKAPP_ASK_DELETE   1   /* Delete an alarm */
#define CLOCKAPP_ASK_DISCARD  2   /* Back from an alarm changed */
#define CLOCKAPP_ASK_RETRY    3   /* Time did not take it: again */
#define CLOCKAPP_ASK_DEL_TIMER 4  /* Delete a timer */
#define CLOCKAPP_ASK_DROP_TIMER 5 /* Back from a timer changed */

/* Snooze's choices: Off, then 5, 10 and 15 minutes (each up to 3 times),
 * their ids the minutes plus 1; and the snooze a new alarm has
 */

#define CLOCKAPP_SNOOZE_NEW   10

/* A new alarm's time, before the owner sets it */

#define CLOCKAPP_TIME_NEW     (7 * 60)

/* The texts of a row's detail and an alarm's label, as the records hold
 * them
 */

#define CLOCKAPP_LABEL    sizeof(((FAR pnut_alarm_t *)0)->label)

/* The stopwatch (CL5, clock.md): laps kept, its file in the app's data,
 * and its rows' ids: its total, then each lap's, 100 plus its number
 */

#define CLOCKAPP_LAPS          20
#define CLOCKAPP_WATCH_PATH    "/var/lib/apps/org.pnut.clock/data/stopwatch"
#define CLOCKAPP_ROW_TOTAL     1
#define CLOCKAPP_ROW_LAP       100

/* The timers (CL4, clock.md): their file in the app's data; a new one's
 * minutes and their range (the Number sheet's); its Form's rows.  On the
 * Timer list a timer's row is its id in Time, New timer last
 * (CLOCKAPP_ROW_ADD).
 */

#define CLOCKAPP_TIMERS_PATH   "/var/lib/apps/org.pnut.clock/data/timers"
#define CLOCKAPP_TIMER_NEW     5
#define CLOCKAPP_TIMER_MAX     1440
#define CLOCKAPP_ROW_MINUTES   1
#define CLOCKAPP_ROW_TLABEL    2

/* A timer's state */

#define CLOCKAPP_TIMER_IDLE     0 /* Not started */
#define CLOCKAPP_TIMER_RUNNING  1 /* Time rings it at end */
#define CLOCKAPP_TIMER_PAUSED   2 /* left to go, not in Time */
#define CLOCKAPP_TIMER_RINGING  3

/* A notification's action, as Time's program posts them (Clock 5,
 * src/system/alarms_post.h): the alarm opened, or its snooze stopped (the
 * Stop button)
 */

#define CLOCKAPP_NOTE_OPEN  1
#define CLOCKAPP_NOTE_STOP  2

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* An alarm as Clock shows it: Time's record, its own fields and Time's
 * state (proto/pnut/alarms.proto)
 */

struct clockapp_alarm_s
{
  uint32_t id;
  char label[CLOCKAPP_LABEL];
  bool on;
  uint16_t minute;                /* Its time: minutes since midnight */
  uint8_t days;                   /* Bit 0 Monday to bit 6 Sunday; 0 once */
  uint8_t snooze;                 /* Minutes; 0 off */
  bool ringing;
  int64_t next;                   /* When it goes off next; 0 none */
  int64_t until;                  /* Snoozed until; 0 not */
};

/* An alarm being edited (CL2): a copy, set in Time whole on Save */

struct clockapp_edit_s
{
  struct clockapp_alarm_s a;
  bool isnew;                     /* Add an alarm's: no id in Time yet */
  bool changed;                   /* Since it was opened */
  bool saving;                    /* A Set out */
  uint32_t row;                   /* The Form's row to focus */
};

/* The stopwatch (CL5): what ran before (base) and, running, since when,
 * wall-clock milliseconds; each lap's total as it was taken
 */

struct clockapp_watch_s
{
  bool running;
  int64_t start;                  /* This run's start, ms since 1970 */
  int64_t base;                   /* The runs before it, ms */
  uint8_t nlaps;
  int64_t laps[CLOCKAPP_LAPS];    /* The total at each lap, ms */
};

/* A saved timer (CL4): its label (none: its length names it), its
 * minutes; whether and how it runs.  While it runs, or rings, Time holds
 * it, an alarm counting down (its id CLOCKAPP_TIMER_FIRST plus its
 * slot): Time is the truth of it, what the app keeps a copy for the list.
 * Paused, Time holds nothing and the app the seconds left.
 */

struct clockapp_timer_s
{
  bool used;
  uint8_t state;                  /* CLOCKAPP_TIMER_* */
  uint16_t minutes;               /* 1 to CLOCKAPP_TIMER_MAX */
  char label[CLOCKAPP_LABEL];
  int64_t start;                  /* Running: since when, s since 1970 */
  int64_t end;                    /* ... it rings then (after +1 min, then) */
  uint32_t left;                  /* Paused: seconds to go */
};

/* A timer as Time's List says it is: there, ringing, when it rings */

struct clockapp_tgot_s
{
  bool there;
  bool ringing;
  int64_t end;
  uint16_t minutes;               /* Its length, if the app lost it */
  char label[CLOCKAPP_LABEL];
};

/* A timer being edited (its Form): a copy, kept whole on Save */

struct clockapp_tedit_s
{
  uint8_t slot;
  uint16_t minutes;
  char label[CLOCKAPP_LABEL];
  bool changed;
  uint32_t row;                   /* The Form's row to focus */
};

/* The app: its connections, the screen shown, the alarms read from Time,
 * and the requests (large, so in this state, which main() takes from the
 * heap)
 */

struct clockapp_s
{
  struct pnut_module_s module;    /* First */
  struct pnut_ui_client_s ui;
  struct pnut_alarms_client_s alarms;
  struct pnut_alarm_event_reader_s events;
  struct pnut_time_change_reader_s times;
  bool ui_open;
  bool alarms_open;
  bool events_open;
  bool times_open;
  bool welcomed;                  /* Welcome came: the first screen owed */
  bool hidden;                    /* Behind (Hidden), until Shown */
  bool leaving;
  uint16_t stream;
  uint8_t screen;                 /* The screen shown, or 0 */
  uint8_t view;                   /* Alarms or Stopwatch: Back's screen */
  uint8_t asking;                 /* What the Confirm shown asks, or 0 */
  uint32_t subject;               /* ... about which alarm */
  int ret;                        /* The program's exit */

  /* What Welcome said: started again, its place; the week's first day */

  bool resumed;
  uint8_t token[8];
  uint8_t ntoken;
  bool sunday;                    /* The region's week starts on Sunday */

  /* A notification of its own opened (Clock 5): what it asks, the alarm
   * it names, and whether a Stop waits for Time's alarms
   */

  uint8_t notified;               /* 0, or CLOCKAPP_NOTE_* */
  uint32_t notified_id;
  bool stop_owed;

  /* The phone's zone, from Time's topic (UTC until it says) */

  struct pnut_tz_s tz;

  /* The wall clock, in milliseconds since 1970: the computer's, or a
   * test's
   */

  CODE int64_t (*now)(FAR void *arg);
  FAR void *now_arg;

  /* The alarms, by their time, then id: read whole from Time whenever
   * they may have changed (its pages of 12), into got meanwhile
   */

  struct clockapp_alarm_s list[CLOCKAPP_MAX];
  uint8_t nlist;
  struct clockapp_alarm_s got[CLOCKAPP_MAX];
  uint8_t ngot;
  bool loaded;                    /* Read once at least */
  bool listing;                   /* A List out */
  bool again;                     /* ... and read again once done */
  bool unreadable;                /* Couldn't, shown */
  bool owed;                      /* The Alarms list, once read */
  FAR struct pnut_timer_s *retry; /* ... read again after */
  uint32_t focus;                 /* The row to focus: an alarm's id */

  /* The alarm edited */

  struct clockapp_edit_s edit;

  /* The stopwatch, its file, and its minute's timer while shown */

  struct clockapp_watch_s watch;
  FAR const char *watch_path;
  FAR struct pnut_timer_s *tick;

  /* The timers, by slot, their file, the timer for their rows while
   * shown; the one edited, the row to focus; Time's requests about them
   * out, how many were asked since the List out started (one read
   * meanwhile may be from before: not taken), and what that List found
   */

  struct clockapp_timer_s timers[CLOCKAPP_TIMERS];
  FAR const char *timers_path;
  FAR struct pnut_timer_s *ttick;
  struct clockapp_tedit_s tedit;
  uint32_t tfocus;
  uint32_t tshown[CLOCKAPP_TIMERS];  /* A running one's time left, shown */
  uint8_t tbusy;
  uint32_t tasked;
  uint32_t tasked_listing;
  bool tbusy_listing;
  struct clockapp_tgot_s tgot[CLOCKAPP_TIMERS];

  pnut_ui_show_request_t show;
  pnut_ui_rows_request_t rows;
  pnut_ui_update_request_t update;
  pnut_ui_resume_request_t resume;
  pnut_alarms_list_request_t ask;
  pnut_alarm_t set;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The app's module, to add to a loop: it connects to the system UI and
 * Time's alarms, opens, and shows the Alarms view
 */

void clockapp_init(FAR struct clockapp_s *d);

/* The wall clock: now's milliseconds, and seconds */

int64_t clockapp_now_ms(FAR struct clockapp_s *d);
int64_t clockapp_now(FAR struct clockapp_s *d);

/* Its words (clock_words.c): a time of day ("06:30"); the weekdays an
 * alarm repeats on, in the week's order ("Mon\xe2\x80\x93Fri",
 * "Sat, Sun", "Every day"; "" for none); an alarm's row's detail (its
 * repeat or state, then its label); a time of an instant in the zone;
 * the same to the second ("14:07:12"); a weekday's full name (0
 * Monday); a snooze ("10 min, up to 3 times", "Off"); a stopwatch's
 * exact time ("6:58.4", "1:02:03.4") and its minutes while running
 * ("12 min", "1 h 20 min")
 */

void clockapp_hhmm(unsigned int minute, FAR char *buf, size_t size);
void clockapp_days(uint8_t days, bool sunday, FAR char *buf, size_t size);
void clockapp_repeat(uint8_t days, bool sunday, FAR char *buf,
                     size_t size);
void clockapp_detail(FAR struct clockapp_s *d,
                     FAR const struct clockapp_alarm_s *a, int64_t now,
                     FAR char *buf, size_t size);
void clockapp_at(FAR struct clockapp_s *d, int64_t t, FAR char *buf,
                 size_t size);
void clockapp_at_seconds(FAR struct clockapp_s *d, int64_t t,
                         FAR char *buf, size_t size);
FAR const char *clockapp_weekday(int wday);
void clockapp_snooze(unsigned int minutes, FAR char *buf, size_t size);
void clockapp_exact(int64_t ms, FAR char *buf, size_t size);
void clockapp_minutes(int64_t ms, FAR char *buf, size_t size);

/* A text cut to fit a buffer at a character's start */

void clockapp_cut(FAR const char *text, FAR char *buf, size_t size);

/* The screens, each built into d->show (clock_alarms.c, clock_watch.c):
 * the Alarms list, focused on d->focus; an alarm's Form (d->edit); its
 * Repeat; the Time, Snooze and Sound sheets; a Confirm; the Stopwatch.
 * The app sends each as it is built; the tests draw them.
 */

void clockapp_build_alarms(FAR struct clockapp_s *d);
void clockapp_build_edit(FAR struct clockapp_s *d);
void clockapp_build_repeat(FAR struct clockapp_s *d);
void clockapp_build_time(FAR struct clockapp_s *d, unsigned int minute);
void clockapp_build_snooze(FAR struct clockapp_s *d);
void clockapp_build_sound(FAR struct clockapp_s *d);
void clockapp_build_confirm(FAR struct clockapp_s *d,
                            FAR const char *question,
                            FAR const char *detail,
                            FAR const char *confirm);
void clockapp_build_watch(FAR struct clockapp_s *d);

/* The app's parts, between its files: the Show built sent; the alarms
 * read again; its place given; the Alarms view shown; the alarms'
 * screens' inputs, typed text and pages.  A request to the system UI
 * answered with done: a refusal logged.  The header's views (U-V) given a
 * view's Show, the one shown marked; another view chosen shown.
 */

void clockapp_done(FAR struct pnut_ui_client_s *client, int status,
                   FAR const pnut_ui_reply_t *out,
                   FAR const pnut_error_t *err, FAR void *arg);
void clockapp_send(FAR struct clockapp_s *d);
void clockapp_list(FAR struct clockapp_s *d);
void clockapp_place(FAR struct clockapp_s *d);
void clockapp_show_alarms(FAR struct clockapp_s *d);
void clockapp_alarms_input(FAR struct clockapp_s *d,
                           FAR const pnut_ui_input_t *in);
void clockapp_alarms_text(FAR struct clockapp_s *d,
                          FAR const pnut_ui_text_t *in);
void clockapp_alarms_rows(FAR struct clockapp_s *d, uint32_t first);
void clockapp_views(FAR pnut_ui_show_request_t *in, uint8_t view);
void clockapp_view(FAR struct clockapp_s *d, uint32_t view);

/* A notification's action and its data, as Welcome or Notified give
 * them: kept (0), or -EINVAL for none of Clock's; then done: the alarm it
 * names shown, its snooze stopped first for Stop; and a Stop owed sent
 * once Time's alarms are reached
 */

int clockapp_notified(FAR struct clockapp_s *d, FAR const char *action,
                      FAR const uint8_t *data, size_t len);
void clockapp_note(FAR struct clockapp_s *d);
void clockapp_stop_owed(FAR struct clockapp_s *d);

/* The app's files (clock_watch.c): one read whole (its length, or a
 * negated errno), one written whole beside the old and renamed over it;
 * their numbers, little-endian
 */

ssize_t clockapp_file_read(FAR const char *path, FAR uint8_t *buf,
                           size_t size);
int clockapp_file_write(FAR const char *path, FAR const uint8_t *buf,
                        size_t len);
void clockapp_put64(FAR uint8_t *p, int64_t v);
int64_t clockapp_get64(FAR const uint8_t *p);

/* The stopwatch (clock_watch.c): read from its file (0, or a negated
 * errno: none read, it is reset), and its file written; its view shown,
 * its keys, a page of its rows, and its minute's timer stopped; its total
 * at a time, ms
 */

int clockapp_watch_load(FAR struct clockapp_s *d);
int clockapp_watch_save(FAR struct clockapp_s *d);
void clockapp_show_watch(FAR struct clockapp_s *d);
void clockapp_watch_input(FAR struct clockapp_s *d,
                          FAR const pnut_ui_input_t *in);
void clockapp_watch_rows(FAR struct clockapp_s *d, uint32_t first);
void clockapp_watch_idle(FAR struct clockapp_s *d);
int64_t clockapp_watch_total(FAR const struct clockapp_watch_s *w,
                             int64_t now);

/* The timers (clock_timer.c; CL4, clock.md's Clock 3): read from their
 * file (0, or a negated errno: none read) and written; what Time's List
 * found of them taken as the truth; the Timer view shown, its screens'
 * inputs, its Form's typed label, a page of its rows; its rows' timer
 * stopped; the Timer list, its Form, the minutes' Number sheet built
 * into d->show; a timer's row
 */

int clockapp_timers_load(FAR struct clockapp_s *d);
int clockapp_timers_save(FAR struct clockapp_s *d);
void clockapp_timers_sync(FAR struct clockapp_s *d);
void clockapp_show_timers(FAR struct clockapp_s *d);
bool clockapp_timer_screen(FAR struct clockapp_s *d,
                           FAR const pnut_ui_input_t *in);
void clockapp_timer_input(FAR struct clockapp_s *d,
                          FAR const pnut_ui_input_t *in);
void clockapp_timer_text(FAR struct clockapp_s *d,
                         FAR const pnut_ui_text_t *in);
void clockapp_timer_rows(FAR struct clockapp_s *d, uint32_t first);
void clockapp_timer_idle(FAR struct clockapp_s *d);
void clockapp_build_timers(FAR struct clockapp_s *d);
void clockapp_build_timer(FAR struct clockapp_s *d);
void clockapp_build_minutes(FAR struct clockapp_s *d, unsigned int minutes);
void clockapp_timer_row(FAR struct clockapp_s *d, uint8_t slot,
                        int64_t now_ms, FAR pnut_ui_row_t *row);

#endif /* __PNUT_OS_APPS_CLOCK_CLOCKAPP_H */

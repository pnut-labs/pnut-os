/****************************************************************************
 * pnut-os/src/apps/calendar/calapp.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_CALENDAR_CALAPP_H
#define __PNUT_OS_APPS_CALENDAR_CALAPP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include <pnut/language.h>
#include <pnut/module.h>
#include <pnut/tz.h>

#include "pnut/alarms.pnut.h"
#include "pnut/calendar.pb.h"
#include "pnut/time.topics.h"
#include "pnut/ui.pnut.h"

#include "calalert.h"
#include "calrepeat.h"
#include "calstore.h"

#ifdef CONFIG_LIBC_LOCALE_GETTEXT   /* The configuration: pnut/module.h's */
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The app's id (its service's name), and the services it uses: the system
 * UI, Time's alarms (T-A)
 */

#define CALAPP_ID        "org.pnut.calendar"
#define CALAPP_UI        "ui"
#define CALAPP_ALARMS    "alarms"

/* Its notifications (its manifest's channel), posted for it by Time as
 * each reminder's alarm goes off.  Opened, they start the app with the
 * action CALAPP_ACTION, its data the alarm's id, 4 bytes, least
 * significant first; any other action, or none, opens the reminder that
 * went off last.
 */

#define CALAPP_CHANNEL   "reminders"
#define CALAPP_ACTION    "alarm"

/* Its strings, English, translated in its own domain, its id (RFC 0037):
 * _() a text, C_() one in a context (a pattern, a name that is short in
 * English), NC_() one kept in a table and translated where used, NG_() a
 * plural.  Without gettext (the tests), the English.
 */

#ifndef _                         /* The system UI's tests have theirs */
#  ifdef CONFIG_LIBC_LOCALE_GETTEXT
#    define _(s)        gettext(s)
#  else
#    define _(s)        (s)
#  endif
#  define C_(c, s)      calapp_pgettext(c "\004" s, s)
#  define NC_(c, s)     c "\004" s
#  define NG_(s, p, n)  pnut_language_ngettext(s, p, n)
#endif

/* Its screens' ids */

#define CALAPP_DAY       1        /* A day's events: a List, or Empty */
#define CALAPP_EVENT     2        /* An event: Detail (C4) */
#define CALAPP_EDIT      3        /* New or edit: a Form (C6, C15) */
#define CALAPP_REMIND    4        /* A reminder: Detail (C9) */
#define CALAPP_SHEET     5        /* A sheet over any of them */
#define CALAPP_MONTH     6        /* A month: Month (C3) */

/* Its views, the header's (U-V): Day and Month, each known by its
 * screen's id
 */

#define CALAPP_VIEWS     2

/* Options' ids */

#define CALAPP_OPT_NEXT     1     /* Day: the next day */
#define CALAPP_OPT_PREV     2     /* ... the previous day */
#define CALAPP_OPT_TODAY    3
#define CALAPP_OPT_GOTO     4     /* ... Go to date: the Date sheet */
#define CALAPP_OPT_NEW      5     /* ... New event */
#define CALAPP_OPT_EDIT     6     /* Event: Edit */
#define CALAPP_OPT_DELETE   7     /* Event, Edit: Delete (asks first) */
#define CALAPP_OPT_SAVE     8     /* Edit: Save */
#define CALAPP_OPT_SNOOZE   9     /* Reminder: Snooze 10 min */
#define CALAPP_OPT_DISMISS  10    /* Reminder: Dismiss */

/* The Form's rows */

#define CALAPP_ROW_TITLE    1
#define CALAPP_ROW_ALL_DAY  2
#define CALAPP_ROW_STARTS   3
#define CALAPP_ROW_ENDS     4
#define CALAPP_ROW_REPEAT   5
#define CALAPP_ROW_REMIND   6
#define CALAPP_ROW_PLACE    7

/* What the sheet open asks (d->asking) */

#define CALAPP_ASK_GOTO        1  /* Date: Go to date */
#define CALAPP_ASK_START_DATE  2  /* Date, then Time: Starts */
#define CALAPP_ASK_START_TIME  3
#define CALAPP_ASK_END_DATE    4  /* ... Ends */
#define CALAPP_ASK_END_TIME    5
#define CALAPP_ASK_REPEAT      6  /* Choice */
#define CALAPP_ASK_REMIND      7  /* Choice */
#define CALAPP_ASK_DELETE      8  /* Confirm: delete, d->scope */
#define CALAPP_ASK_WHICH_DEL   9  /* Choice: which ones to delete (C14) */
#define CALAPP_ASK_WHICH_SAVE  10 /* Choice: which ones to change (C14) */
#define CALAPP_ASK_DISCARD     11 /* Confirm: Discard your changes? */
#define CALAPP_ASK_FAILED      12 /* Confirm: not saved, why */

/* Which ones (C14): the Choice sheet's items' ids */

#define CALAPP_SCOPE_ONE        1   /* Only this one */
#define CALAPP_SCOPE_FOLLOWING  2   /* This and following */
#define CALAPP_SCOPE_ALL        3   /* All of them */

/* Limits: a day's occurrences kept (the system UI keeps 200 rows, a page
 * 20 of them); a reminder snoozed (C9); the zone waited for before the
 * first screen, ms
 */

#define CALAPP_DAY_MAX   100
#define CALAPP_ROWS      20
#define CALAPP_SNOOZE    600
#define CALAPP_ZONE_WAIT 1000

/* A text as a row, an item or a sheet holds it */

#define CALAPP_TEXT      65

/****************************************************************************
 * Public Types
 ****************************************************************************/

struct calapp_s
{
  struct pnut_module_s module;    /* First */
  struct pnut_ui_client_s ui;
  struct pnut_alarms_client_s alarms;
  struct pnut_time_change_reader_s time;
  bool ui_open;
  bool alarms_open;
  bool time_open;
  bool welcomed;                  /* Welcome came: the first screen owed */
  bool zoned;                     /* The zone came, or was waited for */
  bool leaving;                   /* Leave sent */
  bool ending;                    /* Asked to stop: a sync waited for */
  uint16_t stream;
  uint8_t screen;                 /* CALAPP_DAY to _MONTH, or 0 */
  uint8_t view;                   /* CALAPP_DAY or CALAPP_MONTH */
  int ret;                        /* The program's exit */
  FAR struct pnut_timer_s *zone_wait;

  /* Where it keeps its events and its reminders' plan; the clock (NULL:
   * time()): the tests' own
   */

  FAR const char *path;
  FAR const char *plan_path;
  CODE time_t (*now)(void);

  /* What Welcome said: started again (its place), or for a notification
   * (its reminder: the alarm's id, 0 for none)
   */

  bool resumed;
  bool notified;
  uint32_t notified_alarm;
  pnut_ui_welcome_token_t token;

  /* The events, read at start; whether they could be */

  struct calstore_s store;
  bool loaded;

  /* The phone's zone, from Time's topic, and its name, which a new timed
   * event keeps
   */

  struct pnut_tz_s tz;
  char zone[41];

  /* The day shown (Month: the day focused), its occurrences (as many as
   * kept), the row to focus
   */

  uint32_t day;
  struct calrepeat_occ_s occs[CALAPP_DAY_MAX];
  uint16_t nocc;
  uint32_t focus;

  /* The occurrence open (Event), or the one a Form edits */

  struct calrepeat_occ_s occ;

  /* The Form: the event as it stands, as it was opened; the event's id (0
   * for a new one) and whether it repeated; the screen Back goes to
   */

  pnut_calendar_event_t edit;
  pnut_calendar_event_t orig;
  uint64_t editing;
  bool edit_repeats;
  uint8_t edit_from;
  uint32_t edit_row;              /* The row focused as it was shown */
  uint32_t edit_date;             /* The date chosen, for its Time sheet */

  /* The sheet open: what it asks; for a delete, which ones */

  uint8_t asking;
  uint8_t scope;

  /* The reminder shown (C9) */

  struct calalert_s remind;

  /* The reminders handed to Time: the plan, what a sync does to each
   * slot, one request at a time; a sync asked for while one runs runs
   * after it
   */

  struct calalert_plan_s plan;
  struct calalert_plan_s next;    /* A sync's new plan, worked out */
  struct calalert_s want[CALALERT_SLOTS];
  uint8_t ops[CALALERT_SLOTS];
  bool clear_all;                 /* Time may hold others: all removed */
  bool unclean;                   /* ... and they could not be */
  bool syncing;
  bool sync_again;
  uint8_t op;                     /* The slot whose request is out */

  pnut_ui_show_request_t show;
  pnut_ui_update_request_t update;
  pnut_ui_rows_request_t rows;
  pnut_ui_resume_request_t resume;
  pnut_alarm_t alarm;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The app's module, to add to a loop: it reads its events, connects to
 * the system UI and Time's alarms, opens, and shows the day
 */

void calapp_init(FAR struct calapp_s *d);

/* The time now, by the app's clock */

time_t calapp_now(FAR struct calapp_s *d);

/* The screens and sheets as the app sends them, built into d->show from
 * its state: the day d->day (its occurrences read again); the event
 * d->occ; the Form d->edit; the reminder d->remind, at now; a Confirm; a
 * Choice of the repeats or the reminders for d->edit, or of which ones
 * (C14) for d->occ (asking: CALAPP_ASK_WHICH_*); a Date or Time sheet.
 * Kept apart from sending, so that tests draw them.
 */

void calapp_build_day(FAR struct calapp_s *d);
void calapp_build_event(FAR struct calapp_s *d);
void calapp_build_edit(FAR struct calapp_s *d);
void calapp_build_remind(FAR struct calapp_s *d, time_t now);
void calapp_build_confirm(FAR struct calapp_s *d, uint8_t asking,
                          FAR const char *question, FAR const char *detail,
                          FAR const char *confirm);
void calapp_build_choice(FAR struct calapp_s *d, uint8_t asking);
void calapp_build_date(FAR struct calapp_s *d, uint8_t asking,
                       FAR const char *title, uint32_t date);
void calapp_build_time(FAR struct calapp_s *d, uint8_t asking,
                       FAR const char *title, uint32_t minutes);

/* The header's views (U-V): Day and Month given a view's Show, the one
 * shown marked
 */

void calapp_views(FAR pnut_ui_show_request_t *in, uint8_t view);

/* The Month view (calmonth.c; C3, the Month template): the month of
 * d->day, focused on it, built into d->show; a month's marks and a day's
 * events, as a Show or an Update gives them (the day's occurrences read
 * into d->occs); the month shown, its place given; an Update for the day
 * the grid's focus moved to; what the owner did on it
 */

void calapp_build_month(FAR struct calapp_s *d);
void calapp_month_of(FAR struct calapp_s *d, uint32_t day,
                     FAR pnut_ui_month_t *m);
void calapp_show_month(FAR struct calapp_s *d, uint32_t day);
void calapp_month_focused(FAR struct calapp_s *d, uint32_t day);

/* The Form's work (caledit.c): a new event on the day shown, or the
 * occurrence open edited; a row's text, switch, sheet answered; Save;
 * Back
 */

void calapp_edit_new(FAR struct calapp_s *d);
void calapp_edit_open(FAR struct calapp_s *d);
void calapp_edit_input(FAR struct calapp_s *d,
                       FAR const pnut_ui_input_t *in);
void calapp_edit_text(FAR struct calapp_s *d, FAR const pnut_ui_text_t *t);
bool calapp_edit_changed(FAR const struct calapp_s *d);
void calapp_edit_save(FAR struct calapp_s *d, uint8_t scope);

/* The app's sending and its screens (calapp.c), for caledit.c */

/* calapp_show_day() shows the view the owner is in on that day: the Day,
 * focused on an event, or the Month, focused on the day
 */

void calapp_send(FAR struct calapp_s *d);
void calapp_send_update(FAR struct calapp_s *d);
void calapp_place(FAR struct calapp_s *d);
void calapp_show_day(FAR struct calapp_s *d, uint32_t day, uint64_t focus);
void calapp_show_event(FAR struct calapp_s *d);
void calapp_failed(FAR struct calapp_s *d, int ret);
void calapp_sync(FAR struct calapp_s *d);
void calapp_ask_delete(FAR struct calapp_s *d);

/* The occurrence of an event (an id) that starts on a date, into occ:
 * false when there is none (the event gone, the date skipped)
 */

bool calapp_occurrence(FAR struct calapp_s *d, uint64_t id, uint32_t date,
                       FAR struct calrepeat_occ_s *occ);

/* The words (calwords.c): a context's translation; a text cut to fit
 * size, never inside a character (UTF-8), its length; a date ("Tue 22
 * Sep"), a time of day; an event's span on a day's row, its When, its
 * repeat, its reminder; how soon a reminder's occurrence starts ("In 10
 * minutes").  Each writes buf and returns it.
 */

FAR const char *calapp_pgettext(FAR const char *key, FAR const char *s);
size_t calapp_cut(FAR const char *text, FAR char *out, size_t size);
FAR char *calapp_date(uint32_t date, FAR char *buf, size_t size);
FAR char *calapp_clock(FAR const struct pnut_tz_s *tz, int64_t at,
                       FAR char *buf, size_t size);
uint32_t calapp_local_date(FAR const struct pnut_tz_s *tz, int64_t at);
FAR char *calapp_span(FAR const struct pnut_tz_s *tz,
                      FAR const pnut_calendar_event_t *ev,
                      FAR const struct calrepeat_occ_s *occ, uint32_t day,
                      FAR char *buf, size_t size);
FAR char *calapp_when(FAR const struct pnut_tz_s *tz,
                      FAR const pnut_calendar_event_t *ev,
                      FAR const struct calrepeat_occ_s *occ,
                      FAR char *buf, size_t size);
FAR char *calapp_repeat(FAR const pnut_calendar_event_t *ev, int repeat,
                        FAR const struct pnut_tz_s *tz, bool until,
                        FAR char *buf, size_t size);
FAR char *calapp_reminder(bool has, int32_t reminder, bool all_day,
                          FAR char *buf, size_t size);
FAR char *calapp_soon(FAR const struct pnut_tz_s *tz, time_t now,
                      FAR const struct calalert_s *a, FAR char *buf,
                      size_t size);
FAR const char *calapp_title(FAR const pnut_calendar_event_t *ev);

#endif /* __PNUT_OS_APPS_CALENDAR_CALAPP_H */

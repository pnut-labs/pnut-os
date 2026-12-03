/****************************************************************************
 * pnut-os/src/apps/reminders/remapp.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_REMINDERS_REMAPP_H
#define __PNUT_OS_APPS_REMINDERS_REMAPP_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#include <pnut/language.h>
#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/tz.h>

#include "pnut/alarms.pnut.h"
#include "pnut/reminders.pb.h"
#include "pnut/time.topics.h"
#include "pnut/ui.pnut.h"

#include "remalert.h"
#include "remlists.h"
#include "remstore.h"

#ifdef CONFIG_LIBC_LOCALE_GETTEXT   /* The configuration: pnut/module.h's */
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The app's id (its service's name), and the services it uses: the system
 * UI, Time's alarms (T-A)
 */

#define REMAPP_ID        "org.pnut.reminders"
#define REMAPP_UI        "ui"
#define REMAPP_ALARMS    "alarms"

/* Its notifications: a due reminder's, posted for it by Time's program as
 * its alarm goes off (reminders.md, Due alerts), on its manifest's
 * channel.  Opened, they start the app with REMAPP_ACTION_OPEN (Due now,
 * R6); their button, with REMAPP_ACTION_DONE (marked done); the data of
 * either the alarm's id, which is the reminder's, 4 bytes, least
 * significant first.
 */

#define REMAPP_CHANNEL      "due"
#define REMAPP_ACTION_OPEN  "alarm"
#define REMAPP_ACTION_DONE  "done"

/* Its strings, English, translated in its own domain, its id (RFC 0037):
 * _() a text, C_() one in a context (a pattern), NG_() a plural.
 * Without gettext (the tests), the English.
 */

#ifndef _                         /* The system UI's tests have theirs */
#  ifdef CONFIG_LIBC_LOCALE_GETTEXT
#    define _(s)        gettext(s)
#  else
#    define _(s)        (s)
#  endif
#  define C_(c, s)      remapp_pgettext(c "\004" s, s)
#  define NG_(s, p, n)  pnut_language_ngettext(s, p, n)
#endif

/* Its screens' ids */

#define REMAPP_LISTS     1        /* The lists (R1): a List */
#define REMAPP_VIEW      2        /* Today, Scheduled or a list (R2) */
#define REMAPP_DONE      3        /* Done (R7) */
#define REMAPP_EDIT      4        /* A reminder (R3): a Form */
#define REMAPP_ADD       5        /* Quick add (R5): a Form */
#define REMAPP_NAME      6        /* New list, Rename: a Form */
#define REMAPP_DUE       7        /* Due now (R6): Detail */
#define REMAPP_SHEET     8        /* A sheet over any of them */
#define REMAPP_UNREAD    9        /* The reminders not read: Empty */

/* What a view (R2) shows */

#define REMAPP_TODAY     1        /* Due today, and overdue */
#define REMAPP_SCHEDULED 2        /* Due after today */
#define REMAPP_LIST      3        /* A list's, not done */

/* The views of the header's menu (U-V): Today, Scheduled, Done */

#define REMAPP_VIEW_TODAY      1
#define REMAPP_VIEW_SCHEDULED  2
#define REMAPP_VIEW_DONE       3

/* Rows of their own, never a reminder's or a list's id */

#define REMAPP_ROW_TODAY      0xffffff01
#define REMAPP_ROW_SCHEDULED  0xffffff02
#define REMAPP_ROW_DONE_TODAY 0xffffff03

/* Options' ids */

#define REMAPP_OPT_NEW         1  /* New reminder: quick add (N) */
#define REMAPP_OPT_NEW_LIST    2  /* Lists: New list */
#define REMAPP_OPT_RENAME      3  /* ... Rename */
#define REMAPP_OPT_DELETE_LIST 4  /* ... Delete (asks first) */
#define REMAPP_OPT_DELETE      5  /* A view, the form: Delete reminder */
#define REMAPP_OPT_CLEAR       6  /* Done: Delete all done (asks first) */
#define REMAPP_OPT_SAVE        7  /* The form, a list's name: Save */
#define REMAPP_OPT_ADD         8  /* Quick add: Add */
#define REMAPP_OPT_MORE        9  /* ... the whole form */
#define REMAPP_OPT_LIST        10 /* ... Change list */
#define REMAPP_OPT_NO_DUE      11 /* The form: No due date */
#define REMAPP_OPT_SNOOZE_10   12 /* Due now: Snooze 10 minutes */
#define REMAPP_OPT_SNOOZE_60   13 /* ... 1 hour */
#define REMAPP_OPT_SNOOZE_DAY  14 /* ... until tomorrow 09:00 */
#define REMAPP_OPT_OPEN        15 /* ... Open the reminder */

/* The forms' rows */

#define REMAPP_ROW_TITLE     1
#define REMAPP_ROW_DUE       2
#define REMAPP_ROW_REPEAT    3
#define REMAPP_ROW_PRIORITY  4
#define REMAPP_ROW_LIST      5
#define REMAPP_ROW_LINE      6    /* Quick add's line */
#define REMAPP_ROW_NAME      7    /* A list's name */

/* Due now's items */

#define REMAPP_ITEM_TITLE    1

/* What the sheet open asks (d->asking) */

#define REMAPP_ASK_DATE         1 /* Date: the due day */
#define REMAPP_ASK_TIME_KIND    2 /* Choice: with a time or none */
#define REMAPP_ASK_TIME         3 /* Time: the due time */
#define REMAPP_ASK_REPEAT       4 /* Choice */
#define REMAPP_ASK_PRIORITY     5 /* Choice */
#define REMAPP_ASK_LIST         6 /* Choice */
#define REMAPP_ASK_DELETE       7 /* Confirm: a reminder, d->subject */
#define REMAPP_ASK_DELETE_LIST  8 /* Confirm: a list, d->subject */
#define REMAPP_ASK_CLEAR        9 /* Confirm: Delete all done */
#define REMAPP_ASK_DISCARD     10 /* Confirm: Discard your changes? */
#define REMAPP_ASK_SAID        11 /* Confirm: what went wrong; OK */

/* The Time kind's items, the Choice's for a repeat's and a priority's */

#define REMAPP_KIND_NONE     1    /* No time: alerts at 09:00 */
#define REMAPP_KIND_TIME     2

#define REMAPP_PRIO_HIGH     1
#define REMAPP_PRIO_NORMAL   2
#define REMAPP_PRIO_LOW      3

/* Limits: a view's rows (the system UI keeps 200, a page is 20); a text
 * as a row, an item or a sheet holds it; the zone waited for before the
 * first screen, ms
 */

#define REMAPP_ROWS      199      /* And Done today's */
#define REMAPP_PAGE      20
#define REMAPP_TEXT      65
#define REMAPP_ZONE_WAIT 1000

/* A row's tick in this visit of a view (it stays where it is until the
 * owner leaves the view: the List turns pages without telling the app)
 */

#define REMAPP_TICK_NONE    0
#define REMAPP_TICK_DONE    1     /* Done */
#define REMAPP_TICK_MOVED   2     /* A repeating one, moved to its next */
#define REMAPP_TICK_UNDONE  3     /* Done's: undone */

/* Why the app was opened for a notification */

#define REMAPP_NOTIFIED_OPEN  1   /* Due now */
#define REMAPP_NOTIFIED_DONE  2   /* Its button: marked done */

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A row of the view shown, as it was when shown: its reminder, and, ticked
 * in this visit, how; its due date (a repeating one's moves) and snooze
 * (a tick ends it) before, so that the box emptied again puts them back
 */

struct remapp_row_s
{
  uint64_t id;
  int64_t snoozed;
  uint32_t due_date;
  uint8_t tick;
};

/* A reminder's place in a view's order (the candidates, sorted) */

struct remapp_key_s
{
  uint64_t id;
  int64_t at;                     /* Completed, for Done */
  uint32_t date;                  /* 0 for none: last */
  int16_t minute;                 /* 1440 for none: last in its day */
  uint8_t rank;                   /* High 0, normal 1, low 2 */
};

/* The alarms Time holds for the app, and a sync's steps: one request at a
 * time, each a Set of a wanted alarm or a Cancel of one held
 */

struct remapp_op_s
{
  bool cancel;
  uint32_t id;
  uint8_t want;                   /* A Set's: its index in want[] */
};

struct remapp_s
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
  bool hidden;
  bool leaving;                   /* Leave sent */
  bool ending;                    /* Asked to stop: a sync waited for */
  uint16_t stream;
  uint8_t screen;                 /* REMAPP_LISTS to _DUE, or 0 */
  int ret;                        /* The program's exit */
  FAR struct pnut_timer_s *zone_wait;

  /* Where it keeps its reminders and its lists; the clock (NULL: time()):
   * the tests' own
   */

  FAR const char *path;
  FAR const char *lists_path;
  CODE time_t (*now)(void);

  /* What Welcome said: started again (its place), or for a notification
   * (REMAPP_NOTIFIED_*, its reminder); whether the region writes the
   * month first (quick add's 9/23)
   */

  bool resumed;
  uint8_t notified;
  uint64_t notified_id;
  pnut_ui_welcome_token_t token;
  bool month_first;

  /* The reminders and the lists, read at start: the store made (loaded);
   * a read that failed (unread), when the app says so, and neither writes
   * nor changes Time's alarms, lest what it could not read be lost
   */

  struct remstore_s store;
  pnut_reminders_lists_t lists;
  bool loaded;
  bool unread;

  /* The phone's zone, from Time's topic */

  struct pnut_tz_s tz;

  /* The view: what it shows, its list; its rows as they were shown, and
   * whether Done today's row follows them; the row to focus; Done's
   * list (0: all) and the screen its Back goes to
   */

  uint8_t what;
  uint32_t list;
  struct remapp_row_s rows[REMAPP_ROWS];
  uint16_t nrows;
  uint16_t done_today;            /* Done today's count, 0: no row */
  uint32_t focus;
  uint32_t lists_row;             /* The lists' row last acted on */
  uint32_t done_list;
  uint8_t done_back;
  struct remapp_key_s keys[REMSTORE_MAX];

  /* Due now (R6): the reminder, and the screen Close goes back to (0:
   * the app leaves, opened for it)
   */

  uint64_t due;
  uint8_t due_from;

  /* The forms: the reminder as it stands and as it was opened (id 0 for
   * a new one), the screen they go back to; quick add's line; a day
   * chosen, its time asked next.  A list's name, the list's id (0 for a
   * new one), the name as it was.
   */

  pnut_reminder_t edit;
  pnut_reminder_t orig;
  uint8_t edit_from;
  char line[REMAPP_TEXT];
  uint8_t read;                   /* What quick add read, REMPARSE_* */
  uint32_t edit_date;
  char name[REMLISTS_NAME + 1];
  char name_orig[REMLISTS_NAME + 1];
  uint32_t naming;

  /* The sheet open: what it asks, about what; the screen beneath */

  uint8_t asking;
  uint64_t subject;
  uint8_t beneath;

  /* The alarms handed to Time: wanted (the plan), held (List's), the
   * sync's steps; a sync asked for while one runs runs after it
   */

  pnut_alarm_t want[REMALERT_SLOTS];
  uint8_t nwant;
  pnut_alarm_t held[REMALERT_SLOTS];
  uint8_t nheld;
  struct remapp_op_s ops[2 * REMALERT_SLOTS];
  uint8_t nops;
  uint8_t op;
  bool syncing;
  bool sync_again;

  pnut_ui_show_request_t show;
  pnut_ui_update_request_t update;
  pnut_ui_rows_request_t rows_out;
  pnut_ui_resume_request_t resume;
  pnut_alarm_t alarm;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* The app's module, to add to a loop: it reads its reminders and lists,
 * connects to the system UI and Time's alarms, opens, and shows the lists
 */

void remapp_init(FAR struct remapp_s *d);

/* The time now, by the app's clock; the phone's date and minute of the
 * day in its zone
 */

time_t remapp_now(FAR struct remapp_s *d);
uint32_t remapp_today(FAR struct remapp_s *d);
int remapp_minute(FAR struct remapp_s *d);

/* The screens and sheets as the app sends them, built into d->show from
 * its state: the lists; the view (what, list), its rows taken anew when
 * fresh, else as shown; Done; the form d->edit; quick add; a list's name;
 * Due now (d->due); a Confirm; a Choice for asking; a Date or Time sheet;
 * the reminders not read.  Kept apart from sending, so that tests draw
 * them.
 */

void remapp_build_lists(FAR struct remapp_s *d);
void remapp_build_view(FAR struct remapp_s *d, bool fresh);
void remapp_build_done(FAR struct remapp_s *d, bool fresh);
void remapp_build_edit(FAR struct remapp_s *d);
void remapp_build_add(FAR struct remapp_s *d);
void remapp_build_name(FAR struct remapp_s *d);
void remapp_build_due(FAR struct remapp_s *d);
void remapp_build_confirm(FAR struct remapp_s *d, uint8_t asking,
                          FAR const char *question, FAR const char *detail,
                          FAR const char *confirm);
void remapp_build_choice(FAR struct remapp_s *d, uint8_t asking);
void remapp_build_date(FAR struct remapp_s *d, uint32_t date);
void remapp_build_time(FAR struct remapp_s *d, uint32_t minutes);
void remapp_build_unread(FAR struct remapp_s *d);

/* A view's row, and Done's, from the rows as shown */

void remapp_view_row(FAR struct remapp_s *d, FAR pnut_ui_row_t *row,
                     uint16_t i);

/* The app's sending and its screens (remapp.c), for remedit.c and
 * remsync.c
 */

void remapp_send(FAR struct remapp_s *d);
void remapp_send_update(FAR struct remapp_s *d);
void remapp_show_lists(FAR struct remapp_s *d, uint32_t focus);
void remapp_show_view(FAR struct remapp_s *d, uint8_t what, uint32_t list,
                      uint32_t focus);
void remapp_back_from_edit(FAR struct remapp_s *d);
void remapp_say(FAR struct remapp_s *d, FAR const char *question,
                FAR const char *detail);
void remapp_failed(FAR struct remapp_s *d, int ret);

/* The forms' work (remedit.c): quick add, with the view's list; a new
 * reminder, or one of the view opened, in the whole form; a list's name;
 * a row's text, a row opened, a sheet answered; Options; Back.  Whether
 * a form changed.
 */

void remapp_add_open(FAR struct remapp_s *d);
void remapp_edit_open(FAR struct remapp_s *d, uint64_t id);
void remapp_name_open(FAR struct remapp_s *d, uint32_t list);
void remapp_form_text(FAR struct remapp_s *d, FAR const pnut_ui_text_t *t);
void remapp_form_input(FAR struct remapp_s *d,
                       FAR const pnut_ui_input_t *in);
bool remapp_form_changed(FAR const struct remapp_s *d);
void remapp_form_back(FAR struct remapp_s *d);

/* The alarms (remsync.c): what Time holds made what the reminders want,
 * after every change and at start
 */

void remapp_sync(FAR struct remapp_s *d);

/* The words (remwords.c): a context's translation; a text cut to fit
 * size, never inside a character (UTF-8); a list's name (Inbox's in the
 * owner's language); a date ("Wed 23 Sep"), a day ("Mon 21"), a time of
 * day; a reminder's due as a view's row says it, as the form's Due row
 * does; its repeat ("every 3 days"); a priority's name; an instant's
 * date and minute in the zone.  Each writes buf and returns it.
 */

FAR const char *remapp_pgettext(FAR const char *key, FAR const char *s);
size_t remapp_cut(FAR const char *text, FAR char *out, size_t size);
FAR const char *remapp_list_name(FAR struct remapp_s *d, uint32_t list);
FAR char *remapp_date(uint32_t date, FAR char *buf, size_t size);
FAR char *remapp_day(uint32_t date, FAR char *buf, size_t size);
FAR char *remapp_clock(int minute, FAR char *buf, size_t size);
FAR char *remapp_due_words(FAR struct remapp_s *d,
                           FAR const pnut_reminder_t *r, bool list,
                           FAR char *buf, size_t size);
FAR char *remapp_due_row(FAR struct remapp_s *d,
                         FAR const pnut_reminder_t *r,
                         FAR char *buf, size_t size);
FAR char *remapp_repeat(FAR const pnut_reminder_t *r, int repeat,
                        FAR char *buf, size_t size);
FAR const char *remapp_priority(uint32_t priority);
uint32_t remapp_local_date(FAR const struct pnut_tz_s *tz, int64_t at,
                           FAR int *minute);

#endif /* __PNUT_OS_APPS_REMINDERS_REMAPP_H */

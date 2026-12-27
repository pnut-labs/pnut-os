/****************************************************************************
 * pnut-os/src/apps/weather/weatherapp.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_WEATHER_WEATHERAPP_H
#define __PNUT_OS_APPS_WEATHER_WEATHERAPP_H

/* The Weather app (RFC 0037; the note of 2026-12-18): the forecast of Here,
 * by Location's rough position, and of the places the owner saved, from
 * the service of weather_source.h.
 *
 *   weatherapp.c        its connections, the events, what it asks for
 *   weatherapp_show.c   its screens, but for the two below
 *   weatherapp_now.c    Now and Next 24 hours
 *
 * A screen is built whole from the state (weatherapp_build()), and what
 * differs from the one on the glass is sent: the headline, the chart, the
 * items and the rows that changed alone, in their places, so that the
 * owner's focus, page and open menu stay as they are.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/module.h>
#include <pnut/timer.h>
#include <pnut/tz.h>
#include <pnut/units.h>

#include "pnut/location.pnut.h"
#include "pnut/network.topics.h"
#include "pnut/time.topics.h"
#include "pnut/ui.pnut.h"

#include "appperm.h"
#include "weather.h"
#include "weather_fetch.h"
#include "weather_prefs.h"
#include "weather_store.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The services it uses, by their sockets' names */

#define WEATHERAPP_UI         "ui"
#define WEATHERAPP_LOCATION   "location"

/* The catalogue level of the headline, the chart, with the clock it may be
 * given, and the header's tag (RFC 0037): on a system UI below it, Now and
 * Next 24 hours are text
 */

#define WEATHERAPP_LEVEL_BLOCKS  6

/* Its screens, each its own id */

#define WEATHERAPP_NOW        1   /* Detail */
#define WEATHERAPP_HOURS      2   /* Detail: Next 24 hours, or tomorrow */
#define WEATHERAPP_DAYS       3   /* List: Next days */
#define WEATHERAPP_DAY        4   /* Detail: a later day */
#define WEATHERAPP_PLACES     5   /* List */
#define WEATHERAPP_ADD        6   /* Form: a place's name */
#define WEATHERAPP_FOUND      7   /* Choice: the places found */
#define WEATHERAPP_SETTINGS   8   /* Form */
#define WEATHERAPP_ABOUT      9   /* Detail */
#define WEATHERAPP_SCREENS    9

/* The sheets over them */

#define WEATHERAPP_BUSY       10  /* A search under way */
#define WEATHERAPP_NOTE       11  /* Something said: a Confirm */
#define WEATHERAPP_REMOVE     12  /* A place removed? */
#define WEATHERAPP_UNIT       13  /* A measure's unit: a Choice */

/* Options, the same ids on every screen */

#define WEATHERAPP_OPT_HOURS     1
#define WEATHERAPP_OPT_DAYS      2
#define WEATHERAPP_OPT_PLACES    3
#define WEATHERAPP_OPT_UPDATE    4
#define WEATHERAPP_OPT_SETTINGS  5
#define WEATHERAPP_OPT_ABOUT     6
#define WEATHERAPP_OPT_ADD       7
#define WEATHERAPP_OPT_TOP       8
#define WEATHERAPP_OPT_REMOVE    9

/* Now's items: the same in every state, so that each is replaced in its
 * place, the three that open something, or with no headline all six; "–"
 * for what the forecast does not have
 */

#define WEATHERAPP_ITEM_NOW      1
#define WEATHERAPP_ITEM_AIR      2
#define WEATHERAPP_ITEM_TONIGHT  3
#define WEATHERAPP_ITEM_TOMORROW 4
#define WEATHERAPP_ITEM_DAYS     5
#define WEATHERAPP_ITEM_DATA     6
#define WEATHERAPP_ITEM_ALLOW    7

/* Next 24 hours': the chart, or three notes and eight steps of three hours;
 * and where the data comes from
 */

#define WEATHERAPP_ITEM_SOURCE   1
#define WEATHERAPP_ITEM_RAIN     2
#define WEATHERAPP_ITEM_WIND     3
#define WEATHERAPP_ITEM_SUN      4
#define WEATHERAPP_ITEM_STEP     5
#define WEATHERAPP_STEPS         8
#define WEATHERAPP_STEP_HOURS    3
#define WEATHERAPP_ITEM_CHART    (WEATHERAPP_ITEM_STEP + WEATHERAPP_STEPS)

/* Next days' rows: a day's is its place from today, from 1; the credit,
 * which each page of the list ends with, the page's
 */

#define WEATHERAPP_ROW_CREDIT    100
#define WEATHERAPP_PAGE_DAYS     5     /* A page's days: a List shows six
                                        * rows a page (Cat-List) */

/* Places' rows: a place's is its id and one more */

#define WEATHERAPP_ROW_PLACE(id) ((id) + 1)
#define WEATHERAPP_ROW_ADD       (WEATHER_PLACES + 2)

/* Settings' rows: a measure's is its number after the first */

#define WEATHERAPP_ROW_HERE      1
#define WEATHERAPP_ROW_UNIT(m)   ((m) + 2)

/* Add a place's one row */

#define WEATHERAPP_ROW_WORDS     1

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* A permission, as far as the app has it from the owner in this run: from
 * DENIED on the app does without, and its screens say so
 */

enum weatherapp_perm_e
{
  WEATHERAPP_PERM_UNKNOWN = 0,    /* Not asked yet */
  WEATHERAPP_PERM_ASKED,          /* Its answer to come */
  WEATHERAPP_PERM_ALLOWED,
  WEATHERAPP_PERM_DENIED,         /* Settings alone changes it */
  WEATHERAPP_PERM_CLOSED,         /* Not answered: the sheet closed with
                                   * Back, now or earlier in this visit */
  WEATHERAPP_PERM_DUE,            /* ... to be asked again at the next need:
                                   * the owner came back to the app, or did
                                   * by hand what needs it; whether the
                                   * sheet comes is the system UI's to say */
  WEATHERAPP_PERM_AGAIN           /* ... asked again, its answer to come:
                                   * the screens stay as they are, as no
                                   * sheet may come */
};

/* Location, asked for Here's rough position */

enum weatherapp_loc_e
{
  WEATHERAPP_LOC_NONE = 0,
  WEATHERAPP_LOC_FINDING,         /* Asked, its answer to come */
  WEATHERAPP_LOC_FOUND,
  WEATHERAPP_LOC_NO_SIGNAL,       /* No position in its time */
  WEATHERAPP_LOC_NO_RECEIVER,
  WEATHERAPP_LOC_BUSY,
  WEATHERAPP_LOC_NO_ANSWER        /* Location not reached, or silent */
};

/* A search for a place */

enum weatherapp_find_e
{
  WEATHERAPP_FIND_NONE = 0,
  WEATHERAPP_FIND_ASKING,         /* The internet's permission first */
  WEATHERAPP_FIND_UNDER_WAY
};

/* What WEATHERAPP_NOTE says; from WEATHERAPP_NOTE_FAIL on, why a search
 * failed (enum weather_fail_e added)
 */

enum weatherapp_note_e
{
  WEATHERAPP_NOTE_NOTHING = 0,    /* No place of that name */
  WEATHERAPP_NOTE_OFFLINE,
  WEATHERAPP_NOTE_SHORT,          /* Fewer letters than a search takes */
  WEATHERAPP_NOTE_INTERNET,       /* Not allowed: where to allow it */
  WEATHERAPP_NOTE_POSITION,       /* ... the rough location */
  WEATHERAPP_NOTE_WAIT,           /* The last search not over yet */
  WEATHERAPP_NOTE_FULL,           /* WEATHER_PLACES saved */
  WEATHERAPP_NOTE_HERE,           /* Here is not removed */
  WEATHERAPP_NOTE_SAVE,           /* A change not saved, undone */
  WEATHERAPP_NOTE_FAIL
};

/* How the forecast of the place shown stands: the first of these that is so
 */

enum weatherapp_stands_e
{
  WEATHERAPP_STANDS_WELL = 0,
  WEATHERAPP_STANDS_OLD,
  WEATHERAPP_STANDS_ELSEWHERE,    /* Of another area than the phone's */
  WEATHERAPP_STANDS_UNPLACED,     /* No position: of the last area known */
  WEATHERAPP_STANDS_REFUSED,      /* No internet for Weather */
  WEATHERAPP_STANDS_FAILED        /* Not updated, the last time */
};

/* What the middle softkey does where a screen has an Empty in its place */

enum weatherapp_middle_e
{
  WEATHERAPP_MIDDLE_NONE = 0,
  WEATHERAPP_MIDDLE_AREA,         /* Use my area */
  WEATHERAPP_MIDDLE_AGAIN,        /* Try again, Update */
  WEATHERAPP_MIDDLE_PLACES,
  WEATHERAPP_MIDDLE_DAYS
};

/* What the app has of a place: its last good forecast (nothing given, for
 * none), and how the last fetch since went
 */

struct weatherapp_spot_s
{
  struct weather_s w;
  uint8_t fail;                   /* enum weather_fail_e */
  int64_t failed;                 /* When, UTC */
};

/* The app: its connections, what it knows, where the owner is, and the
 * requests it makes (large: main() takes it from the heap)
 */

struct weatherapp_s
{
  struct pnut_module_s module;    /* First */
  struct pnut_ui_client_s ui;
  struct pnut_location_client_s location;
  struct pnut_network_info_reader_s network;
  struct pnut_time_change_reader_s time;
  struct appperm_s perm;
  struct weather_fetch_s fetch;
  bool ui_open;
  bool location_open;
  bool network_open;
  bool time_open;
  bool fetch_open;
  bool welcomed;                  /* Welcome came: its screens shown */
  bool leaving;
  bool hidden;
  uint16_t stream;
  int ret;                        /* The program's exit */

  /* What the topics and Welcome say: a link carries traffic; the clock's
   * source and the phone's zone; the system's icons know the weather; the
   * system UI's catalogue level; the phone's units and decimal sign
   */

  bool online;
  uint8_t source;
  bool zoned;
  struct pnut_tz_s tz;
  bool icons;
  uint32_t level;
  struct pnut_units_s phone;

  /* The saved places and the settings, a change among them at once; kept,
   * as their file has them.  A job of its own writes it: unsaved, a change
   * no job has taken yet; saving, the job is queued or under way; tries,
   * how often in a row the file could not be written; untold, that the
   * changes were undone for it, which the owner is to be told; held, that
   * Here is on again so, though they had turned it off: nothing is asked
   * for it until they do
   */

  struct weather_prefs_s prefs;
  struct weather_prefs_s kept;
  bool unsaved;
  bool saving;
  uint8_t tries;
  bool untold;
  bool held;

  /* Each place's forecast, by its id */

  struct weatherapp_spot_s spots[WEATHER_PLACES + 1];

  /* Here's area: the last one known, this run's or its forecast's; how
   * asking Location goes; whether it is to be asked, for what is shown;
   * asked, and let go of before it answered
   */

  struct weather_place_s here;
  bool here_known;
  uint8_t loc;                    /* enum weatherapp_loc_e */
  bool locate;
  bool unplaced;

  /* The permissions, by appperm's kind less one; the kind of the one whose
   * answer the owner is giving, on its sheet or in Settings, 0 for none
   */

  uint8_t perms[APPPERM_KINDS];
  uint8_t answering;

  /* The place shown, and its forecast's fetch: by hand (Update), whether
   * one was answered since the owner came to it, and the place of the
   * one under way, WEATHERAPP_NO_FETCH for none
   */

  uint8_t place;
  bool force;
  bool tried;
  uint8_t fetching;

  /* A search: the text of its Form, the places it found */

  uint8_t find;                   /* enum weatherapp_find_e */
  char draft[WEATHER_WORDS_MAX + 1];
  struct weather_matches_s matches;

  /* Where the owner is: the screen; where Next 24 hours and About go
   * back to; Next 24 hours from tomorrow's start, and the window of its
   * chart they moved to, from 1, 0 for none; the later day; the days Next
   * days lists, fixed as it is opened; the row last used on each screen;
   * what an Empty's middle softkey does
   */

  uint8_t screen;
  uint8_t hours_from;
  uint8_t about_from;
  bool tomorrow;
  uint32_t window;
  uint32_t date;
  uint8_t ndays;
  uint32_t focus[WEATHERAPP_SCREENS + 1];
  uint8_t middle;                 /* enum weatherapp_middle_e */

  /* The sheet over it, 0 for none, and what it is about: a note (enum
   * weatherapp_note_e), a place's id, or a measure
   */

  uint8_t sheet;
  uint8_t about;

  /* The glass, as the system UI answered: the last Show, with the
   * Updates since; drawn, there is one; the sheet over it; one request
   * at a time
   */

  bool drawn;
  bool sending;
  uint8_t sheet_up;

  FAR struct pnut_timer_s *tick;  /* The next hour, or the next day */
  FAR struct pnut_timer_s *wait;  /* Location not reached yet */
  FAR struct pnut_timer_s *again; /* The loop's jobs were all taken, or
                                   * the settings not written */

  /* Where its files are, and the clock, UTC: the device's, or a test's */

  FAR const char *dir;
  CODE int64_t (*now)(FAR void *arg);
  FAR void *now_arg;

  pnut_ui_show_request_t show;
  pnut_ui_show_request_t sent;
  pnut_ui_update_request_t update;
  pnut_ui_resume_request_t resume;
};

#define WEATHERAPP_NO_FETCH  0xff

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: weatherapp_init
 *
 * Description:
 *   The app's module, to add to a loop with one worker of
 *   PNUT_FETCH_STACK bytes of stack and WEATHERAPP_JOBS jobs: it reads
 *   its files, connects to the system UI, follows the network and the
 *   time, and shows its screens.
 *
 ****************************************************************************/

#define WEATHERAPP_JOBS  4        /* A fetch or its file's write, one
                                   * cancelled the worker is not done with,
                                   * the settings' */

void weatherapp_init(FAR struct weatherapp_s *d);

/****************************************************************************
 * Name: weatherapp_finish
 *
 * Description:
 *   The places and settings the loop's worker had no time to write before
 *   the loop ended, or could not, written now: call it after
 *   pnut_loop_destroy().
 *
 * Returned Value:
 *   Zero (OK), or a negated errno value: the last change is lost.
 *
 ****************************************************************************/

int weatherapp_finish(FAR struct weatherapp_s *d);

/****************************************************************************
 * Name: weatherapp_build, weatherapp_build_sheet
 *
 * Description:
 *   The screen the owner is on, or the sheet over it, built into d->show
 *   from the state, as the app sends it: the screens' tests draw them.
 *
 ****************************************************************************/

void weatherapp_build(FAR struct weatherapp_s *d);
void weatherapp_build_sheet(FAR struct weatherapp_s *d);

/* What the state says ******************************************************/

/* The time, UTC; 0 while the clock is not set: no forecast's age is known
 * then, and none is shown or fetched
 */

int64_t weatherapp_clock(FAR struct weatherapp_s *d);

/* The place shown: a saved one, or Here, its area maybe not known yet;
 * whether there is one at all, false until the owner chose Here or saved
 * a place; its name as shown
 */

FAR const struct weather_place_s *
weatherapp_place(FAR struct weatherapp_s *d);
bool weatherapp_placed(FAR struct weatherapp_s *d);
FAR const char *weatherapp_name(FAR const struct weather_place_s *place);

/* What the app has of the place shown; its forecast's age now */

FAR struct weatherapp_spot_s *weatherapp_spot(FAR struct weatherapp_s *d);
int weatherapp_age(FAR struct weatherapp_s *d);

/* A permission, enum weatherapp_perm_e */

uint8_t weatherapp_perm(FAR const struct weatherapp_s *d, int kind);

/* The permission the forecast of the place shown goes without, by appperm's
 * kind: the rough location for Here, first, or the internet; 0 for none
 */

int weatherapp_off(FAR const struct weatherapp_s *d);

/* Whether an Update by hand is under way, with all it needs allowed or yet
 * to be asked
 */

bool weatherapp_updating(FAR const struct weatherapp_s *d);

/* Whether Next 24 hours has any hour to show, from now or tomorrow's */

bool weatherapp_hours(FAR struct weatherapp_s *d, bool tomorrow);

/* For the screens' files ***************************************************/

/* Parts of d->show: an item of a Detail, an option; an icon of the system's
 * set for a weather code, "" on a system UI that has none; the unit's
 * the owner chose
 */

FAR pnut_ui_item_t *weatherapp_item(FAR struct weatherapp_s *d, uint32_t id,
                                    FAR const char *label,
                                    FAR const char *value,
                                    FAR const char *icon);
void weatherapp_option(FAR struct weatherapp_s *d, uint32_t id);
FAR const char *weatherapp_icon(FAR struct weatherapp_s *d, uint8_t code,
                                bool day);
void weatherapp_units(FAR struct weatherapp_s *d,
                      FAR struct pnut_units_s *units);

/* How the forecast stands, enum weatherapp_stands_e; the line that says it,
 * "" for as it should be, or with busy, that it is being updated, if so:
 * "Old forecast · offline", "Couldn't update at 14:07"; "As of 13:40";
 * whose the times are, "Times in UTC+4", in brief "UTC+4", "" for a place
 * whose clocks are the phone's at the instant at, 0 for now, and for
 * WEATHERAPP_NO_ZONE, where a chart says it; the service's name for its
 * credit, with that
 */

#define WEATHERAPP_NO_ZONE  (-1)

uint8_t weatherapp_stands(FAR struct weatherapp_s *d);
FAR char *weatherapp_state(FAR struct weatherapp_s *d, bool busy,
                           FAR char *buf, size_t size);
FAR char *weatherapp_as_of(FAR struct weatherapp_s *d, FAR char *buf,
                           size_t size);
FAR char *weatherapp_zone(FAR struct weatherapp_s *d, int64_t at,
                          bool brief, FAR char *buf, size_t size);
FAR char *weatherapp_credit(FAR struct weatherapp_s *d, int64_t at,
                            FAR char *buf, size_t size);

/* Item id of a screen with the forecast's hours: how it stands, or its
 * time, over the credit (at: weatherapp_credit()'s).  Its time is there
 * always: by the credit, or in the line over it where a place's zone has
 * that room.
 */

void weatherapp_data(FAR struct weatherapp_s *d, int64_t at, uint32_t id);

/* Now and Next 24 hours, into d->show; the forecast's hours, or for Now
 * at least its days, are there
 */

void weatherapp_build_now(FAR struct weatherapp_s *d);
void weatherapp_build_hours(FAR struct weatherapp_s *d);

#endif /* __PNUT_OS_APPS_WEATHER_WEATHERAPP_H */

/****************************************************************************
 * pnut-os/src/apps/weather/weather_rules.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_WEATHER_WEATHER_RULES_H
#define __PNUT_OS_APPS_WEATHER_WEATHER_RULES_H

/* What a forecast says, as facts: its age, the weather now, the next
 * change, tonight, a day, a window of hours.  The words are
 * weather_words.h's.  Pure: the time is the caller's, the phone's clock,
 * UTC; every hour and date is the place's.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include <pnut/compiler.h>
#include <pnut/tz.h>

#include "weather.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A forecast is asked for again on opening when it is older than this;
 * says that it is old after the second; has only its days after the third
 */

#define WEATHER_FRESH_FOR    (1 * WEATHER_HOUR)
#define WEATHER_OLD_AFTER    (12 * WEATHER_HOUR)
#define WEATHER_HOURS_UNTIL  (48 * WEATHER_HOUR)

/* From this day of the forecast on, counted from 0, it is less sure */

#define WEATHER_LESS_SURE    5

/* Gusts said with a day: a near gale's, Beaufort 7, 13.9 m/s */

#define WEATHER_GUSTY        139

/* Tonight, by the place's clock */

#define WEATHER_NIGHT_FROM   18
#define WEATHER_NIGHT_TO     6

/* How far ahead the next change is looked for, in hours: so that its
 * time alone says which day's
 */

#define WEATHER_AHEAD        24

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* What falls, or that nothing does: a code's kind, in order of what is
 * said first when a day or a window has several
 */

enum weather_kind_e
{
  WEATHER_DRY = 0,
  WEATHER_DRIZZLE,
  WEATHER_SHOWERS,
  WEATHER_RAIN,
  WEATHER_SNOW,
  WEATHER_FREEZING,
  WEATHER_THUNDER,
  WEATHER_KINDS
};

enum weather_age_e
{
  WEATHER_AGE_NONE = 0,           /* No forecast, or no day of it left */
  WEATHER_AGE_NEW,                /* Up to 12 h: as it is */
  WEATHER_AGE_OLD,                /* Up to 48 h: "Old forecast" */
  WEATHER_AGE_DAYS                /* Older: only its days from today on */
};

/* The next change, within WEATHER_AHEAD hours */

enum weather_change_e
{
  WEATHER_CHANGE_NONE = 0,        /* Dry, and stays so */
  WEATHER_CHANGE_STARTS,          /* Dry; kind falls from at */
  WEATHER_CHANGE_TURNS,           /* Something falls; kind does from at */
  WEATHER_CHANGE_STOPS,           /* kind falls until at */
  WEATHER_CHANGE_STAYS            /* Something falls all the while, to at
                                   * and maybe on */
};

struct weather_change_s
{
  uint8_t change;                 /* enum weather_change_e */
  uint8_t kind;                   /* enum weather_kind_e */
  int64_t at;                     /* An hour's start; 0 for NONE */
};

/* Hours of the forecast in a row, and what they say */

struct weather_window_s
{
  int first;                      /* hours[]'s index */
  int count;                      /* 0: none of them in the forecast */
  int16_t high;
  int16_t low;

  /* What falls: the kind said, its strongest code, and from when until
   * when anything does.  Dry: kind WEATHER_DRY, code the sky of most of
   * the hours, the rest 0.
   */

  uint8_t kind;
  uint8_t code;
  int64_t from;                   /* The first wet hour's start */
  int64_t until;                  /* The last one's end */
  bool already;                   /* Wet from the window's own start */
  bool still;                     /* ... to its own end */
  bool broken;                    /* Dry for a third or more in between */
  uint16_t amount;                /* Tenths: mm of rain, cm of snow when
                                   * the kind is snow */
  int64_t most;                   /* The hour most of it falls in */
  uint8_t chance;                 /* The highest, or WEATHER_NO_CHANCE */

  /* The strongest wind, where from, the strongest gust and its hour */

  uint16_t wind;
  uint16_t dir;
  uint16_t gust;
  int64_t gust_at;

  /* The sun's risings and settings in it, 0 for none, and whether it is
   * up as the window starts
   */

  int64_t sunrise;
  int64_t sunset;
  bool day;
  bool sun;                       /* The forecast has the sun's times */
};

/* A day, as its row and its screen say it */

struct weather_day_facts_s
{
  uint32_t date;                  /* YYYYMMDD */
  uint8_t kind;
  uint16_t amount;                /* As a window's */
  bool gusty;                     /* WEATHER_GUSTY or more */
  bool less_sure;
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* A code: what falls with it, how strong it is among its kind (0 to 2),
 * and its icon, a name of the system's set ("wx-rain"); a code not known
 * is dry, and "wx-unknown"
 */

int weather_kind(uint8_t code);
int weather_strength(uint8_t code);
FAR const char *weather_icon(uint8_t code, bool day);

/* The forecast's age now, w NULL for none.  A clock set back since makes
 * it no older.
 */

int weather_age(FAR const struct weather_s *w, int64_t now);

/* Whether to ask for a new one as the app opens or a place is shown: none,
 * one older than WEATHER_FRESH_FOR, or one from the clock's future; never
 * while the clock is not set (now 0)
 */

bool weather_due(FAR const struct weather_s *w, int64_t now);

/* Whether the place's clock is its zone's, whose rule is then in tz: the
 * library knows the zone by its name, and it says what the service did for
 * its own now.  If not, the clock is the forecast's offset, all along.
 */

bool weather_zone(FAR const struct weather_s *w, FAR struct pnut_tz_s *tz);

/* The place's wall time at an instant, by its zone (weather_zone()), so
 * that hours after a change of the clocks are right, or else by the
 * forecast's offset; its offset then
 */

int32_t weather_local(FAR const struct weather_s *w, int64_t at,
                      FAR struct tm *tm);

/* The place's date now; and today's index in days[], or -1 when the
 * forecast has none for today
 */

uint32_t weather_date(FAR const struct weather_s *w, int64_t at);
int weather_today(FAR const struct weather_s *w, int64_t now);

/* Whether the sun is up at an instant, by the days' times; day, when the
 * forecast does not have them
 */

bool weather_is_day(FAR const struct weather_s *w, int64_t at);

/****************************************************************************
 * Name: weather_now
 *
 * Description:
 *   The weather now: what the service said it was, for the hour that is
 *   good; then the kept hour that now is in.
 *
 * Returned Value:
 *   False when the forecast's hours have passed (or there is none).
 *
 ****************************************************************************/

bool weather_now(FAR const struct weather_s *w, int64_t now,
                 FAR struct weather_now_s *out);

/* The next change from now on */

void weather_change(FAR const struct weather_s *w, int64_t now,
                    FAR struct weather_change_s *out);

/* The window of hours hours from the hour from is in; tonight's, from now
 * or WEATHER_NIGHT_FROM, the later, to WEATHER_NIGHT_TO: before that time
 * of the morning, the night under way
 */

void weather_window(FAR const struct weather_s *w, int64_t from, int hours,
                    FAR struct weather_window_s *out);
void weather_tonight(FAR const struct weather_s *w, int64_t now,
                     FAR struct weather_window_s *out);

/* When tomorrow starts there, UTC: its hours are the window from then */

int64_t weather_tomorrow(FAR const struct weather_s *w, int64_t now);

/* Day i of days[]; and, from day from on, the one whose weather is said
 * for them all ("snow on Mon"): the first of the kind said first, among
 * the days that are sure, else among the others; -1 with nothing to fall
 */

void weather_day_facts(FAR const struct weather_s *w, int i,
                       FAR struct weather_day_facts_s *out);
int weather_days_worst(FAR const struct weather_s *w, int from);

#endif /* __PNUT_OS_APPS_WEATHER_WEATHER_RULES_H */

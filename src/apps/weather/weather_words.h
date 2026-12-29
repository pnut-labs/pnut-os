/****************************************************************************
 * pnut-os/src/apps/weather/weather_words.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_WEATHER_WEATHER_WORDS_H
#define __PNUT_OS_APPS_WEATHER_WEATHER_WORDS_H

/* What the rules say (weather_rules.h) in the owner's language and units:
 * the texts of the app's screens but their titles, options and labels,
 * which are the screens' own.  Each writes into the caller's buffer and
 * returns it; WEATHER_TEXT_MAX holds any (an item's value,
 * pnut/ui.proto).  "" is nothing to say: that line is left out.  Times
 * are the place's, on a 24-hour clock, as Welcome's clock24 always is yet.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pnut/compiler.h>
#include <pnut/language.h>
#include <pnut/module.h>
#include <pnut/units.h>

#include "weather_fetch.h"
#include "weather_rules.h"

#ifdef CONFIG_LIBC_LOCALE_GETTEXT   /* The configuration: pnut/module.h's */
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define WEATHER_TEXT_MAX  65
#define WEATHER_TEMPS_MAX 17      /* A row's value (pnut/ui.proto) */

#define WEATHER_DEGREE_SIGN "\xc2\xb0"

/* The app's strings, English, translated in its own domain, its id (RFC
 * 0037), which main() names (textdomain()): _() a text, C_() one in a
 * context, N_() and NC_() one kept in a table and translated where used,
 * NG_() a plural.  Without gettext (most tests), the English.
 */

#ifndef _                         /* The system UI's tests have theirs */
#  ifdef CONFIG_LIBC_LOCALE_GETTEXT
#    define _(s)        gettext(s)
#  else
#    define _(s)        (s)
#  endif
#  define N_(s)         (s)
#  define C_(c, s)      weather_pgettext(c "\004" s, s)
#  define NC_(c, s)     c "\004" s
#  define NG_(s, p, n)  pnut_language_ngettext(s, p, n)
#endif

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/* C_()'s: key's translation, or s, its text */

FAR const char *weather_pgettext(FAR const char *key, FAR const char *s)
  format_like(2);

/* Words ********************************************************************/

/* A code's weather, short: "Light snow", "Sunny", by night "Clear"; one
 * not known "Unknown weather"
 */

FAR const char *weather_word(uint8_t code, bool day);

/* What falls (enum weather_kind_e, not WEATHER_DRY), as a line starts or
 * inside one: "Snow", "snow"
 */

FAR const char *weather_kind_word(int kind, bool inside);

/* Values *******************************************************************/

/* A temperature of the record's, "4°"; "–" when it was not given */

FAR char *weather_temp_text(FAR const struct pnut_units_s *units,
                            int16_t temp, FAR char *buf, size_t size);

/* The same as a number, for the system UI to write with the sign as its
 * unit (UiQuantity, UiSeries); and an hour's rain, whose decimals and unit,
 * with the space before it, are the owner's: none is 0, a little never is
 */

int32_t weather_temp_in(FAR const struct pnut_units_s *units, int16_t temp);
int32_t weather_rain_in(FAR const struct pnut_units_s *units, uint16_t rain);
void weather_rain_unit(FAR const struct pnut_units_s *units,
                       FAR uint32_t *decimals, FAR char *unit, size_t size);

/* A height in metres, "1650 m"; "" for WEATHER_NO_HEIGHT */

FAR char *weather_height_text(FAR const struct pnut_units_s *units,
                              int16_t height, FAR char *buf, size_t size);

/* A time there, "16:00"; a date, "Sat 19"; day i's name, "Today" or its
 * date; "Times in UTC+2", or in brief "UTC+2", for a place whose clocks
 * at an instant differ from the phone's, phone its offset then, else ""
 */

FAR char *weather_clock_text(FAR const struct weather_s *w, int64_t at,
                             FAR char *buf, size_t size);
FAR char *weather_date_text(uint32_t date, FAR char *buf, size_t size);
FAR char *weather_day_name(FAR const struct weather_s *w, int i,
                           int64_t now, FAR char *buf, size_t size);
FAR char *weather_zone_text(FAR const struct weather_s *w, int64_t at,
                            int32_t phone, bool brief, FAR char *buf,
                            size_t size);

/* Now's screen *************************************************************/

/* The bold line, the next change: "Rain from 16:00", "Snow until 20:00",
 * "Rain, 24 h or more"; dry for a day: the weather now
 */

FAR char *weather_change_text(FAR const struct weather_s *w, int64_t now,
                              FAR char *buf, size_t size);

/* "Feels 1° · wind 5 m/s W" */

FAR char *weather_feels_text(FAR const struct weather_now_s *now,
                             FAR const struct pnut_units_s *units,
                             FAR char *buf, size_t size);

/* The items, short enough for their line on screen in any language:
 * tonight, "0° · Rain 4 mm, stops 22:00"; a day, tomorrow, "6° 0° ·
 * Showers, gusts 14 m/s"; the days from day from to the last, "Sun 20 –
 * Sun 27 · snow on Mon", the date for a weekday there twice, "snow on 27"
 */

FAR char *weather_tonight_text(FAR const struct weather_s *w, int64_t now,
                               FAR const struct pnut_units_s *units,
                               FAR char *buf, size_t size);
FAR char *weather_day_line(FAR const struct weather_s *w, int i,
                           FAR const struct pnut_units_s *units,
                           FAR char *buf, size_t size);
FAR char *weather_days_text(FAR const struct weather_s *w, int from,
                            FAR char *buf, size_t size);

/* The days' screens ********************************************************/

/* A day's row: its detail, "Light snow 2 cm"; and its value, high and
 * low, "6° 0°", on the less sure days "~3° −2°", in WEATHER_TEMPS_MAX
 * bytes always
 */

FAR char *weather_day_detail(FAR const struct weather_s *w, int i,
                             FAR const struct pnut_units_s *units,
                             FAR char *buf, size_t size);
FAR char *weather_day_temps(FAR const struct weather_s *w, int i,
                            FAR const struct pnut_units_s *units,
                            FAR char *buf, size_t size);

/* A day's own screen: "2 mm · chance 65%", "W 8 m/s · gusts 14 m/s",
 * "Rises 08:08 · sets 15:54"
 */

FAR char *weather_day_rain(FAR const struct weather_s *w, int i,
                           FAR const struct pnut_units_s *units,
                           FAR char *buf, size_t size);
FAR char *weather_day_wind(FAR const struct weather_s *w, int i,
                           FAR const struct pnut_units_s *units,
                           FAR char *buf, size_t size);
FAR char *weather_day_sun(FAR const struct weather_s *w, int i,
                          FAR char *buf, size_t size);

/* A window's notes *********************************************************/

/* "16:00–22:00 · 4 mm, most at 19:00";
 * "W 5 m/s · gusts 12 m/s at 19:00"; "Sets 15:54 · rises 08:09"
 */

FAR char *weather_window_rain(FAR const struct weather_s *w,
                              FAR const struct weather_window_s *win,
                              FAR const struct pnut_units_s *units,
                              FAR char *buf, size_t size);
FAR char *weather_window_wind(FAR const struct weather_s *w,
                              FAR const struct weather_window_s *win,
                              FAR const struct pnut_units_s *units,
                              FAR char *buf, size_t size);
FAR char *weather_window_sun(FAR const struct weather_s *w,
                             FAR const struct weather_window_s *win,
                             FAR char *buf, size_t size);

/* A window's hours, a few at a time: the name of a step, its start, "16:00",
 * with the weekday on another day than now's, "Sat 01:00"; and what it
 * says, the temperature as it starts and the sky or what falls in it,
 * "4° · Rain 1 mm"
 */

FAR char *weather_step_name(FAR const struct weather_s *w, int64_t at,
                            int64_t now, FAR char *buf, size_t size);
FAR char *weather_step_text(FAR const struct weather_s *w,
                            FAR const struct weather_window_s *win,
                            FAR const struct pnut_units_s *units,
                            FAR char *buf, size_t size);

/* How it stands ************************************************************/

/****************************************************************************
 * Name: weather_state_text
 *
 * Description:
 *   The line that says the forecast is not what it should be, for the top
 *   of its screens: "Old forecast · offline", "3 days old",
 *   "Couldn't update at 14:07"; "" when there is nothing to say.
 *
 * Input Parameters:
 *   online - Whether the phone has a link (the network topic).
 *   fail   - The last fetch's answer (enum weather_fail_e), WEATHER_OK for
 *            none since the forecast came.
 *   failed - When it failed, by the phone's own clock and zone: seconds
 *            since 1970 with its offset added.
 *
 ****************************************************************************/

FAR char *weather_state_text(FAR const struct weather_s *w, int64_t now,
                             bool online, int fail, int64_t failed,
                             FAR char *buf, size_t size);

/* Why a fetch gave nothing, a sentence for an Empty screen or a sheet; ""
 * for WEATHER_OK
 */

FAR const char *weather_fail_text(int fail);

/* "5 places at most. Remove one first." */

FAR char *weather_full_text(FAR char *buf, size_t size);

#endif /* __PNUT_OS_APPS_WEATHER_WEATHER_WORDS_H */

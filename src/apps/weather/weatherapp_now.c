/****************************************************************************
 * pnut-os/src/apps/weather/weatherapp_now.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Now and Next 24 hours, on the templates there are today: a Detail's
 * items, as text.  They are drawn for a headline, a chart and the header's
 * tag (RFC 0037), which come with a later catalogue level: these two
 * functions alone change then.  Each has the same items in every state, so
 * that a new forecast replaces them in their places and the owner's focus
 * stays where it is; what the forecast does not have is a dash.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include "dates.h"
#include "weather_words.h"
#include "weatherapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define NOW_NONE   "\xe2\x80\x93"
#define NOW_DOT    " \xc2\xb7 "
#define NOW_OPENS  "chevron-right"

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static FAR const char *now_or_none(FAR const char *text)
{
  return text[0] != '\0' ? text : NOW_NONE;
}

/* "Tomorrow, Sat 19" */

static void now_tomorrow(FAR const struct weather_s *w, int64_t now,
                         FAR char *buf, size_t size)
{
  char day[32];

  snprintf(buf, size, C_("day", "Tomorrow, %s"),
           weather_date_text(dates_add(weather_date(w, now), 1), day,
                             sizeof(day)));
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* The headline's texts in its order, in two items: how the forecast
 * stands, or Now, over the temperature and the next change; the
 * forecast's time over the air.  Then tonight, tomorrow, the days after,
 * and the credit.  A forecast whose hours have passed has its days alone.
 */

void weatherapp_build_now(FAR struct weatherapp_s *d)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  int64_t now = weatherapp_clock(d);
  struct pnut_units_s units;
  struct weather_now_s cond;
  char label[WEATHER_TEXT_MAX];
  char text[WEATHER_TEXT_MAX];
  char more[WEATHER_TEXT_MAX];
  FAR const char *icon;
  int today = weather_today(w, now);

  weatherapp_units(d, &units);
  weatherapp_state(d, label, sizeof(label));
  if (weather_now(w, now, &cond))
    {
      weather_temp_text(&units, cond.temp, text, sizeof(text));
      strlcat(text, NOW_DOT, sizeof(text));
      strlcat(text, weather_change_text(w, now, more, sizeof(more)),
              sizeof(text));
      if (weather_feels_text(&cond, &units, more, sizeof(more))[0] == '\0')
        {
          strlcpy(more, weather_word(cond.code, cond.day), sizeof(more));
        }

      icon = weatherapp_icon(d, cond.code, cond.day);
    }
  else
    {
      weather_day_line(w, today, &units, text, sizeof(text));
      weather_day_wind(w, today, &units, more, sizeof(more));
      icon = weatherapp_icon(d, w->days[today].code, true);
    }

  weatherapp_item(d, WEATHERAPP_ITEM_NOW,
                  label[0] != '\0' ? label : _("Now"), text,
                  icon[0] != '\0' ? icon : NOW_OPENS);
  weatherapp_item(d, WEATHERAPP_ITEM_AIR,
                  weatherapp_as_of(d, label, sizeof(label)),
                  now_or_none(more), NOW_OPENS);
  weatherapp_item(d, WEATHERAPP_ITEM_TONIGHT, _("Tonight"),
                  now_or_none(weather_tonight_text(w, now, &units, text,
                                                   sizeof(text))),
                  NOW_OPENS);

  text[0] = '\0';
  if (today + 1 < WEATHER_DAYS)
    {
      weather_day_line(w, today + 1, &units, text, sizeof(text));
    }

  now_tomorrow(w, now, label, sizeof(label));
  weatherapp_item(d, WEATHERAPP_ITEM_TOMORROW, label, now_or_none(text),
                  NOW_OPENS);
  weatherapp_item(d, WEATHERAPP_ITEM_DAYS, _("Next days"),
                  now_or_none(weather_days_text(w, today + 2, text,
                                                sizeof(text))), NOW_OPENS);
  weatherapp_item(d, WEATHERAPP_ITEM_DATA, _("Forecast by"),
                  weatherapp_credit(d, false, text, sizeof(text)),
                  NOW_OPENS);

  weatherapp_option(d, WEATHERAPP_OPT_HOURS);
  weatherapp_option(d, WEATHERAPP_OPT_DAYS);
}

/* Where the data comes from and when, the chart's three notes, then the 24
 * hours by three: what the chart draws.  From now, or all of tomorrow.
 */

void weatherapp_build_hours(FAR struct weatherapp_s *d)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  int64_t now = weatherapp_clock(d);
  int64_t from = d->tomorrow ? weather_tomorrow(w, now) : now;
  struct weather_window_s win;
  struct weather_window_s step;
  struct pnut_units_s units;
  char label[WEATHER_TEXT_MAX];
  char text[WEATHER_TEXT_MAX];
  int64_t at;
  int i;

  weatherapp_units(d, &units);
  weather_window(w, from, WEATHERAPP_STEPS * WEATHERAPP_STEP_HOURS, &win);
  if (d->tomorrow)
    {
      now_tomorrow(w, now, d->show.title, sizeof(d->show.title));
    }
  else
    {
      strlcpy(d->show.title, _("Next 24 hours"), sizeof(d->show.title));
    }

  weatherapp_state(d, label, sizeof(label));
  weatherapp_credit(d, label[0] != '\0', text, sizeof(text));
  if (label[0] == '\0')
    {
      weatherapp_as_of(d, label, sizeof(label));
    }

  weatherapp_item(d, WEATHERAPP_ITEM_SOURCE, label, text, "");
  weatherapp_item(d, WEATHERAPP_ITEM_RAIN,
                  win.kind == WEATHER_SNOW ? C_("note", "Snow") :
                                             C_("note", "Rain"),
                  now_or_none(weather_window_rain(w, &win, &units, text,
                                                  sizeof(text))), "");
  weatherapp_item(d, WEATHERAPP_ITEM_WIND, C_("note", "Wind"),
                  now_or_none(weather_window_wind(w, &win, &units, text,
                                                  sizeof(text))), "");
  weatherapp_item(d, WEATHERAPP_ITEM_SUN, C_("note", "Sun"),
                  now_or_none(weather_window_sun(w, &win, text,
                                                 sizeof(text))), "");
  for (i = 0; i < WEATHERAPP_STEPS; i++)
    {
      at = w->start + (int64_t)win.first * WEATHER_HOUR +
           (int64_t)i * WEATHERAPP_STEP_HOURS * WEATHER_HOUR;
      weather_window(w, at, WEATHERAPP_STEP_HOURS, &step);
      weatherapp_item(d, WEATHERAPP_ITEM_STEP + i,
                      weather_step_name(w, at, now, label, sizeof(label)),
                      now_or_none(weather_step_text(w, &step, &units, text,
                                                    sizeof(text))),
                      step.count > 0 ?
                      weatherapp_icon(d, step.code, step.day) : "");
    }

  strlcpy(d->show.middle, _("Days"), sizeof(d->show.middle));
  weatherapp_option(d, WEATHERAPP_OPT_DAYS);
}

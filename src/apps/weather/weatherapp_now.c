/****************************************************************************
 * pnut-os/src/apps/weather/weatherapp_now.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Now and Next 24 hours.  Now is made in two ways from the same texts: with
 * a Detail's headline and the header's tag (RFC 0037, catalogue level 6),
 * and in items alone, as text, for an older system UI and for what those
 * blocks do not show; Next 24 hours as text, drawn for a chart.  Each has
 * the same items in every state, so that a new forecast replaces them in
 * their places and the owner's focus stays where it is; what the forecast
 * does not have is a dash.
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

/* The air now, or its weather when neither feels-like nor wind was given */

static void now_air(FAR const struct weather_now_s *cond,
                    FAR const struct pnut_units_s *units, FAR char *buf,
                    size_t size)
{
  if (weather_feels_text(cond, units, buf, size)[0] == '\0')
    {
      strlcpy(buf, weather_word(cond->code, cond->day), size);
    }
}

/* The headline: the icon for now, the temperature, the next
 * change, then how the forecast stands when there is that to say, the air,
 * the credit, and whose the times are for a place with clocks of its own.
 * All four are more lines than it has: the credit's then has the zone, in
 * short.  The forecast's time is the header's tag, the system UI's to
 * write.
 */

static void now_headline(FAR struct weatherapp_s *d,
                         FAR const struct weather_now_s *cond,
                         FAR const struct pnut_units_s *units)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  FAR pnut_ui_headline_t *h = &d->show.content.detail.headline;
  char zone[WEATHER_TEXT_MAX];
  int n = 0;

  d->show.which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;
  d->show.content.detail.has_headline = true;
  strlcpy(h->icon, weatherapp_icon(d, cond->code, cond->day),
          sizeof(h->icon));
  h->which_value = PNUT_UI_HEADLINE_NUMBER_TAG;
  h->value.number.value = weather_temp_in(units, cond->temp);
  strlcpy(h->value.number.unit, WEATHER_DEGREE_SIGN,
          sizeof(h->value.number.unit));
  weather_change_text(w, weatherapp_clock(d), h->bold, sizeof(h->bold));

  if (weatherapp_state(d, h->lines[n], sizeof(h->lines[n]))[0] != '\0')
    {
      n++;
    }

  now_air(cond, units, h->lines[n], sizeof(h->lines[n]));
  n++;
  strlcpy(h->lines[n], weather_source_find(w->source)->credit,
          sizeof(h->lines[n]));
  if (weatherapp_zone(d, n > 1, zone, sizeof(zone))[0] != '\0')
    {
      if (n > 1)
        {
          strlcat(h->lines[n], NOW_DOT, sizeof(h->lines[n]));
        }
      else
        {
          n++;
        }

      strlcat(h->lines[n], zone, sizeof(h->lines[n]));
    }

  h->lines_count = n + 1;

  d->show.has_tag = true;
  strlcpy(d->show.tag.text, C_("tag", "as of"), sizeof(d->show.tag.text));
  d->show.tag.has_at = true;
  d->show.tag.at     = w->fetched;
}

/* The same in two items: how the forecast stands, or Now, over the
 * temperature and the next change; the forecast's time over the air.
 * Without cond, its hours have passed: today's day.
 */

static void now_items(FAR struct weatherapp_s *d,
                      FAR const struct weather_now_s *cond,
                      FAR const struct pnut_units_s *units)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  int64_t now = weatherapp_clock(d);
  int today = weather_today(w, now);
  char label[WEATHER_TEXT_MAX];
  char text[WEATHER_TEXT_MAX];
  char more[WEATHER_TEXT_MAX];
  FAR const char *icon;

  if (cond != NULL)
    {
      weather_temp_text(units, cond->temp, text, sizeof(text));
      strlcat(text, NOW_DOT, sizeof(text));
      strlcat(text, weather_change_text(w, now, more, sizeof(more)),
              sizeof(text));
      now_air(cond, units, more, sizeof(more));
      icon = weatherapp_icon(d, cond->code, cond->day);
    }
  else
    {
      weather_day_line(w, today, units, text, sizeof(text));
      weather_day_wind(w, today, units, more, sizeof(more));
      icon = weatherapp_icon(d, w->days[today].code, true);
    }

  weatherapp_state(d, label, sizeof(label));
  weatherapp_item(d, WEATHERAPP_ITEM_NOW,
                  label[0] != '\0' ? label : _("Now"), text,
                  icon[0] != '\0' ? icon : NOW_OPENS);
  weatherapp_item(d, WEATHERAPP_ITEM_AIR,
                  weatherapp_as_of(d, label, sizeof(label)),
                  now_or_none(more), NOW_OPENS);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* The weather now, over tonight, tomorrow and the days after; in items,
 * the credit under them.  A forecast whose hours have passed has its days
 * alone: no headline.
 */

void weatherapp_build_now(FAR struct weatherapp_s *d)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  int64_t now = weatherapp_clock(d);
  struct pnut_units_s units;
  struct weather_now_s cond;
  char label[WEATHER_TEXT_MAX];
  char text[WEATHER_TEXT_MAX];
  int today = weather_today(w, now);
  bool hours = weather_now(w, now, &cond);
  bool headed = hours && d->level >= WEATHERAPP_LEVEL_BLOCKS;

  weatherapp_units(d, &units);
  if (headed)
    {
      now_headline(d, &cond, &units);
    }
  else
    {
      now_items(d, hours ? &cond : NULL, &units);
    }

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
  if (!headed)
    {
      weatherapp_item(d, WEATHERAPP_ITEM_DATA, _("Forecast by"),
                      weatherapp_credit(d, text, sizeof(text)), NOW_OPENS);
    }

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

  weatherapp_data(d, WEATHERAPP_ITEM_SOURCE);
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

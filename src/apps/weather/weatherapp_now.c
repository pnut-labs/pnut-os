/****************************************************************************
 * pnut-os/src/apps/weather/weatherapp_now.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Now and Next 24 hours, each made in two ways from the same texts: with a
 * Detail's headline, its chart and the header's tag (RFC 0037, catalogue
 * level 6), and in items alone, as text, for an older system UI, and Now
 * for a forecast whose hours have passed.  Each has the same items in every
 * state, so that a new forecast replaces them, the headline and the chart
 * in their places, and the owner's focus and menu stay as they are; what
 * the forecast does not have is a dash.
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

/* The chart: a point an hour, a day in a window, a time every three hours */

#define NOW_WINDOW      24
#define NOW_WINDOWS(n)  (((n) + NOW_WINDOW - 1) / NOW_WINDOW)
#define NOW_LABELS      3

/* Windows' notes, on the chart and as items: rain, wind, sun */

#define NOW_NOTES       3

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

/* The header's tag.  Over the headline: the forecast's time, the system
 * UI's to write.  Over the chart: how the forecast stands, in a word or two,
 * as the whole of it is under the chart, below the screen's end.  Over both,
 * instead, that it is being updated: at the same place on either screen.
 */

static void now_tag(FAR struct weatherapp_s *d, bool chart)
{
  FAR const struct weatherapp_spot_s *spot = weatherapp_spot(d);
  FAR pnut_ui_tag_t *tag = &d->show.tag;
  uint8_t stands = weatherapp_stands(d);
  FAR const char *text = "";

  if (weatherapp_updating(d))
    {
      text = C_("tag", "updating\xe2\x80\xa6");
    }
  else if (!chart)
    {
      text = C_("tag", "as of");
      tag->has_at = true;
      tag->at     = spot->w.fetched;
    }
  else if (stands == WEATHERAPP_STANDS_ELSEWHERE ||
           stands == WEATHERAPP_STANDS_UNPLACED)
    {
      text = C_("tag", "last area");
    }
  else if (stands == WEATHERAPP_STANDS_REFUSED ||
           spot->fail != WEATHER_OK ||
           (stands == WEATHERAPP_STANDS_OLD &&
            (!d->online || weatherapp_off(d) != 0)))
    {
      text = C_("tag", "not updated");
    }

  strlcpy(tag->text, text, sizeof(tag->text));
  d->show.has_tag = text[0] != '\0';
}

/* The headline: the icon for now, the temperature, the next change, then
 * how the forecast stands when there is that to say, the air when the bold
 * line has not said it, the credit, and whose the times are for a place
 * with clocks of its own.  All four are more lines than it has: the
 * credit's then has the zone, in short.
 */

static void now_headline(FAR struct weatherapp_s *d,
                         FAR const struct weather_now_s *cond,
                         FAR const struct pnut_units_s *units)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  FAR pnut_ui_headline_t *h = &d->show.content.detail.headline;
  char text[WEATHER_TEXT_MAX];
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

  if (weatherapp_state(d, false, h->lines[n],
                       sizeof(h->lines[n]))[0] != '\0')
    {
      n++;
    }

  now_air(cond, units, text, sizeof(text));
  if (strcmp(text, h->bold) != 0)
    {
      strlcpy(h->lines[n], text, sizeof(h->lines[n]));
      n++;
    }

  strlcpy(h->lines[n], weather_source_find(w->source)->credit,
          sizeof(h->lines[n]));
  if (weatherapp_zone(d, 0, n > 1, text, sizeof(text))[0] != '\0')
    {
      if (n > 1)
        {
          strlcat(h->lines[n], NOW_DOT, sizeof(h->lines[n]));
        }
      else
        {
          n++;
        }

      strlcat(h->lines[n], text, sizeof(h->lines[n]));
    }

  h->lines_count = n + 1;
  now_tag(d, false);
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

  weatherapp_state(d, true, label, sizeof(label));
  weatherapp_item(d, WEATHERAPP_ITEM_NOW,
                  label[0] != '\0' ? label : _("Now"), text,
                  icon[0] != '\0' ? icon : NOW_OPENS);
  weatherapp_item(d, WEATHERAPP_ITEM_AIR,
                  weatherapp_as_of(d, label, sizeof(label)),
                  now_or_none(more), NOW_OPENS);
}

/* A window's note i: its label, and its value in buf */

static FAR const char *now_note(FAR struct weatherapp_s *d,
                                FAR const struct weather_window_s *win,
                                FAR const struct pnut_units_s *units, int i,
                                FAR char *buf, size_t size)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;

  if (i == 0)
    {
      weather_window_rain(w, win, units, buf, size);
    }
  else if (i == 1)
    {
      weather_window_wind(w, win, units, buf, size);
    }
  else
    {
      weather_window_sun(w, win, buf, size);
    }

  if (buf[0] == '\0')
    {
      strlcpy(buf, NOW_NONE, size);
    }

  return i == 1 ? C_("note", "Wind") : i == 2 ? C_("note", "Sun") :
         win->kind == WEATHER_SNOW ? C_("note", "Snow") :
                                     C_("note", "Rain");
}

/* The first of a window's hours at which the place's clock is not the
 * phone's: whose times the window has is said for that one.  Its first
 * hour, for which nothing is said, if the two are the same all along.  It
 * has every hour there is room for, a forecast's or not.
 */

static int64_t now_apart(FAR struct weatherapp_s *d, int64_t from)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  struct tm tm;
  int32_t phone;
  int64_t at;
  int i;

  for (i = 0; i < NOW_WINDOW; i++)
    {
      at = from + (int64_t)i * WEATHER_HOUR;
      pnut_tz_local(&d->tz, (time_t)at, &tm, &phone);
      if (weather_local(w, at, &tm) != phone)
        {
          return at;
        }
    }

  return from;
}

/* The chart's clock is the place's: its zone, so that the hours after a
 * change of its clocks are right, or else the forecast's offset
 */

static void now_place_clock(FAR const struct weather_s *w,
                            FAR pnut_ui_chart_t *c)
{
  struct pnut_tz_s tz;

  if (weather_zone(w, &tz))
    {
      c->which_clock = PNUT_UI_CHART_ZONE_TAG;
      strlcpy(c->clock.zone, w->zone, sizeof(c->clock.zone));
    }
  else
    {
      c->which_clock = PNUT_UI_CHART_UTC_OFFSET_TAG;
      c->clock.utc_offset = w->offset;
    }
}

/* The chart of the forecast's hours in all: the temperature as a line,
 * rain, or snow melted, as bars, each window with its notes, the owner's
 * window first.  At its right where it is from, and that it is old, as
 * every screen says.  In the owner's time, or in the place's if the two are
 * apart in any of its windows: whose it is then, that window's first note
 * says, right under the hours; at the right it does not fit beside the days
 * in every language.  Every hour has both values (weather_check()).
 */

static void now_chart(FAR struct weatherapp_s *d,
                      FAR const struct weather_window_s *all,
                      FAR const struct pnut_units_s *units)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  FAR pnut_ui_chart_t *c = &d->show.content.detail.chart;
  FAR const char *credit = weather_source_find(w->source)->credit;
  FAR const struct weather_hour_s *hours = &w->hours[all->first];
  FAR pnut_ui_note_t *note;
  struct weather_window_s win;
  char zone[WEATHER_TEXT_MAX];
  int windows = NOW_WINDOWS(all->count);
  int64_t from;
  int i;
  int k;

  /* Fewer windows than the owner's: the last, as the system UI has it */

  if (d->window > (uint32_t)windows)
    {
      d->window = windows;
    }

  d->show.which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;
  d->show.content.detail.has_chart = true;
  c->id          = WEATHERAPP_ITEM_CHART;
  c->start       = w->start + (int64_t)all->first * WEATHER_HOUR;
  c->step        = WEATHER_HOUR;
  c->window      = NOW_WINDOW;
  c->shown       = d->window;
  c->label_every = NOW_LABELS;
  if (weatherapp_age(d) == WEATHER_AGE_NEW)
    {
      strlcpy(c->source, credit, sizeof(c->source));
    }
  else
    {
      snprintf(c->source, sizeof(c->source), _("Old \xc2\xb7 %s"), credit);
    }

  c->has_line = true;
  c->has_bars = true;
  strlcpy(c->line.unit, WEATHER_DEGREE_SIGN, sizeof(c->line.unit));
  weather_rain_unit(units, &c->bars.decimals, c->bars.unit,
                    sizeof(c->bars.unit));
  for (i = 0; i < all->count; i++)
    {
      c->line.values[i] = weather_temp_in(units, hours[i].temp);
      c->bars.values[i] = weather_rain_in(units, hours[i].rain);
    }

  c->line.values_count = all->count;
  c->bars.values_count = all->count;
  c->notes_count = windows;
  for (k = 0; k < windows; k++)
    {
      from = c->start + (int64_t)k * NOW_WINDOW * WEATHER_HOUR;
      weather_window(w, from, NOW_WINDOW, &win);
      weatherapp_zone(d, now_apart(d, from), false, zone, sizeof(zone));
      if (zone[0] != '\0')
        {
          now_place_clock(w, c);
        }

      c->notes[k].window      = k + 1;
      c->notes[k].notes_count = NOW_NOTES;
      for (i = 0; i < NOW_NOTES; i++)
        {
          note = &c->notes[k].notes[i];
          strlcpy(note->label, now_note(d, &win, units, i, note->value,
                                        sizeof(note->value)),
                  sizeof(note->label));
          if (i == 0 && zone[0] != '\0')
            {
              strlcat(note->label, NOW_DOT, sizeof(note->label));
              strlcat(note->label, zone, sizeof(note->label));
            }
        }
    }
}

/* What a window of the chart draws, in items: its three notes, then its
 * hours by three
 */

static void now_steps(FAR struct weatherapp_s *d,
                      FAR const struct weather_window_s *win,
                      FAR const struct pnut_units_s *units)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  struct weather_window_s step;
  char label[WEATHER_TEXT_MAX];
  char text[WEATHER_TEXT_MAX];
  FAR const char *name;
  int64_t at;
  int i;

  for (i = 0; i < NOW_NOTES; i++)
    {
      name = now_note(d, win, units, i, text, sizeof(text));
      weatherapp_item(d, WEATHERAPP_ITEM_RAIN + i, name, text, "");
    }

  for (i = 0; i < WEATHERAPP_STEPS; i++)
    {
      at = w->start + (int64_t)win->first * WEATHER_HOUR +
           (int64_t)i * WEATHERAPP_STEP_HOURS * WEATHER_HOUR;
      weather_window(w, at, WEATHERAPP_STEP_HOURS, &step);
      weatherapp_item(d, WEATHERAPP_ITEM_STEP + i,
                      weather_step_name(w, at, weatherapp_clock(d), label,
                                        sizeof(label)),
                      now_or_none(weather_step_text(w, &step, units, text,
                                                    sizeof(text))),
                      step.count > 0 ?
                      weatherapp_icon(d, step.code, step.day) : "");
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

/* The weather now, over tonight, tomorrow and the days after; in items,
 * the credit under them; last, what the forecast goes without as the owner
 * has not allowed it, and where to.  A forecast whose hours have passed has
 * its days alone: no headline.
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
                      weatherapp_credit(d, 0, text, sizeof(text)),
                      NOW_OPENS);
    }

  if (weatherapp_off(d) != 0)
    {
      weatherapp_item(d, WEATHERAPP_ITEM_ALLOW,
                      weatherapp_off(d) == APPPERM_INTERNET ?
                      _("Allow the internet in Settings") :
                      _("Allow location in Settings"),
                      _("Notifications, then Weather"), NOW_OPENS);
    }

  weatherapp_option(d, WEATHERAPP_OPT_HOURS);
  weatherapp_option(d, WEATHERAPP_OPT_DAYS);
}

/* The hours from now, on the chart two days of them, or all of tomorrow;
 * and where the data comes from, when, and how it stands: over the items,
 * with whose the times are, but under the chart, which is first and whose
 * notes say that
 */

void weatherapp_build_hours(FAR struct weatherapp_s *d)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  int64_t now = weatherapp_clock(d);
  int64_t from = d->tomorrow ? weather_tomorrow(w, now) : now;
  bool charted = d->level >= WEATHERAPP_LEVEL_BLOCKS;
  struct weather_window_s win;
  struct pnut_units_s units;

  weatherapp_units(d, &units);
  if (d->tomorrow)
    {
      now_tomorrow(w, now, d->show.title, sizeof(d->show.title));
    }
  else
    {
      strlcpy(d->show.title, _("Next 24 hours"), sizeof(d->show.title));
    }

  weather_window(w, from, d->tomorrow || !charted ? NOW_WINDOW :
                                                    WEATHER_HOURS, &win);
  if (charted)
    {
      if (!d->tomorrow)
        {
          /* Shorter than over the text: beside it are the tag and the
           * window's number
           */

          strlcpy(d->show.title, C_("title", "Next 24 h"),
                  sizeof(d->show.title));
        }

      now_chart(d, &win, &units);
      now_tag(d, true);
      weatherapp_data(d, WEATHERAPP_NO_ZONE, WEATHERAPP_ITEM_SOURCE);
    }
  else
    {
      weatherapp_data(d, now_apart(d, w->start + (int64_t)win.first *
                                                 WEATHER_HOUR),
                      WEATHERAPP_ITEM_SOURCE);
      now_steps(d, &win, &units);
    }

  strlcpy(d->show.middle, _("Days"), sizeof(d->show.middle));
  weatherapp_option(d, WEATHERAPP_OPT_DAYS);
}

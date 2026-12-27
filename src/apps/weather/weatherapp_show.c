/****************************************************************************
 * pnut-os/src/apps/weather/weatherapp_show.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The Weather app's screens, built from its state (weatherapp.h): Next
 * days, a later day, Places, a place's search and what it found, Settings,
 * About, the sheets over them, and what stands in a forecast's place while
 * there is none to show, which says why and what to do.  Now and Next 24
 * hours are weatherapp_now.c's.
 *
 * Every screen with a forecast names the service: Now in its headline,
 * Next 24 hours on its chart, those two as text and a day in an item, Next
 * days in a row at each page's foot, Places in its title.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include <pnut/daynames.h>

#include "dates.h"
#include "weather_words.h"
#include "weatherapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define SHOW_DOT      " \xc2\xb7 "
#define SHOW_DOTS     "\xe2\x80\xa6"
#define SHOW_OPENS    "chevron-right"

/* A place's name in the header's title, in characters at most: it is as
 * wide as its text, whatever is beside it, until the header cuts it itself
 */

#define SHOW_TITLE_CHARS  20

/* Here's kept forecast is of another area than this one from here on, a
 * quarter of a degree, 28 km north or south: its weather may differ
 */

#define SHOW_ELSEWHERE    (WEATHER_DEGREE / 4)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct show_option_s
{
  FAR const char *label;
  FAR const char *letter;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The options, by their ids: a letter means the same on every screen, and
 * none is one the key map steers with
 */

static const struct show_option_s g_show_options[] =
{
  { NULL, NULL },
  { N_("Next 24 hours"), "h" },
  { N_("Next days"), "y" },
  { N_("Places"), "p" },
  { N_("Update"), "u" },
  { N_("Settings"), "g" },
  { N_("About"), "i" },
  { N_("Add a place"), "n" },
  { N_("Move to top"), "t" },
  { N_("Remove"), "x" }
};

/* The units each measure may be shown in, PNUT_UNITS after the last */

static const uint8_t g_show_units[WEATHER_MEASURES][5] =
{
  { PNUT_UNIT_C, PNUT_UNIT_F, PNUT_UNITS },
  { PNUT_UNIT_MPS, PNUT_UNIT_KMH, PNUT_UNIT_MPH, PNUT_UNIT_KN, PNUT_UNITS },
  { PNUT_UNIT_MM, PNUT_UNIT_IN, PNUT_UNITS }
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A text cut at so many characters, or at the buffer's end, never inside
 * one: an ellipsis says so
 */

static FAR char *show_cut(FAR const char *text, int chars, FAR char *buf,
                          size_t size)
{
  size_t cut = 0;
  size_t len;
  int n = 0;

  for (len = 0; text[len] != '\0'; len++)
    {
      if (((uint8_t)text[len] & 0xc0) == 0x80)
        {
          continue;
        }

      if (n < chars && len + sizeof(SHOW_DOTS) <= size)
        {
          cut = len;              /* A character may start here: the cut */
        }

      n++;
    }

  if (n <= chars && len < size)
    {
      strlcpy(buf, text, size);
      return buf;
    }

  while (cut > 0 && text[cut - 1] == ' ')
    {
      cut--;
    }

  memcpy(buf, text, cut);
  strlcpy(buf + cut, SHOW_DOTS, size - cut);
  return buf;
}

/* A measure's name, and its unit's: the owner's own choice for Weather, or
 * the phone's
 */

static FAR const char *show_measure(int measure)
{
  return measure == WEATHER_TEMPERATURE ? _("Temperature") :
         measure == WEATHER_SPEED ? _("Wind") : _("Rain, snow, heights");
}

static FAR char *show_unit(FAR struct weatherapp_s *d, int measure,
                           FAR char *buf, size_t size)
{
  uint8_t unit = d->prefs.units[measure];
  FAR const struct pnut_units_s *phone = &d->phone;

  if (unit != WEATHER_UNIT_PHONE)
    {
      strlcpy(buf, pnut_unit_name(unit - 1), size);
      return buf;
    }

  snprintf(buf, size, _("The phone\xe2\x80\x99s \xc2\xb7 %s"),
           pnut_unit_name(measure == WEATHER_TEMPERATURE ?
                          phone->temperature :
                          measure == WEATHER_SPEED ? phone->speed :
                          phone->length));
  return buf;
}

/* A time of the phone's own clock and zone: "13:40", "17 Dec 13:40" on
 * another day, "17 Dec 2025" in another year
 */

static FAR char *show_stamp(FAR struct weatherapp_s *d, int64_t at,
                            FAR char *buf, size_t size)
{
  struct tm now;
  struct tm tm;

  pnut_tz_local(&d->tz, (time_t)weatherapp_clock(d), &now, NULL);
  pnut_tz_local(&d->tz, (time_t)at, &tm, NULL);
  if (tm.tm_year != now.tm_year)
    {
      snprintf(buf, size, C_("stamp", "%d %s %d"), tm.tm_mday,
               pnut_month_name(tm.tm_mon, PNUT_DAYNAME_SHORT),
               tm.tm_year + 1900);
    }
  else if (tm.tm_yday != now.tm_yday)
    {
      snprintf(buf, size, C_("stamp", "%d %s %02d:%02d"), tm.tm_mday,
               pnut_month_name(tm.tm_mon, PNUT_DAYNAME_SHORT), tm.tm_hour,
               tm.tm_min);
    }
  else
    {
      snprintf(buf, size, "%02d:%02d", tm.tm_hour, tm.tm_min);
    }

  return buf;
}

/* Why there is no position, in a word or two for a line, and in full */

static FAR const char *show_loc_word(uint8_t loc)
{
  return loc == WEATHERAPP_LOC_NO_SIGNAL ? C_("position", "no signal") :
         loc == WEATHERAPP_LOC_NO_RECEIVER ?
         C_("position", "no receiver") :
         loc == WEATHERAPP_LOC_BUSY ? C_("position", "busy") :
                                      C_("position", "no answer");
}

static FAR const char *show_loc_text(uint8_t loc)
{
  return loc == WEATHERAPP_LOC_NO_SIGNAL ?
         _("No satellites heard within a minute. By a window or outside "
           "works best.") :
         loc == WEATHERAPP_LOC_NO_RECEIVER ?
         _("The phone\xe2\x80\x99s satellite receiver "
           "isn\xe2\x80\x99t working.") :
         loc == WEATHERAPP_LOC_BUSY ?
         _("Other apps are using the position. Try again in a minute.") :
         _("The phone\xe2\x80\x99s Location isn\xe2\x80\x99t answering. "
           "Try again.");
}

static bool show_loc_failed(FAR const struct weatherapp_s *d)
{
  return d->loc >= WEATHERAPP_LOC_NO_SIGNAL;
}

static bool show_refused(FAR const struct weatherapp_s *d, int kind)
{
  return weatherapp_perm(d, kind) >= WEATHERAPP_PERM_DENIED;
}

/* What the app may not use, and where the owner allows it */

static FAR const char *show_off(int kind)
{
  return kind == APPPERM_INTERNET ?
         _("Weather can\xe2\x80\x99t use the internet") :
         _("Weather can\xe2\x80\x99t use your location");
}

static FAR const char *show_allow(void)
{
  return _("Allow it in Settings: Notifications, then Weather.");
}

/* Here's forecast is of an area far from where the phone is now */

static bool show_elsewhere(FAR const struct weatherapp_s *d)
{
  FAR const struct weather_s *w = &d->spots[WEATHER_HERE].w;
  int lat = w->lat - d->here.lat;
  int lon = w->lon - d->here.lon;

  return d->here_known &&
         (lat > SHOW_ELSEWHERE || lat < -SHOW_ELSEWHERE ||
          lon > SHOW_ELSEWHERE || lon < -SHOW_ELSEWHERE);
}

/* An Empty in the screen's place: what is the matter, what to do, and what
 * its middle softkey does
 */

static void show_empty(FAR struct weatherapp_s *d, FAR const char *icon,
                       FAR const char *heading, FAR const char *text,
                       uint8_t middle)
{
  FAR pnut_ui_show_request_t *in = &d->show;
  FAR pnut_ui_empty_t *e = &in->content.empty;

  in->which_content = PNUT_UI_SHOW_REQUEST_EMPTY_TAG;
  strlcpy(e->icon, icon, sizeof(e->icon));
  strlcpy(e->heading, heading, sizeof(e->heading));
  strlcpy(e->text, text, sizeof(e->text));
  d->middle = middle;
  in->middle_off = middle == WEATHERAPP_MIDDLE_NONE;
  strlcpy(in->middle, middle == WEATHERAPP_MIDDLE_AREA ? _("My area") :
                      middle == WEATHERAPP_MIDDLE_AGAIN ? _("Try again") :
                      middle == WEATHERAPP_MIDDLE_PLACES ? _("Places") :
                      middle == WEATHERAPP_MIDDLE_DAYS ? _("Days") : "",
          sizeof(in->middle));
}

/* No forecast to show for the place: why, the first thing missing first */

static void show_none(FAR struct weatherapp_s *d)
{
  FAR const struct weatherapp_spot_s *spot = weatherapp_spot(d);

  if (!weatherapp_placed(d))
    {
      show_empty(d, "weather", _("No place yet"),
                 _("Use your area, or add a place by name."),
                 WEATHERAPP_MIDDLE_AREA);
      return;
    }

  if (weatherapp_clock(d) == 0)
    {
      show_empty(d, "clock", _("Waiting for the time"),
                 _("Forecasts show once the phone knows what time it is."),
                 WEATHERAPP_MIDDLE_NONE);
      return;
    }

  if (weatherapp_off(d) != 0)
    {
      show_empty(d, weatherapp_off(d) == APPPERM_LOCATION ? "pin" :
                                                            "weather",
                 show_off(weatherapp_off(d)), show_allow(),
                 WEATHERAPP_MIDDLE_PLACES);
      return;
    }

  if (d->place == WEATHER_HERE)
    {
      if (d->held)
        {
          show_empty(d, "pin", _("No position"),
                     _("The forecast for Here needs your rough location."),
                     WEATHERAPP_MIDDLE_AREA);
          return;
        }

      if (!d->here_known && show_loc_failed(d))
        {
          show_empty(d, "pin", _("No position"), show_loc_text(d->loc),
                     WEATHERAPP_MIDDLE_AGAIN);
          return;
        }

      if (!d->here_known)
        {
          show_empty(d, "pin", _("Finding your area\xe2\x80\xa6"),
                     _("It can take a minute. By a window or outside works "
                       "best."), WEATHERAPP_MIDDLE_NONE);
          return;
        }
    }

  if (!d->online)
    {
      show_empty(d, "weather", _("No forecast yet"),
                 _("It comes when the phone is online."),
                 WEATHERAPP_MIDDLE_NONE);
    }
  else if (spot->fail != WEATHER_OK && d->tried)
    {
      show_empty(d, "weather", _("No forecast yet"),
                 weather_fail_text(spot->fail), WEATHERAPP_MIDDLE_AGAIN);
    }
  else
    {
      show_empty(d, "weather", _("Getting the forecast\xe2\x80\xa6"),
                 weather_source()->credit, WEATHERAPP_MIDDLE_NONE);
    }
}

/* Now's header: the places, once there are two to switch between */

static void show_views(FAR struct weatherapp_s *d)
{
  FAR pnut_ui_views_t *v = &d->show.views;
  FAR const struct weather_place_s *place;
  FAR pnut_ui_view_t *view;
  int i;

  if (d->prefs.count + d->prefs.here < 2)
    {
      return;
    }

  d->show.has_views = true;
  v->view = d->place + 1;
  for (i = d->prefs.here ? -1 : 0; i < d->prefs.count; i++)
    {
      place = i < 0 ? &d->here : &d->prefs.places[i];
      view  = &v->views[v->views_count++];
      view->id = place->id + 1;
      show_cut(weatherapp_name(place), WEATHER_NAME_MAX, view->label,
               sizeof(view->label));
      strlcpy(view->icon, i < 0 ? "pin" : "", sizeof(view->icon));
    }
}

static FAR pnut_ui_row_t *show_row(FAR struct weatherapp_s *d, uint32_t id,
                                   FAR const char *lead,
                                   FAR const char *title,
                                   FAR const char *detail)
{
  FAR pnut_ui_list_t *l = &d->show.content.list;
  FAR pnut_ui_row_t *row = &l->rows[l->rows_count++];

  d->show.which_content = PNUT_UI_SHOW_REQUEST_LIST_TAG;
  l->count = l->rows_count;
  row->id  = id;
  strlcpy(row->lead, lead, sizeof(row->lead));
  strlcpy(row->title, title, sizeof(row->title));
  strlcpy(row->detail, detail, sizeof(row->detail));
  return row;
}

static void show_value(FAR pnut_ui_row_t *row, FAR const char *value)
{
  row->which_value = PNUT_UI_ROW_TEXT_TAG;
  strlcpy(row->value.text, value, sizeof(row->value.text));
}

/* Next days: each page five days and the credit, with how the forecast
 * stands, or its time; on the second page, whose days are the less sure
 * ones, what their mark means
 */

static void show_days(FAR struct weatherapp_s *d)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  int64_t now = weatherapp_clock(d);
  int today = weather_today(w, now);
  struct pnut_units_s units;
  char name[WEATHER_TEXT_MAX];
  char text[WEATHER_TEXT_MAX];
  FAR pnut_ui_row_t *row;
  int i;

  weatherapp_units(d, &units);
  if (d->ndays > WEATHER_DAYS - today)
    {
      d->ndays = WEATHER_DAYS - today;    /* One has passed */
    }

  /* The middle softkey says Hours on the days that have them, Open on the
   * others: the system UI's, on a list with rows that act
   */

  if (weatherapp_hours(d, false))
    {
      strlcpy(d->show.middle, _("Hours"), sizeof(d->show.middle));
    }

  for (i = 0; i < d->ndays; i++)
    {
      weather_day_name(w, today + i, now, name, sizeof(name));
      weather_day_detail(w, today + i, &units, text, sizeof(text));
      row = show_row(d, i + 1, weatherapp_icon(d, w->days[today + i].code,
                                               true), name, text);
      show_value(row, weather_day_temps(w, today + i, &units, text,
                                        sizeof(text)));
      row->acts = i < 2 && weatherapp_hours(d, i == 1);
      if (i % WEATHERAPP_PAGE_DAYS == WEATHERAPP_PAGE_DAYS - 1 ||
          i == d->ndays - 1)
        {
          weatherapp_state(d, true, text, sizeof(text));
          if (text[0] == '\0' && i >= WEATHERAPP_PAGE_DAYS)
            {
              strlcpy(text, _("~ is less sure"), sizeof(text));
            }
          else if (text[0] == '\0')
            {
              weatherapp_as_of(d, text, sizeof(text));
            }

          show_row(d, WEATHERAPP_ROW_CREDIT + i / WEATHERAPP_PAGE_DAYS, "",
                   weather_source_find(w->source)->credit, text);
        }
    }

  weatherapp_option(d, WEATHERAPP_OPT_HOURS);
}

/* A later day's own figures: only shown, so its items take no focus */

static void show_day(FAR struct weatherapp_s *d, int i)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  FAR const struct weather_day_s *day = &w->days[i];
  struct weather_day_facts_s facts;
  struct pnut_units_s units;
  char high[PNUT_UNIT_TEXT_MAX];
  char low[PNUT_UNIT_TEXT_MAX];
  char text[WEATHER_TEXT_MAX];
  char date[32];

  weatherapp_units(d, &units);
  weather_day_facts(w, i, &facts);
  strlcpy(d->show.title, weather_date_text(facts.date, date, sizeof(date)),
          sizeof(d->show.title));
  strlcat(d->show.title, SHOW_DOT, sizeof(d->show.title));
  strlcat(d->show.title, show_cut(weatherapp_name(weatherapp_place(d)),
                                  SHOW_TITLE_CHARS - 6, text, sizeof(text)),
          sizeof(d->show.title));

  snprintf(text, sizeof(text), "%s, %s%s%s",
           weather_temp_text(&units, day->high, high, sizeof(high)),
           weather_temp_text(&units, day->low, low, sizeof(low)),
           facts.less_sure ? SHOW_DOT : "",
           facts.less_sure ? _("less sure") : "");
  weatherapp_item(d, 0, _("High, low"), text, "");
  weatherapp_item(d, 0, _("Weather"), weather_word(day->code, true), "");
  weather_day_rain(w, i, &units, text, sizeof(text));
  if (text[0] != '\0')
    {
      weatherapp_item(d, 0, facts.kind == WEATHER_SNOW ?
                            C_("note", "Snow") : C_("note", "Rain"), text,
                      "");
    }

  weather_day_wind(w, i, &units, text, sizeof(text));
  if (text[0] != '\0')
    {
      weatherapp_item(d, 0, C_("note", "Wind"), text, "");
    }

  weather_day_sun(w, i, text, sizeof(text));
  if (text[0] != '\0')
    {
      weatherapp_item(d, 0, C_("note", "Sun"), text, "");
    }

  weatherapp_data(d, 0, 0);
  d->show.middle_off = true;
}

/* A place's row: its weather now, by its kept forecast; nothing is fetched
 * for this list
 */

static void show_place(FAR struct weatherapp_s *d,
                       FAR const struct weather_place_s *place)
{
  FAR const struct weather_s *w = &d->spots[place->id].w;
  int64_t now = weatherapp_clock(d);
  bool here = place->id == WEATHER_HERE;
  bool used = !here || d->prefs.here;
  struct weather_now_s cond;
  struct pnut_units_s units;
  char text[WEATHER_TEXT_MAX];
  FAR const char *icon = "weather";
  FAR pnut_ui_row_t *row;
  bool known;

  weatherapp_units(d, &units);
  known = used && now != 0 &&
          (weather_age(w, now) == WEATHER_AGE_NEW ||
           weather_age(w, now) == WEATHER_AGE_OLD) &&
          weather_now(w, now, &cond);
  text[0] = '\0';
  if (used && now != 0)
    {
      weather_state_text(w, now, d->online, WEATHER_OK, 0, text,
                         sizeof(text));
    }

  if (!used)
    {
      strlcpy(text, _("Use my area"), sizeof(text));
    }
  else if (text[0] == '\0' && here)
    {
      strlcpy(text, _("Your area \xc2\xb7 a few km"), sizeof(text));
    }
  else if (text[0] == '\0' && known)
    {
      weather_change_text(w, now, text, sizeof(text));
    }
  else if (text[0] == '\0')
    {
      strlcpy(text, place->region, sizeof(text));
    }

  if (known && weatherapp_icon(d, cond.code, cond.day)[0] != '\0')
    {
      icon = weatherapp_icon(d, cond.code, cond.day);
    }

  row = show_row(d, WEATHERAPP_ROW_PLACE(place->id), here ? "pin" : icon,
                 weatherapp_name(place), text);
  row->acts = true;
  if (known)
    {
      show_value(row, weather_temp_text(&units, cond.temp, text,
                                        sizeof(text)));
    }
}

static void show_places(FAR struct weatherapp_s *d)
{
  FAR pnut_ui_row_t *row;
  int i;

  /* The page's number beside it leaves the title 154 px */

  snprintf(d->show.title, sizeof(d->show.title),
           C_("title", "Places \xc2\xb7 %s"), weather_source()->credit);
  show_place(d, &d->here);
  for (i = 0; i < d->prefs.count; i++)
    {
      show_place(d, &d->prefs.places[i]);
    }

  row = show_row(d, WEATHERAPP_ROW_ADD, "", _("Add a place"),
                 _("Search by name"));
  row->which_value = 0;
  row->trailer = PNUT_UI_ROW_TRAILER_CHEVRON;
  strlcpy(d->show.middle, C_("place", "Show"), sizeof(d->show.middle));
  weatherapp_option(d, WEATHERAPP_OPT_ADD);
  if (d->prefs.count > 1)
    {
      weatherapp_option(d, WEATHERAPP_OPT_TOP);
    }

  if (d->prefs.count > 0)
    {
      weatherapp_option(d, WEATHERAPP_OPT_REMOVE);
    }
}

static FAR pnut_ui_form_row_t *show_form_row(FAR struct weatherapp_s *d,
                                             uint32_t id, int kind,
                                             FAR const char *label)
{
  FAR pnut_ui_form_t *f = &d->show.content.form;
  FAR pnut_ui_form_row_t *row = &f->rows[f->rows_count++];

  d->show.which_content = PNUT_UI_SHOW_REQUEST_FORM_TAG;
  row->id   = id;
  row->kind = kind;
  strlcpy(row->label, label, sizeof(row->label));
  return row;
}

static void show_add(FAR struct weatherapp_s *d)
{
  FAR pnut_ui_form_row_t *row;

  strlcpy(d->show.title, _("Add a place"), sizeof(d->show.title));
  row = show_form_row(d, WEATHERAPP_ROW_WORDS,
                      PNUT_UI_FORM_ROW_KIND_TEXT, _("Its name"));
  row->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
  strlcpy(row->value.text, d->draft, sizeof(row->value.text));
}

/* The places found: the name, then the region and the height, which tell
 * two of a name apart
 */

static void show_found(FAR struct weatherapp_s *d)
{
  FAR pnut_ui_choice_t *c = &d->show.content.choice;
  FAR const struct weather_place_s *place;
  FAR pnut_ui_choice_item_t *item;
  struct pnut_units_s units;
  char text[WEATHER_TEXT_MAX];
  int i;

  weatherapp_units(d, &units);
  strlcpy(d->show.title, _("Which one?"), sizeof(d->show.title));
  d->show.which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
  for (i = 0; i < d->matches.count; i++)
    {
      place = &d->matches.places[i];
      item  = &c->items[c->items_count++];
      item->id = i + 1;
      show_cut(place->name, WEATHER_NAME_MAX, item->title,
               sizeof(item->title));

      /* The height whole, the region in what room it leaves */

      weather_height_text(&units, place->height, text, sizeof(text));
      show_cut(place->region, WEATHER_NAME_MAX, item->detail,
               sizeof(item->detail) - strlen(text) - strlen(SHOW_DOT));
      strlcat(item->detail, text[0] != '\0' && item->detail[0] != '\0' ?
                            SHOW_DOT : "", sizeof(item->detail));
      strlcat(item->detail, text, sizeof(item->detail));
    }

  snprintf(c->note, sizeof(c->note), _("Places: %s"),
           weather_source()->places);
}

static void show_settings(FAR struct weatherapp_s *d)
{
  FAR pnut_ui_form_row_t *row;
  int m;

  strlcpy(d->show.title, _("Settings"), sizeof(d->show.title));
  row = show_form_row(d, WEATHERAPP_ROW_HERE,
                      PNUT_UI_FORM_ROW_KIND_SWITCH,
                      _("Here uses my location"));
  row->which_value = PNUT_UI_FORM_ROW_ON_TAG;
  row->value.on = d->prefs.here;

  for (m = 0; m < WEATHER_MEASURES; m++)
    {
      row = show_form_row(d, WEATHERAPP_ROW_UNIT(m),
                          PNUT_UI_FORM_ROW_KIND_CHOICE, show_measure(m));
      row->which_value = PNUT_UI_FORM_ROW_TEXT_TAG;
      show_unit(d, m, row->value.text, sizeof(row->value.text));
    }
}

static void show_about(FAR struct weatherapp_s *d)
{
  FAR const struct weather_source_s *source = weather_source();

  strlcpy(d->show.title, _("About"), sizeof(d->show.title));
  weatherapp_item(d, 0, _("Forecast by"), source->credit, "");
  weatherapp_item(d, 0, _("Its licence"), source->licence, "");
  weatherapp_item(d, 0, _("Places"), source->places, "");
  d->show.middle_off = true;
}

/* A sheet that only says something: what, and what to do about it */

static void show_note(FAR struct weatherapp_s *d)
{
  FAR pnut_ui_confirm_t *c = &d->show.content.confirm;
  FAR const char *question = "";
  FAR const char *detail = "";

  switch (d->about)
    {
      case WEATHERAPP_NOTE_NOTHING:
        question = _("No place found");
        detail   = _("Check the spelling, or try a larger place nearby.");
        break;

      case WEATHERAPP_NOTE_OFFLINE:
        question = _("Search needs a connection");
        detail   = _("The places you saved work without one.");
        break;

      case WEATHERAPP_NOTE_SHORT:
        question = _("Type more of the name");
        detail   = _("Two letters at least.");
        break;

      case WEATHERAPP_NOTE_INTERNET:
        question = show_off(APPPERM_INTERNET);
        detail   = show_allow();
        break;

      case WEATHERAPP_NOTE_POSITION:
        question = show_off(APPPERM_LOCATION);
        detail   = show_allow();
        break;

      case WEATHERAPP_NOTE_WAIT:
        question = _("The last search isn\xe2\x80\x99t over yet");
        detail   = _("Try again in a moment.");
        break;

      case WEATHERAPP_NOTE_FULL:
        weather_full_text(c->question, sizeof(c->question));
        detail = _("On a place you no longer need: Options, Remove.");
        break;

      case WEATHERAPP_NOTE_HERE:
        question = _("Here isn\xe2\x80\x99t a saved place");
        detail   = _("To turn it off: Settings, Here uses my location.");
        break;

      case WEATHERAPP_NOTE_SAVE:
        question = _("Not saved");
        detail   = _("The phone\xe2\x80\x99s storage didn\xe2\x80\x99t "
                     "take the change, so it\xe2\x80\x99s undone. Try "
                     "again.");
        break;

      default:
        question = _("The search failed");
        detail   = weather_fail_text(d->about - WEATHERAPP_NOTE_FAIL);
        break;
    }

  if (question[0] != '\0')
    {
      strlcpy(c->question, question, sizeof(c->question));
    }

  strlcpy(c->detail, detail, sizeof(c->detail));
  strlcpy(c->confirm, _("OK"), sizeof(c->confirm));
}

/* A measure's units, the phone's first */

static void show_unit_sheet(FAR struct weatherapp_s *d)
{
  FAR pnut_ui_choice_t *c = &d->show.content.choice;
  FAR const uint8_t *unit = g_show_units[d->about];
  uint8_t chosen = d->prefs.units[d->about];
  int i;

  strlcpy(d->show.title, show_measure(d->about), sizeof(d->show.title));
  c->items_count = 1;
  c->items[0].id = WEATHER_UNIT_PHONE + 1;
  c->chosen = chosen + 1;
  strlcpy(c->items[0].title, _("As the phone\xe2\x80\x99s"),
          sizeof(c->items[0].title));
  for (i = 0; unit[i] != PNUT_UNITS; i++)
    {
      c->items[c->items_count].id = WEATHER_UNIT(unit[i]) + 1;
      strlcpy(c->items[c->items_count].title, pnut_unit_name(unit[i]),
              sizeof(c->items[0].title));
      c->items_count++;
    }
}

/* A row or an item the screen has: the one the owner last used, where the
 * Show puts the focus
 */

static uint32_t show_focus(FAR struct weatherapp_s *d)
{
  FAR const pnut_ui_show_request_t *in = &d->show;
  uint32_t id = d->focus[d->screen];
  int i;

  for (i = 0; in->which_content == PNUT_UI_SHOW_REQUEST_LIST_TAG &&
              i < in->content.list.rows_count; i++)
    {
      if (in->content.list.rows[i].id == id)
        {
          return id;
        }
    }

  for (i = 0; in->which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG &&
              i < in->content.detail.items_count; i++)
    {
      if (in->content.detail.items[i].id == id)
        {
          return id;
        }
    }

  for (i = 0; in->which_content == PNUT_UI_SHOW_REQUEST_FORM_TAG &&
              i < in->content.form.rows_count; i++)
    {
      if (in->content.form.rows[i].id == id)
        {
          return id;
        }
    }

  /* Next 24 hours starts on its chart, the first; as text, on its first
   * note, not on the credit
   */

  return in->which_content == PNUT_UI_SHOW_REQUEST_DETAIL_TAG &&
         d->screen == WEATHERAPP_HOURS && !in->content.detail.has_chart ?
         WEATHERAPP_ITEM_RAIN : 0;
}

/* A screen that shows the place's forecast: it, or why there is none */

static void show_forecast(FAR struct weatherapp_s *d)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  int age = weatherapp_age(d);
  int i;

  strlcpy(d->show.title,
          d->screen == WEATHERAPP_HOURS ? _("Next 24 hours") : "",
          sizeof(d->show.title));
  if (d->show.title[0] == '\0')
    {
      if (weatherapp_placed(d))
        {
          show_cut(weatherapp_name(weatherapp_place(d)), SHOW_TITLE_CHARS,
                   d->show.title, sizeof(d->show.title));
        }
      else
        {
          strlcpy(d->show.title, _("Weather"), sizeof(d->show.title));
        }
    }

  if (d->screen == WEATHERAPP_NOW)
    {
      show_views(d);
    }

  if (age == WEATHER_AGE_NONE)
    {
      show_none(d);
    }
  else if (d->screen == WEATHERAPP_NOW)
    {
      weatherapp_build_now(d);
    }
  else if (d->screen == WEATHERAPP_DAYS)
    {
      show_days(d);
    }
  else if (d->screen == WEATHERAPP_HOURS)
    {
      if (weatherapp_hours(d, d->tomorrow))
        {
          weatherapp_build_hours(d);
        }
      else
        {
          show_empty(d, "weather", _("Its hours have passed"),
                     _("This forecast has only its days left. A new one "
                       "comes when the phone is online."),
                     WEATHERAPP_MIDDLE_DAYS);
        }
    }
  else
    {
      i = d->date != 0 ? dates_days(d->date) - dates_days(w->date) : -1;
      if (i >= 0 && i < WEATHER_DAYS)
        {
          show_day(d, i);
        }
      else
        {
          show_empty(d, "weather", _("Not in this forecast"),
                     _("The new forecast has other days."),
                     WEATHERAPP_MIDDLE_DAYS);
        }

      return;                     /* No options: Back is Next days */
    }

  if (!weatherapp_placed(d))
    {
      weatherapp_option(d, WEATHERAPP_OPT_ADD);
    }
  else
    {
      weatherapp_option(d, WEATHERAPP_OPT_PLACES);
      weatherapp_option(d, WEATHERAPP_OPT_UPDATE);
    }

  if (d->screen == WEATHERAPP_NOW)
    {
      weatherapp_option(d, WEATHERAPP_OPT_SETTINGS);
      weatherapp_option(d, WEATHERAPP_OPT_ABOUT);
    }
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int64_t weatherapp_clock(FAR struct weatherapp_s *d)
{
  return d->zoned && weather_clock_set(d->source) ? d->now(d->now_arg) : 0;
}

bool weatherapp_placed(FAR struct weatherapp_s *d)
{
  return d->place != WEATHER_HERE || d->prefs.here;
}

FAR const struct weather_place_s *
weatherapp_place(FAR struct weatherapp_s *d)
{
  FAR const struct weather_place_s *place =
    weather_prefs_find(&d->prefs, d->place);

  return place != NULL ? place : &d->here;
}

FAR const char *weatherapp_name(FAR const struct weather_place_s *place)
{
  return place->id == WEATHER_HERE ? _("Here") : place->name;
}

FAR struct weatherapp_spot_s *weatherapp_spot(FAR struct weatherapp_s *d)
{
  return &d->spots[d->place];
}

int weatherapp_age(FAR struct weatherapp_s *d)
{
  int64_t now = weatherapp_clock(d);

  return now == 0 || !weatherapp_placed(d) ? WEATHER_AGE_NONE :
         weather_age(&weatherapp_spot(d)->w, now);
}

uint8_t weatherapp_perm(FAR const struct weatherapp_s *d, int kind)
{
  return d->perms[kind - APPPERM_INTERNET];
}

int weatherapp_off(FAR const struct weatherapp_s *d)
{
  return d->place == WEATHER_HERE && show_refused(d, APPPERM_LOCATION) ?
         APPPERM_LOCATION :
         show_refused(d, APPPERM_INTERNET) ? APPPERM_INTERNET : 0;
}

bool weatherapp_updating(FAR const struct weatherapp_s *d)
{
  return d->force && weatherapp_off(d) == 0;
}

bool weatherapp_hours(FAR struct weatherapp_s *d, bool tomorrow)
{
  FAR const struct weather_s *w = &weatherapp_spot(d)->w;
  int64_t now = weatherapp_clock(d);
  int age = weatherapp_age(d);

  return (age == WEATHER_AGE_NEW || age == WEATHER_AGE_OLD) &&
         (!tomorrow || weather_tomorrow(w, now) <
                       w->start + WEATHER_HOURS * WEATHER_HOUR);
}

FAR pnut_ui_item_t *weatherapp_item(FAR struct weatherapp_s *d, uint32_t id,
                                    FAR const char *label,
                                    FAR const char *value,
                                    FAR const char *icon)
{
  FAR pnut_ui_detail_t *dt = &d->show.content.detail;
  FAR pnut_ui_item_t *item = &dt->items[dt->items_count++];

  d->show.which_content = PNUT_UI_SHOW_REQUEST_DETAIL_TAG;
  item->id = id;
  strlcpy(item->label, label, sizeof(item->label));
  item->which_value = PNUT_UI_ITEM_TEXT_TAG;
  strlcpy(item->value.text, value, sizeof(item->value.text));
  strlcpy(item->icon, icon, sizeof(item->icon));
  return item;
}

void weatherapp_option(FAR struct weatherapp_s *d, uint32_t id)
{
  FAR pnut_ui_option_t *o = &d->show.options[d->show.options_count++];

  o->id = id;
  strlcpy(o->label, _(g_show_options[id].label), sizeof(o->label));
  strlcpy(o->letter, g_show_options[id].letter, sizeof(o->letter));
}

FAR const char *weatherapp_icon(FAR struct weatherapp_s *d, uint8_t code,
                                bool day)
{
  return d->icons ? weather_icon(code, day) : "";
}

void weatherapp_units(FAR struct weatherapp_s *d,
                      FAR struct pnut_units_s *units)
{
  weather_prefs_units(&d->prefs, &d->phone, units);
}

uint8_t weatherapp_stands(FAR struct weatherapp_s *d)
{
  bool here = d->place == WEATHER_HERE;

  /* That it is old before why, as it matters most */

  return weatherapp_age(d) != WEATHER_AGE_NEW ? WEATHERAPP_STANDS_OLD :
         here && show_elsewhere(d) ? WEATHERAPP_STANDS_ELSEWHERE :
         here && (show_refused(d, APPPERM_LOCATION) ||
                  show_loc_failed(d)) ? WEATHERAPP_STANDS_UNPLACED :
         show_refused(d, APPPERM_INTERNET) ? WEATHERAPP_STANDS_REFUSED :
         weatherapp_spot(d)->fail != WEATHER_OK ? WEATHERAPP_STANDS_FAILED :
                                                  WEATHERAPP_STANDS_WELL;
}

FAR char *weatherapp_state(FAR struct weatherapp_s *d, bool busy,
                           FAR char *buf, size_t size)
{
  FAR const struct weatherapp_spot_s *spot = weatherapp_spot(d);
  int age = weatherapp_age(d);
  struct tm tm;
  int32_t offset = 0;

  if (busy && weatherapp_updating(d))
    {
      strlcpy(buf, _("Updating\xe2\x80\xa6"), size);
      return buf;
    }

  /* An old one gets no newer until that is allowed, with a link or none */

  if ((age == WEATHER_AGE_OLD || age == WEATHER_AGE_DAYS) &&
      weatherapp_off(d) != 0)
    {
      snprintf(buf, size, _("Old \xc2\xb7 %s"),
               weatherapp_off(d) == APPPERM_INTERNET ?
               C_("inside", "internet not allowed") :
               C_("inside", "position not allowed"));
      return buf;
    }

  switch (weatherapp_stands(d))
    {
      case WEATHERAPP_STANDS_ELSEWHERE:
        strlcpy(buf, _("For where you last were"), size);
        break;

      case WEATHERAPP_STANDS_UNPLACED:
        snprintf(buf, size, _("No position \xc2\xb7 %s"),
                 show_refused(d, APPPERM_LOCATION) ?
                 C_("position", "not allowed") : show_loc_word(d->loc));
        break;

      case WEATHERAPP_STANDS_REFUSED:
        strlcpy(buf, _("Internet not allowed"), size);
        break;

      default:
        pnut_tz_local(&d->tz, (time_t)spot->failed, &tm, &offset);
        weather_state_text(&spot->w, weatherapp_clock(d), d->online,
                           spot->fail, spot->failed + offset, buf, size);
        break;
    }

  return buf;
}

FAR char *weatherapp_as_of(FAR struct weatherapp_s *d, FAR char *buf,
                           size_t size)
{
  char stamp[32];

  snprintf(buf, size, _("As of %s"),
           show_stamp(d, weatherapp_spot(d)->w.fetched, stamp,
                      sizeof(stamp)));
  return buf;
}

FAR char *weatherapp_zone(FAR struct weatherapp_s *d, int64_t at,
                          bool brief, FAR char *buf, size_t size)
{
  int32_t offset;
  struct tm tm;

  if (at == WEATHERAPP_NO_ZONE)
    {
      buf[0] = '\0';
      return buf;
    }

  at = at != 0 ? at : weatherapp_clock(d);
  pnut_tz_local(&d->tz, (time_t)at, &tm, &offset);
  return weather_zone_text(&weatherapp_spot(d)->w, at, offset, brief, buf,
                           size);
}

FAR char *weatherapp_credit(FAR struct weatherapp_s *d, int64_t at,
                            FAR char *buf, size_t size)
{
  char zone[32];

  strlcpy(buf, weather_source_find(weatherapp_spot(d)->w.source)->credit,
          size);
  if (weatherapp_zone(d, at, false, zone, sizeof(zone))[0] != '\0')
    {
      strlcat(buf, SHOW_DOT, size);
      strlcat(buf, zone, size);
    }

  return buf;
}

void weatherapp_data(FAR struct weatherapp_s *d, int64_t at, uint32_t id)
{
  char label[WEATHER_TEXT_MAX];
  char text[WEATHER_TEXT_MAX];
  char stamp[32];
  char zone[32];

  weatherapp_state(d, true, label, sizeof(label));
  weatherapp_credit(d, at, text, sizeof(text));
  show_stamp(d, weatherapp_spot(d)->w.fetched, stamp, sizeof(stamp));
  if (label[0] == '\0')
    {
      weatherapp_as_of(d, label, sizeof(label));
    }
  else if (weatherapp_zone(d, at, false, zone, sizeof(zone))[0] == '\0')
    {
      strlcat(text, SHOW_DOT, sizeof(text));
      strlcat(text, stamp, sizeof(text));
    }
  else if (!weatherapp_updating(d))
    {
      /* The zone fills the credit's line: the time goes in this one, with
       * that the forecast is old; whatever else there is to say, Now does
       */

      if (weatherapp_age(d) == WEATHER_AGE_NEW)
        {
          weatherapp_as_of(d, label, sizeof(label));
        }
      else
        {
          snprintf(label, sizeof(label), _("Old \xc2\xb7 %s"), stamp);
        }
    }

  weatherapp_item(d, id, label, text, "");
}

void weatherapp_build(FAR struct weatherapp_s *d)
{
  memset(&d->show, 0, sizeof(d->show));
  d->show.screen = d->screen;
  d->middle = WEATHERAPP_MIDDLE_NONE;
  switch (d->screen)
    {
      case WEATHERAPP_PLACES:
        show_places(d);
        break;

      case WEATHERAPP_ADD:
        show_add(d);
        break;

      case WEATHERAPP_FOUND:
        show_found(d);
        break;

      case WEATHERAPP_SETTINGS:
        show_settings(d);
        break;

      case WEATHERAPP_ABOUT:
        show_about(d);
        break;

      default:
        show_forecast(d);
        break;
    }

  d->show.focus = show_focus(d);
}

void weatherapp_build_sheet(FAR struct weatherapp_s *d)
{
  FAR const struct weather_place_s *place;
  FAR pnut_ui_confirm_t *c = &d->show.content.confirm;

  memset(&d->show, 0, sizeof(d->show));
  d->show.screen = d->sheet;
  d->show.sheet  = true;
  switch (d->sheet)
    {
      case WEATHERAPP_BUSY:
        d->show.which_content = PNUT_UI_SHOW_REQUEST_BUSY_TAG;
        strlcpy(d->show.content.busy.heading, _("Looking up\xe2\x80\xa6"),
                sizeof(d->show.content.busy.heading));
        strlcpy(d->show.content.busy.text, d->draft,
                sizeof(d->show.content.busy.text));
        d->show.content.busy.cancel = true;
        break;

      case WEATHERAPP_REMOVE:
        d->show.which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
        place = weather_prefs_find(&d->prefs, d->about);
        snprintf(c->question, sizeof(c->question), _("Remove %s?"),
                 place != NULL ? place->name : "");
        strlcpy(c->detail, _("Its forecast goes with it."),
                sizeof(c->detail));
        strlcpy(c->confirm, _("Remove"), sizeof(c->confirm));
        break;

      case WEATHERAPP_UNIT:
        d->show.which_content = PNUT_UI_SHOW_REQUEST_CHOICE_TAG;
        show_unit_sheet(d);
        break;

      default:
        d->show.which_content = PNUT_UI_SHOW_REQUEST_CONFIRM_TAG;
        show_note(d);
        break;
    }
}

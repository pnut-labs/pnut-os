/****************************************************************************
 * pnut-os/src/apps/weather/weather_words.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Weather's texts (weather_words.h).  A line is put together from whole
 * phrases, each translated with its own order inside, joined by a middle
 * dot; a word that comes both first in a line and inside one is kept
 * twice, as other languages do not write the two alike.  A temperature,
 * a speed or a length is the library's to write (pnut/units.h).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <pnut/daynames.h>

#include "dates.h"
#include "weather_words.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define WORDS_DOT        " \xc2\xb7 "

#define WORDS_CHANCE     20       /* Percent from which a dry one says it */

/* An hour's rain: tenths of a millimetre, hundredths of an inch */

#define WORDS_DECIMALS(unit)  ((unit) == PNUT_UNIT_IN ? 2 : 1)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct words_code_s
{
  uint8_t code;
  FAR const char *text;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

static const struct words_code_s g_words[] =
{
  { 0, N_("Sunny") },
  { 1, N_("Mostly sunny") },
  { 2, N_("Partly cloudy") },
  { 3, N_("Cloudy") },
  { 45, N_("Fog") },
  { 48, N_("Freezing fog") },
  { 51, N_("Light drizzle") },
  { 53, N_("Drizzle") },
  { 55, N_("Heavy drizzle") },
  { 56, N_("Freezing drizzle") },
  { 57, N_("Freezing drizzle") },
  { 61, N_("Light rain") },
  { 63, N_("Rain") },
  { 65, N_("Heavy rain") },
  { 66, N_("Freezing rain") },
  { 67, N_("Heavy freezing rain") },
  { 71, N_("Light snow") },
  { 73, N_("Snow") },
  { 75, N_("Heavy snow") },
  { 77, N_("Snow grains") },
  { 80, N_("Light showers") },
  { 81, N_("Showers") },
  { 82, N_("Heavy showers") },
  { 85, N_("Snow showers") },
  { 86, N_("Snow squalls") },
  { 95, N_("Thunderstorm") },
  { 96, N_("Storm with hail") },
  { 97, N_("Heavy storm") },
  { 99, N_("Storm, heavy hail") }
};

/* What falls, first in a line and inside one, by enum weather_kind_e: inside
 * one, freezing rain is the ice it leaves, as the days' line has no room
 */

static FAR const char * const g_words_kinds[WEATHER_KINDS] =
{
  "",
  NC_("falls", "Drizzle"),
  NC_("falls", "Showers"),
  NC_("falls", "Rain"),
  NC_("falls", "Snow"),
  NC_("falls", "Freezing rain"),
  NC_("falls", "Thunder")
};

static FAR const char * const g_words_inside[WEATHER_KINDS] =
{
  "",
  NC_("inside", "drizzle"),
  NC_("inside", "showers"),
  NC_("inside", "rain"),
  NC_("inside", "snow"),
  NC_("inside", "ice"),
  NC_("inside", "thunder")
};

/* Where the wind comes from, by eighths from the north */

static FAR const char * const g_words_winds[8] =
{
  NC_("wind", "N"), NC_("wind", "NE"), NC_("wind", "E"),
  NC_("wind", "SE"), NC_("wind", "S"), NC_("wind", "SW"),
  NC_("wind", "W"), NC_("wind", "NW")
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A table's text, NC_()'s "context\004text", translated */

static FAR const char *words_tr(FAR const char *key)
{
  FAR const char *text = strchr(key, '\004');

  return text != NULL ? weather_pgettext(key, text + 1) : "";
}

/* A phrase added to a line, a middle dot between two */

static void words_add(FAR char *buf, size_t size, FAR const char *fmt, ...)
  printf_like(3, 4);

static void words_add(FAR char *buf, size_t size, FAR const char *fmt, ...)
{
  size_t len;
  va_list ap;

  if (buf[0] != '\0')
    {
      strlcat(buf, WORDS_DOT, size);
    }

  len = strlen(buf);
  va_start(ap, fmt);
  vsnprintf(buf + len, size - len, fmt, ap);
  va_end(ap);
}

/* A speed, "5 m/s", and its number, whatever the unit */

static FAR char *words_speed(FAR const struct pnut_units_s *units,
                             uint16_t speed, FAR char *buf, size_t size,
                             FAR int32_t *number)
{
  int to = pnut_units_for(units, PNUT_UNIT_MPS);

  *number = pnut_unit_convert(speed, 1, PNUT_UNIT_MPS, 0, to);
  return pnut_unit_format(buf, size, *number, 0, to, units->decimal);
}

/* What fell, tenths of a millimetre, or of a centimetre of snow: whole,
 * but with the decimals that keep a little of it from being none; "" for
 * none
 */

static FAR char *words_amount(FAR const struct pnut_units_s *units,
                              int kind, uint16_t amount, FAR char *buf,
                              size_t size)
{
  int from = kind == WEATHER_SNOW ? PNUT_UNIT_CM : PNUT_UNIT_MM;
  int to = pnut_units_for(units, from);
  int decimals;
  int32_t v;

  if (amount == 0 || amount == WEATHER_NO_AMOUNT)
    {
      buf[0] = '\0';
      return buf;
    }

  /* Under 1 mm or cm, a decimal; inches of rain two under 1 in, else one */

  v = pnut_unit_convert(amount, 1, from, 2, to);
  decimals = to != PNUT_UNIT_IN ? (amount < 10 ? 1 : 0) :
             v < 100 && kind != WEATHER_SNOW ? 2 : 1;
  v = pnut_unit_convert(amount, 1, from, decimals, to);
  v = v == 0 ? 1 : v;             /* 0.1 mm is 0.01 in, not 0.00 */
  return pnut_unit_format(buf, size, v, decimals, to, units->decimal);
}

/* "Light snow 2 cm": a word, and how much, when there is any */

static FAR char *words_fall(FAR const struct pnut_units_s *units,
                            FAR const char *word, int kind, uint16_t amount,
                            FAR char *buf, size_t size)
{
  char much[PNUT_UNIT_TEXT_MAX];

  words_amount(units, kind, amount, much, sizeof(much));
  snprintf(buf, size, "%s%s%s", word, much[0] != '\0' ? " " : "", much);
  return buf;
}

/* "Rain 4 mm": the kind alone, for a line with more to say; without how
 * much for freezing rain and thunder, which matter however little falls
 */

static FAR char *words_short(FAR const struct pnut_units_s *units, int kind,
                             uint16_t amount, FAR char *buf, size_t size)
{
  return words_fall(units, weather_kind_word(kind, false), kind,
                    kind == WEATHER_FREEZING || kind == WEATHER_THUNDER ?
                    0 : amount, buf, size);
}

static FAR const char *words_wind(uint16_t dir)
{
  return dir == WEATHER_NO_DIR ? "" :
         words_tr(g_words_winds[(dir + 22) / 45 % 8]);
}

/* "W 5 m/s", without where from for a calm */

static FAR char *words_from(FAR const struct pnut_units_s *units,
                            uint16_t speed, uint16_t dir, FAR char *buf,
                            size_t size)
{
  char text[PNUT_UNIT_TEXT_MAX];
  FAR const char *from = words_wind(dir);
  int32_t number;

  words_speed(units, speed, text, sizeof(text), &number);
  from = number == 0 ? "" : from;
  snprintf(buf, size, "%s%s%s", from, from[0] != '\0' ? " " : "", text);
  return buf;
}

/* The sun's rising and setting, in the order they come, 0 for one that
 * does not
 */

static FAR char *words_sun(FAR const struct weather_s *w, int64_t sunrise,
                           int64_t sunset, FAR char *buf, size_t size)
{
  char clock[8];
  bool first = sunrise != 0 && (sunset == 0 || sunrise < sunset);

  buf[0] = '\0';
  if (first)
    {
      words_add(buf, size, C_("sun", "Rises %s"),
                weather_clock_text(w, sunrise, clock, sizeof(clock)));
    }

  if (sunset != 0)
    {
      words_add(buf, size, first ? C_("sun", "sets %s") :
                                   C_("sun", "Sets %s"),
                weather_clock_text(w, sunset, clock, sizeof(clock)));
    }

  if (!first && sunrise != 0)
    {
      words_add(buf, size, C_("sun", "rises %s"),
                weather_clock_text(w, sunrise, clock, sizeof(clock)));
    }

  return buf;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR const char *weather_pgettext(FAR const char *key, FAR const char *s)
{
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  FAR const char *t = gettext(key);

  return t == key ? s : t;
#else
  return s;
#endif
}

FAR const char *weather_word(uint8_t code, bool day)
{
  size_t i;

  if (!day && code <= 1)
    {
      return code == 0 ? _("Clear") : _("Mostly clear");
    }

  for (i = 0; i < sizeof(g_words) / sizeof(g_words[0]); i++)
    {
      if (g_words[i].code == code)
        {
          return _(g_words[i].text);
        }
    }

  return _("Unknown weather");
}

FAR const char *weather_kind_word(int kind, bool inside)
{
  return kind <= WEATHER_DRY || kind >= WEATHER_KINDS ? "" :
         words_tr(inside ? g_words_inside[kind] : g_words_kinds[kind]);
}

FAR char *weather_temp_text(FAR const struct pnut_units_s *units,
                            int16_t temp, FAR char *buf, size_t size)
{
  if (temp == WEATHER_NO_TEMP)
    {
      strlcpy(buf, "\xe2\x80\x93", size);
      return buf;
    }

  return pnut_unit_format(buf, size, weather_temp_in(units, temp), 0,
                          pnut_units_for(units, PNUT_UNIT_C),
                          units->decimal);
}

int32_t weather_temp_in(FAR const struct pnut_units_s *units, int16_t temp)
{
  return pnut_unit_convert(temp, 1, PNUT_UNIT_C, 0,
                           pnut_units_for(units, PNUT_UNIT_C));
}

int32_t weather_rain_in(FAR const struct pnut_units_s *units, uint16_t rain)
{
  int to = pnut_units_for(units, PNUT_UNIT_MM);
  int32_t v = pnut_unit_convert(rain, 1, PNUT_UNIT_MM, WORDS_DECIMALS(to),
                                to);

  return v == 0 && rain > 0 ? 1 : v;
}

void weather_rain_unit(FAR const struct pnut_units_s *units,
                       FAR uint32_t *decimals, FAR char *unit, size_t size)
{
  int to = pnut_units_for(units, PNUT_UNIT_MM);

  *decimals = WORDS_DECIMALS(to);
  snprintf(unit, size, " %s", pnut_unit_name(to));
}

FAR char *weather_height_text(FAR const struct pnut_units_s *units,
                              int16_t height, FAR char *buf, size_t size)
{
  int to = pnut_units_for(units, PNUT_UNIT_M);

  if (height == WEATHER_NO_HEIGHT)
    {
      buf[0] = '\0';
      return buf;
    }

  return pnut_unit_format(buf, size, pnut_unit_convert(height, 0,
                                                       PNUT_UNIT_M, 0, to),
                          0, to, units->decimal);
}

FAR char *weather_clock_text(FAR const struct weather_s *w, int64_t at,
                             FAR char *buf, size_t size)
{
  struct tm tm;

  weather_local(w, at, &tm);
  snprintf(buf, size, "%02u:%02u", (unsigned int)tm.tm_hour % 100,
           (unsigned int)tm.tm_min % 100);
  return buf;
}

FAR char *weather_date_text(uint32_t date, FAR char *buf, size_t size)
{
  snprintf(buf, size, C_("day", "%s %d"),
           pnut_weekday_name(dates_wday(dates_days(date)),
                             PNUT_DAYNAME_SHORT), DATES_DAY(date));
  return buf;
}

FAR char *weather_day_name(FAR const struct weather_s *w, int i,
                           int64_t now, FAR char *buf, size_t size)
{
  if (i == weather_today(w, now))
    {
      strlcpy(buf, _("Today"), size);
      return buf;
    }

  return weather_date_text(dates_add(w->date, i), buf, size);
}

FAR char *weather_zone_text(FAR const struct weather_s *w, int64_t at,
                            int32_t phone, bool brief, FAR char *buf,
                            size_t size)
{
  struct tm tm;
  char zone[24];
  int32_t offset = weather_local(w, at, &tm);
  uint32_t minutes = (offset < 0 ? -offset : offset) / 60;

  buf[0] = '\0';
  if (offset == phone)
    {
      return buf;
    }

  if (minutes == 0)
    {
      strlcpy(zone, "UTC", sizeof(zone));
    }
  else if (minutes % 60 == 0)
    {
      snprintf(zone, sizeof(zone), "UTC%s%u",
               offset < 0 ? "\xe2\x88\x92" : "+",
               (unsigned int)minutes / 60);
    }
  else
    {
      snprintf(zone, sizeof(zone), "UTC%s%u:%02u",
               offset < 0 ? "\xe2\x88\x92" : "+",
               (unsigned int)minutes / 60, (unsigned int)minutes % 60);
    }

  if (brief)
    {
      strlcpy(buf, zone, size);
    }
  else
    {
      snprintf(buf, size, _("Times in %s"), zone);
    }

  return buf;
}

FAR char *weather_change_text(FAR const struct weather_s *w, int64_t now,
                              FAR char *buf, size_t size)
{
  struct weather_change_s change;
  struct weather_now_s cond;
  char clock[8];
  int hours;

  buf[0] = '\0';
  if (!weather_now(w, now, &cond))
    {
      return buf;
    }

  weather_change(w, now, &change);
  weather_clock_text(w, change.at, clock, sizeof(clock));
  switch (change.change)
    {
      case WEATHER_CHANGE_STARTS:
      case WEATHER_CHANGE_TURNS:
        snprintf(buf, size, C_("change", "%s from %s"),
                 weather_kind_word(change.kind, false), clock);
        break;

      case WEATHER_CHANGE_STOPS:
        snprintf(buf, size, C_("change", "%s until %s"),
                 weather_kind_word(change.kind, false), clock);
        break;

      case WEATHER_CHANGE_STAYS:
        hours = (int)((change.at - now + WEATHER_HOUR - 1) / WEATHER_HOUR);
        snprintf(buf, size, C_("change", "%s, %d h or more"),
                 weather_kind_word(change.kind, false), hours);
        break;

      default:
        strlcpy(buf, weather_word(cond.code, cond.day), size);
        break;
    }

  return buf;
}

FAR char *weather_feels_text(FAR const struct weather_now_s *now,
                             FAR const struct pnut_units_s *units,
                             FAR char *buf, size_t size)
{
  char text[PNUT_UNIT_TEXT_MAX];
  FAR const char *from;
  int32_t number;

  buf[0] = '\0';
  if (now->feels != WEATHER_NO_TEMP)
    {
      words_add(buf, size, C_("now", "Feels %s"),
                weather_temp_text(units, now->feels, text, sizeof(text)));
    }

  if (now->wind != WEATHER_NO_WIND)
    {
      words_speed(units, now->wind, text, sizeof(text), &number);
      from = number == 0 ? "" : words_wind(now->dir);
      words_add(buf, size, buf[0] != '\0' ? C_("now", "wind %s") :
                                            C_("now", "Wind %s"), text);
      if (from[0] != '\0')
        {
          strlcat(buf, " ", size);
          strlcat(buf, from, size);
        }
    }

  return buf;
}

FAR char *weather_tonight_text(FAR const struct weather_s *w, int64_t now,
                               FAR const struct pnut_units_s *units,
                               FAR char *buf, size_t size)
{
  struct weather_window_s win;
  char low[PNUT_UNIT_TEXT_MAX];
  char what[WEATHER_TEXT_MAX];
  char clock[8];

  buf[0] = '\0';
  weather_tonight(w, now, &win);
  if (win.count == 0)
    {
      return buf;
    }

  words_add(buf, size, "%s",
            weather_temp_text(units, win.low, low, sizeof(low)));
  words_short(units, win.kind, win.amount, what, sizeof(what));
  if (win.kind == WEATHER_DRY)
    {
      words_add(buf, size, "%s", weather_word(win.code, false));
    }
  else if (!win.already)
    {
      words_add(buf, size, C_("change", "%s from %s"), what,
                weather_clock_text(w, win.from, clock, sizeof(clock)));
    }
  else if (win.still)
    {
      words_add(buf, size, C_("tonight", "%s, all night"), what);
    }
  else
    {
      words_add(buf, size, C_("tonight", "%s, stops %s"), what,
                weather_clock_text(w, win.until, clock, sizeof(clock)));
    }

  return buf;
}

FAR char *weather_day_line(FAR const struct weather_s *w, int i,
                           FAR const struct pnut_units_s *units,
                           FAR char *buf, size_t size)
{
  struct weather_day_facts_s day;
  char text[WEATHER_TEXT_MAX];
  int32_t number;

  weather_day_facts(w, i, &day);
  weather_day_temps(w, i, units, buf, size);
  words_speed(units, w->days[i].gust, text, sizeof(text), &number);
  if (day.gusty && day.kind == WEATHER_DRY)
    {
      words_add(buf, size, C_("day", "Gusts %s"), text);
    }
  else if (day.gusty && day.kind != WEATHER_FREEZING)
    {
      words_add(buf, size, C_("day", "%s, gusts %s"),
                weather_kind_word(day.kind, false), text);
    }
  else
    {
      words_add(buf, size, "%s", day.kind == WEATHER_DRY ?
                weather_word(w->days[i].code, true) :
                words_short(units, day.kind, day.amount, text,
                            sizeof(text)));
    }

  return buf;
}

FAR char *weather_days_text(FAR const struct weather_s *w, int from,
                            FAR char *buf, size_t size)
{
  char first[24];
  char last[24];
  uint32_t date;
  int worst;

  buf[0] = '\0';
  if (from < 0 || from >= WEATHER_DAYS)
    {
      return buf;
    }

  words_add(buf, size, "%s%s%s",
            weather_date_text(dates_add(w->date, from), first,
                              sizeof(first)),
            from < WEATHER_DAYS - 1 ? " \xe2\x80\x93 " : "",
            from < WEATHER_DAYS - 1 ?
            weather_date_text(dates_add(w->date, WEATHER_DAYS - 1), last,
                              sizeof(last)) : "");
  worst = weather_days_worst(w, from);
  if (worst < 0)
    {
      words_add(buf, size, "%s", C_("inside", "dry"));
      return buf;
    }

  /* The first of eight days or the last: their weekday is the same, and
   * the date tells which, as the line has it
   */

  date = dates_add(w->date, worst);
  if (worst - 7 >= from || worst + 7 < WEATHER_DAYS)
    {
      words_add(buf, size, C_("inside", "%s on %d"),
                weather_kind_word(weather_kind(w->days[worst].code), true),
                DATES_DAY(date));
    }
  else
    {
      words_add(buf, size, C_("inside", "%s on %s"),
                weather_kind_word(weather_kind(w->days[worst].code), true),
                pnut_weekday_name(dates_wday(dates_days(date)),
                                  PNUT_DAYNAME_SHORT));
    }

  return buf;
}

FAR char *weather_day_detail(FAR const struct weather_s *w, int i,
                             FAR const struct pnut_units_s *units,
                             FAR char *buf, size_t size)
{
  struct weather_day_facts_s day;

  weather_day_facts(w, i, &day);
  return words_fall(units, weather_word(w->days[i].code, true), day.kind,
                    day.amount, buf, size);
}

FAR char *weather_day_temps(FAR const struct weather_s *w, int i,
                            FAR const struct pnut_units_s *units,
                            FAR char *buf, size_t size)
{
  char high[16];
  char low[16];
  FAR const char *mark = i >= WEATHER_LESS_SURE ? "~" : "";
  size_t len;

  weather_temp_text(units, w->days[i].high, high, sizeof(high));
  weather_temp_text(units, w->days[i].low, low, sizeof(low));

  /* Both of three digits below zero, as a pole's winter is in Fahrenheit:
   * with the mark, the high goes without its degree sign
   */

  len = strlen(high);
  if (strlen(mark) + len + 1 + strlen(low) >= WEATHER_TEMPS_MAX &&
      len > strlen(WEATHER_DEGREE_SIGN))
    {
      high[len - strlen(WEATHER_DEGREE_SIGN)] = '\0';
    }

  snprintf(buf, size, "%s%s %s", mark, high, low);
  return buf;
}

FAR char *weather_day_rain(FAR const struct weather_s *w, int i,
                           FAR const struct pnut_units_s *units,
                           FAR char *buf, size_t size)
{
  FAR const struct weather_day_s *d = &w->days[i];
  struct weather_day_facts_s day;
  char much[PNUT_UNIT_TEXT_MAX];

  weather_day_facts(w, i, &day);
  buf[0] = '\0';
  words_amount(units, day.kind, day.amount, much, sizeof(much));
  if (day.kind == WEATHER_DRY || much[0] != '\0')
    {
      words_add(buf, size, "%s", day.kind == WEATHER_DRY ?
                                 C_("rain", "None") : much);
    }

  if (d->chance != WEATHER_NO_CHANCE &&
      (day.kind != WEATHER_DRY || d->chance >= WORDS_CHANCE))
    {
      words_add(buf, size, C_("rain", "chance %d%%"), d->chance);
    }

  return buf;
}

FAR char *weather_day_wind(FAR const struct weather_s *w, int i,
                           FAR const struct pnut_units_s *units,
                           FAR char *buf, size_t size)
{
  FAR const struct weather_day_s *d = &w->days[i];
  char text[WEATHER_TEXT_MAX];
  int32_t number;

  buf[0] = '\0';
  if (d->wind != WEATHER_NO_WIND)
    {
      words_from(units, d->wind, d->dir, buf, size);
    }

  if (d->gust != WEATHER_NO_WIND)
    {
      words_speed(units, d->gust, text, sizeof(text), &number);
      words_add(buf, size, C_("wind", "gusts %s"), text);
    }

  return buf;
}

FAR char *weather_day_sun(FAR const struct weather_s *w, int i,
                          FAR char *buf, size_t size)
{
  FAR const struct weather_day_s *d = &w->days[i];

  if (d->sunrise == 0 || d->sunset < d->sunrise)
    {
      buf[0] = '\0';
      return buf;
    }

  if (d->sunset == d->sunrise)
    {
      strlcpy(buf, _("Does not rise"), size);
      return buf;
    }

  if (d->sunset - d->sunrise >= WEATHER_DAY - 60)
    {
      strlcpy(buf, _("Does not set"), size);
      return buf;
    }

  return words_sun(w, d->sunrise, d->sunset, buf, size);
}

FAR char *weather_window_rain(FAR const struct weather_s *w,
                              FAR const struct weather_window_s *win,
                              FAR const struct pnut_units_s *units,
                              FAR char *buf, size_t size)
{
  char much[PNUT_UNIT_TEXT_MAX];
  char from[8];
  char until[8];

  buf[0] = '\0';
  if (win->count == 0)
    {
      return buf;
    }

  if (win->kind == WEATHER_DRY)
    {
      words_add(buf, size, "%s", C_("rain", "None"));
      if (win->chance != WEATHER_NO_CHANCE && win->chance >= WORDS_CHANCE)
        {
          words_add(buf, size, C_("rain", "chance %d%%"), win->chance);
        }

      return buf;
    }

  weather_clock_text(w, win->from, from, sizeof(from));
  weather_clock_text(w, win->until, until, sizeof(until));
  words_add(buf, size, win->broken ?
                       C_("rain", "%s\xe2\x80\x93%s, on and off") :
                       "%s\xe2\x80\x93%s", from, until);

  words_amount(units, win->kind, win->amount, much, sizeof(much));
  if (much[0] != '\0' && !win->broken && win->most != 0 &&
      win->until - win->from > WEATHER_HOUR)
    {
      words_add(buf, size, C_("rain", "%s, most at %s"), much,
                weather_clock_text(w, win->most, from, sizeof(from)));
    }
  else if (much[0] != '\0')
    {
      words_add(buf, size, "%s", much);
    }

  return buf;
}

FAR char *weather_window_wind(FAR const struct weather_s *w,
                              FAR const struct weather_window_s *win,
                              FAR const struct pnut_units_s *units,
                              FAR char *buf, size_t size)
{
  char text[PNUT_UNIT_TEXT_MAX];
  char clock[8];
  int32_t number;

  buf[0] = '\0';
  if (win->wind != WEATHER_NO_WIND)
    {
      words_from(units, win->wind, win->dir, buf, size);
    }

  if (win->gust != WEATHER_NO_WIND)
    {
      words_speed(units, win->gust, text, sizeof(text), &number);
      words_add(buf, size, C_("wind", "gusts %s at %s"), text,
                weather_clock_text(w, win->gust_at, clock, sizeof(clock)));
    }

  return buf;
}

FAR char *weather_window_sun(FAR const struct weather_s *w,
                             FAR const struct weather_window_s *win,
                             FAR char *buf, size_t size)
{
  words_sun(w, win->sunrise, win->sunset, buf, size);

  /* Neither in a whole day: a pole's.  In less, it says nothing. */

  if (buf[0] == '\0' && win->sun && win->count * WEATHER_HOUR >= WEATHER_DAY)
    {
      strlcpy(buf, win->day ? _("Does not set") : _("Does not rise"), size);
    }

  return buf;
}

FAR char *weather_step_name(FAR const struct weather_s *w, int64_t at,
                            int64_t now, FAR char *buf, size_t size)
{
  uint32_t date = weather_date(w, at);
  char clock[8];

  weather_clock_text(w, at, clock, sizeof(clock));
  if (date == weather_date(w, now))
    {
      strlcpy(buf, clock, size);
      return buf;
    }

  snprintf(buf, size, "%s %s",
           pnut_weekday_name(dates_wday(dates_days(date)),
                             PNUT_DAYNAME_SHORT), clock);
  return buf;
}

FAR char *weather_step_text(FAR const struct weather_s *w,
                            FAR const struct weather_window_s *win,
                            FAR const struct pnut_units_s *units,
                            FAR char *buf, size_t size)
{
  char text[WEATHER_TEXT_MAX];

  buf[0] = '\0';
  if (win->count == 0)
    {
      return buf;
    }

  words_add(buf, size, "%s",
            weather_temp_text(units, w->hours[win->first].temp, text,
                              sizeof(text)));
  words_add(buf, size, "%s", win->kind == WEATHER_DRY ?
            weather_word(win->code, win->day) :
            words_short(units, win->kind, win->amount, text,
                        sizeof(text)));
  return buf;
}

FAR char *weather_state_text(FAR const struct weather_s *w, int64_t now,
                             bool online, int fail, int64_t failed,
                             FAR char *buf, size_t size)
{
  int age = weather_age(w, now);
  int days;

  buf[0] = '\0';
  if (age == WEATHER_AGE_NONE)
    {
      return buf;
    }

  if (age == WEATHER_AGE_NEW)
    {
      if (fail != WEATHER_OK)
        {
          words_add(buf, size, _("Couldn\xe2\x80\x99t update at %02d:%02d"),
                    (int)(failed / WEATHER_HOUR % 24),
                    (int)(failed / 60 % 60));
        }

      return buf;
    }

  if (age == WEATHER_AGE_OLD)
    {
      words_add(buf, size, "%s", _("Old forecast"));
    }
  else
    {
      days = (int)((now - w->fetched) / WEATHER_DAY);
      words_add(buf, size, NG_("%d day old", "%d days old",
                               (unsigned long)days), days);
    }

  if (!online)
    {
      words_add(buf, size, "%s", C_("inside", "offline"));
    }
  else if (fail != WEATHER_OK)
    {
      words_add(buf, size, "%s", C_("inside", "no answer"));
    }

  return buf;
}

FAR const char *weather_fail_text(int fail)
{
  switch (fail)
    {
      case WEATHER_OK:
        return "";

      case WEATHER_FAIL_NETWORK:
        return _("The weather service could not be reached.");

      case WEATHER_FAIL_TIMEOUT:
        return _("The weather service did not answer in time.");

      case WEATHER_FAIL_LIMIT:
        return _("The weather service has had too many requests today.");

      case WEATHER_FAIL_SERVICE:
        return _("The weather service has a problem. Try again later.");

      case WEATHER_FAIL_ANSWER:
        return _("The answer was not the weather service\xe2\x80\x99s. "
                 "Does this Wi-Fi network ask you to sign in?");

      case WEATHER_FAIL_TIME:
        return _("The forecast is for another time. Check the "
                 "phone\xe2\x80\x99s date and time.");

      case WEATHER_FAIL_HTTPS:
        return _("The weather service needs https: not yet.");

      default:
        return _("The phone is short of memory. Try again.");
    }
}

FAR char *weather_full_text(FAR char *buf, size_t size)
{
  snprintf(buf, size, NG_("%d place at most. Remove one first.",
                          "%d places at most. Remove one first.",
                          (unsigned long)WEATHER_PLACES), WEATHER_PLACES);
  return buf;
}

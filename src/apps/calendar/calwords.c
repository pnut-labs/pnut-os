/****************************************************************************
 * pnut-os/src/apps/calendar/calwords.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Calendar's words: dates and times as its boards write them ("Tue 22
 * Sep · 15:00–15:30"), an event's repeat and reminder as the Choice
 * sheets name them (calendar.md, Missing designs), how soon a reminder's
 * occurrence starts.  Times are the phone's zone's, on a 24-hour clock
 * (the system UI's Welcome says clock24 always).
 *
 * TODO: the days' and months' names are the app's own until the library's
 * (U-D, pnut/daynames.h) lands; then pnut_weekday_name() and
 * pnut_month_name() replace calwords_weekday() and calwords_month().
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include "calapp.h"
#include "dates.h"

/****************************************************************************
 * Private Data
 ****************************************************************************/

static FAR const char * const g_weekdays[7] =
{
  NC_("weekday-short", "Sun"), NC_("weekday-short", "Mon"),
  NC_("weekday-short", "Tue"), NC_("weekday-short", "Wed"),
  NC_("weekday-short", "Thu"), NC_("weekday-short", "Fri"),
  NC_("weekday-short", "Sat")
};

static FAR const char * const g_months[12] =
{
  NC_("month-short", "Jan"), NC_("month-short", "Feb"),
  NC_("month-short", "Mar"), NC_("month-short", "Apr"),
  NC_("month-short", "May"), NC_("month-short", "Jun"),
  NC_("month-short", "Jul"), NC_("month-short", "Aug"),
  NC_("month-short", "Sep"), NC_("month-short", "Oct"),
  NC_("month-short", "Nov"), NC_("month-short", "Dec")
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A table's text, NC_()'s "context\004text", translated */

static FAR const char *calwords_trk(FAR const char *key)
{
  return calapp_pgettext(key, strchr(key, '\004') + 1);
}

static FAR const char *calwords_weekday(int wday)
{
  return calwords_trk(g_weekdays[wday >= 0 && wday < 7 ? wday : 0]);
}

static FAR const char *calwords_month(int month)
{
  return calwords_trk(g_months[month >= 1 && month <= 12 ? month - 1 : 0]);
}

/* A day of the month as an ordinal ("22nd"), each English ending its own
 * context, so that a language with none, or another (French's 1er),
 * writes its own
 */

static FAR char *calwords_ordinal(int day, FAR char *buf, size_t size)
{
  FAR const char *fmt;

  if (day == 1)
    {
      fmt = C_("ordinal-1", "%dst");
    }
  else if (day >= 11 && day <= 13)
    {
      fmt = C_("ordinal-th", "%dth");
    }
  else
    {
      switch (day % 10)
        {
          case 1:
            fmt = C_("ordinal-st", "%dst");
            break;

          case 2:
            fmt = C_("ordinal-nd", "%dnd");
            break;

          case 3:
            fmt = C_("ordinal-rd", "%drd");
            break;

          default:
            fmt = C_("ordinal-th", "%dth");
            break;
        }
    }

  snprintf(buf, size, fmt, day);
  return buf;
}

/* "22 Sep": a day and its month */

static FAR char *calwords_day_month(uint32_t date, FAR char *buf,
                                    size_t size)
{
  snprintf(buf, size, C_("day-month", "%d %s"), DATES_DAY(date),
           calwords_month(DATES_MONTH(date)));
  return buf;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR const char *calapp_pgettext(FAR const char *key, FAR const char *s)
{
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  FAR const char *t = gettext(key);

  return t == key ? s : t;
#else
  return s;
#endif
}

size_t calapp_cut(FAR const char *text, FAR char *out, size_t size)
{
  size_t len = strlen(text);

  if (size == 0)
    {
      return 0;
    }

  if (len >= size)
    {
      len = size - 1;
      while (len > 0 && ((uint8_t)text[len] & 0xc0) == 0x80)
        {
          len--;
        }
    }

  memmove(out, text, len);
  out[len] = '\0';
  return len;
}

FAR const char *calapp_title(FAR const pnut_calendar_event_t *ev)
{
  return ev->title[0] != '\0' ? ev->title : _("(No title)");
}

FAR char *calapp_date(uint32_t date, FAR char *buf, size_t size)
{
  snprintf(buf, size, C_("date", "%s %d %s"),
           calwords_weekday(dates_wday(dates_days(date))), DATES_DAY(date),
           calwords_month(DATES_MONTH(date)));
  return buf;
}

uint32_t calapp_local_date(FAR const struct pnut_tz_s *tz, int64_t at)
{
  struct tm tm;

  pnut_tz_local(tz, (time_t)at, &tm, NULL);
  return dates_make(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

FAR char *calapp_clock(FAR const struct pnut_tz_s *tz, int64_t at,
                       FAR char *buf, size_t size)
{
  struct tm tm;

  pnut_tz_local(tz, (time_t)at, &tm, NULL);
  snprintf(buf, size, "%02d:%02d", tm.tm_hour, tm.tm_min);
  return buf;
}

FAR char *calapp_span(FAR const struct pnut_tz_s *tz,
                      FAR const pnut_calendar_event_t *ev,
                      FAR const struct calrepeat_occ_s *occ, uint32_t day,
                      FAR char *buf, size_t size)
{
  char a[16];
  char b[16];
  int32_t days;
  int32_t nth;

  if (occ->all_day)
    {
      days = dates_days(ev->end_date) - dates_days(ev->start_date);
      nth  = dates_days(day) - dates_days(occ->date) + 1;
      if (days > 1 && nth >= 1 && nth <= days)
        {
          snprintf(buf, size, _("All day \xc2\xb7 day %d/%d"), (int)nth,
                   (int)days);
        }
      else
        {
          strlcpy(buf, _("All day"), size);
        }

      return buf;
    }

  calapp_clock(tz, occ->start, a, sizeof(a));
  if (occ->end <= occ->start)
    {
      strlcpy(buf, a, size);
      return buf;
    }

  snprintf(buf, size, "%s\xe2\x80\x93%s", a,
           calapp_clock(tz, occ->end, b, sizeof(b)));
  return buf;
}

FAR char *calapp_when(FAR const struct pnut_tz_s *tz,
                      FAR const pnut_calendar_event_t *ev,
                      FAR const struct calrepeat_occ_s *occ,
                      FAR char *buf, size_t size)
{
  char first[32];
  char last[32];
  char a[16];
  char b[16];
  int32_t days;
  uint32_t end;

  if (occ->all_day)
    {
      days = dates_days(ev->end_date) - dates_days(ev->start_date);
      calapp_date(occ->date, first, sizeof(first));
      if (days <= 1)
        {
          strlcpy(buf, first, size);
          return buf;
        }

      snprintf(buf, size, NG_("%s \xe2\x80\x93 %s \xc2\xb7 %d day",
                              "%s \xe2\x80\x93 %s \xc2\xb7 %d days",
                              (unsigned long)days),
               first, calapp_date(dates_add(occ->date, days - 1), last,
                                  sizeof(last)), (int)days);
      return buf;
    }

  calapp_date(calapp_local_date(tz, occ->start), first, sizeof(first));
  calapp_clock(tz, occ->start, a, sizeof(a));
  calapp_clock(tz, occ->end, b, sizeof(b));
  end = calapp_local_date(tz, occ->end > occ->start ? occ->end - 1 :
                          occ->start);
  if (occ->end <= occ->start)
    {
      snprintf(buf, size, C_("date-time", "%s \xc2\xb7 %s"), first, a);
    }
  else if (end == calapp_local_date(tz, occ->start))
    {
      snprintf(buf, size, C_("date-span", "%s \xc2\xb7 %s\xe2\x80\x93%s"),
               first, a, b);
    }
  else
    {
      snprintf(buf, size, C_("dates-span", "%s %s \xe2\x80\x93 %s %s"),
               first, a, calapp_date(calapp_local_date(tz, occ->end), last,
                                     sizeof(last)), b);
    }

  return buf;
}

FAR char *calapp_repeat(FAR const pnut_calendar_event_t *ev, int repeat,
                        FAR const struct pnut_tz_s *tz, bool until,
                        FAR char *buf, size_t size)
{
  uint32_t first = calrepeat_first(ev, tz);
  char what[CALAPP_TEXT];
  char dm[24];

  switch (repeat)
    {
      case PNUT_CALENDAR_EVENT_REPEAT_DAILY:
        strlcpy(what, _("Every day"), sizeof(what));
        break;

      case PNUT_CALENDAR_EVENT_REPEAT_WEEKDAYS:
        strlcpy(what, _("Every weekday"), sizeof(what));
        break;

      case PNUT_CALENDAR_EVENT_REPEAT_WEEKLY:
        snprintf(what, sizeof(what), _("Every week on %s"),
                 calwords_weekday(dates_wday(dates_days(first))));
        break;

      case PNUT_CALENDAR_EVENT_REPEAT_MONTHLY:
        snprintf(what, sizeof(what), _("Every month on the %s"),
                 calwords_ordinal(DATES_DAY(first), dm, sizeof(dm)));
        break;

      case PNUT_CALENDAR_EVENT_REPEAT_YEARLY:
        snprintf(what, sizeof(what), _("Every year on %s"),
                 calwords_day_month(first, dm, sizeof(dm)));
        break;

      default:
        strlcpy(buf, _("Never"), size);
        return buf;
    }

  if (until && ev->until != 0)
    {
      snprintf(buf, size, C_("until", "%s, until %s"), what,
               calwords_day_month(ev->until, dm, sizeof(dm)));
    }
  else
    {
      strlcpy(buf, what, size);
    }

  return buf;
}

FAR char *calapp_reminder(bool has, int32_t reminder, bool all_day,
                          FAR char *buf, size_t size)
{
  int32_t before = -reminder;
  int32_t days;
  int32_t secs;

  if (!has)
    {
      strlcpy(buf, _("None"), size);
      return buf;
    }

  if (all_day)
    {
      /* From the first day's 00:00: on that day at a time, or days
       * before it at one
       */

      days = reminder >= 0 ? 0 : (before + 86399) / 86400;
      secs = reminder + days * 86400;
      if (days == 0)
        {
          snprintf(buf, size, _("On the day, %02d:%02d"),
                   (int)(secs / 3600), (int)(secs / 60 % 60));
        }
      else if (days == 1)
        {
          snprintf(buf, size, _("Day before, %02d:%02d"),
                   (int)(secs / 3600), (int)(secs / 60 % 60));
        }
      else
        {
          snprintf(buf, size, NG_("%d day before, %02d:%02d",
                                  "%d days before, %02d:%02d",
                                  (unsigned long)days),
                   (int)days, (int)(secs / 3600), (int)(secs / 60 % 60));
        }

      return buf;
    }

  if (reminder == 0)
    {
      strlcpy(buf, _("At start"), size);
    }
  else if (reminder > 0)
    {
      snprintf(buf, size, _("%d min after start"), (int)(reminder / 60));
    }
  else if (before % 86400 == 0)
    {
      snprintf(buf, size, NG_("%d day before", "%d days before",
                              (unsigned long)(before / 86400)),
               (int)(before / 86400));
    }
  else if (before % 3600 == 0)
    {
      snprintf(buf, size, _("%d h before"), (int)(before / 3600));
    }
  else
    {
      snprintf(buf, size, _("%d min before"), (int)(before / 60));
    }

  return buf;
}

FAR char *calapp_soon(FAR const struct pnut_tz_s *tz, time_t now,
                      FAR const struct calalert_s *a, FAR char *buf,
                      size_t size)
{
  int64_t left = a->start - (int64_t)now;
  uint32_t today = calapp_local_date(tz, now);
  int32_t mins;

  if ((a->flags & CALALERT_ALL_DAY) != 0)
    {
      if (a->date == today)
        {
          strlcpy(buf, _("Today"), size);
        }
      else if (a->date == dates_add(today, 1))
        {
          strlcpy(buf, _("Tomorrow"), size);
        }
      else
        {
          calapp_date(a->date, buf, size);
        }

      return buf;
    }

  if (left <= 30 && left > -60)
    {
      strlcpy(buf, _("Now"), size);
      return buf;
    }

  if (left < 0)
    {
      mins = (int32_t)((-left + 30) / 60);
      if (mins < 60)
        {
          snprintf(buf, size, NG_("Started %d minute ago",
                                  "Started %d minutes ago",
                                  (unsigned long)mins), (int)mins);
        }
      else
        {
          snprintf(buf, size, NG_("Started %d hour ago",
                                  "Started %d hours ago",
                                  (unsigned long)(mins / 60)),
                   (int)(mins / 60));
        }

      return buf;
    }

  mins = (int32_t)((left + 30) / 60);
  if (mins < 60)
    {
      snprintf(buf, size, NG_("In %d minute", "In %d minutes",
                              (unsigned long)mins), (int)mins);
    }
  else if (mins < 24 * 60)
    {
      snprintf(buf, size, NG_("In %d hour", "In %d hours",
                              (unsigned long)(mins / 60)), (int)(mins / 60));
    }
  else
    {
      calapp_date(calapp_local_date(tz, a->start), buf, size);
    }

  return buf;
}

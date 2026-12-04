/****************************************************************************
 * pnut-os/src/apps/reminders/remwords.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Reminders' words: dates and times as its boards write them ("Overdue ·
 * Mon 21 · Home", "Wed 23 Sep · 18:00"), a repeat ("every 3 days"), a
 * priority's name.  The days' and months' names are the library's
 * (pnut/daynames.h), the patterns the app's.  Times are the phone's zone's
 * on a 24-hour clock.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>

#include <pnut/daynames.h>

#include "dates.h"
#include "remapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define REMWORDS_DOT  " \xc2\xb7 "        /* The middle dot between parts */

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void remwords_join(FAR char *buf, size_t size, FAR const char *part)
{
  if (part[0] == '\0')
    {
      return;
    }

  if (buf[0] != '\0')
    {
      strlcat(buf, REMWORDS_DOT, size);
    }

  strlcat(buf, part, size);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR const char *remapp_pgettext(FAR const char *key, FAR const char *s)
{
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  FAR const char *t = gettext(key);

  return t == key ? s : t;
#else
  return s;
#endif
}

size_t remapp_cut(FAR const char *text, FAR char *out, size_t size)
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

FAR const char *remapp_list_name(FAR struct remapp_s *d, uint32_t list)
{
  FAR pnut_reminders_list_t *l = remlists_find(&d->lists, list);

  if (l == NULL || list == REMLISTS_INBOX || l->name[0] == '\0')
    {
      return _("Inbox");
    }

  return l->name;
}

FAR char *remapp_date(uint32_t date, FAR char *buf, size_t size)
{
  snprintf(buf, size, C_("date", "%s %d %s"),
           pnut_weekday_name(dates_wday(dates_days(date)),
                             PNUT_DAYNAME_SHORT),
           DATES_DAY(date),
           pnut_month_name(DATES_MONTH(date) - 1, PNUT_DAYNAME_SHORT));
  return buf;
}

FAR char *remapp_day(uint32_t date, FAR char *buf, size_t size)
{
  snprintf(buf, size, C_("weekday-day", "%s %d"),
           pnut_weekday_name(dates_wday(dates_days(date)),
                             PNUT_DAYNAME_SHORT),
           DATES_DAY(date));
  return buf;
}

FAR char *remapp_clock(int minute, FAR char *buf, size_t size)
{
  unsigned int m = minute > 0 && minute < 24 * 60 ? (unsigned int)minute :
                   0;

  snprintf(buf, size, "%02u:%02u", m / 60, m % 60);
  return buf;
}

uint32_t remapp_local_date(FAR const struct pnut_tz_s *tz, int64_t at,
                           FAR int *minute)
{
  struct tm tm;

  pnut_tz_local(tz, (time_t)at, &tm, NULL);
  if (minute != NULL)
    {
      *minute = tm.tm_hour * 60 + tm.tm_min;
    }

  return dates_make(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

/* A view's row (Rem-Today): "Overdue · Mon 21", "16:00", "Today", "Wed
 * 23 Sep · 18:00" (Scheduled), then its list when asked, then its repeat
 */

FAR char *remapp_due_words(FAR struct remapp_s *d,
                           FAR const pnut_reminder_t *r, bool list,
                           FAR char *buf, size_t size)
{
  uint32_t today = remapp_today(d);
  char part[40];
  char at[8];

  buf[0] = '\0';
  if (r->due_date != 0)
    {
      at[0] = '\0';
      if (r->has_due_time)
        {
          remapp_clock(r->due_time, at, sizeof(at));
        }

      if (r->due_date < today)
        {
          remwords_join(buf, size, _("Overdue"));
          remwords_join(buf, size,
                        dates_days(today) - dates_days(r->due_date) < 7 ?
                        remapp_day(r->due_date, part, sizeof(part)) :
                        remapp_date(r->due_date, part, sizeof(part)));
        }
      else if (r->due_date == today)
        {
          remwords_join(buf, size, at[0] != '\0' ? at : _("Today"));
          at[0] = '\0';
        }
      else
        {
          remwords_join(buf, size,
                        remapp_date(r->due_date, part, sizeof(part)));
        }

      remwords_join(buf, size, at);
    }

  if (list)
    {
      remwords_join(buf, size, remapp_list_name(d, r->list));
    }

  if (r->repeat != PNUT_REMINDER_REPEAT_NEVER)
    {
      remwords_join(buf, size, remapp_repeat(r, r->repeat, part,
                                             sizeof(part)));
    }

  return buf;
}

/* The form's Due row (Rem-Edit): "Today · no time", "Wed 23 Sep · 18:00",
 * "None"
 */

FAR char *remapp_due_row(FAR struct remapp_s *d,
                         FAR const pnut_reminder_t *r,
                         FAR char *buf, size_t size)
{
  uint32_t today = remapp_today(d);
  char at[8];

  buf[0] = '\0';
  if (r->due_date == 0)
    {
      strlcpy(buf, _("None"), size);
      return buf;
    }

  if (r->due_date == today)
    {
      strlcpy(buf, _("Today"), size);
    }
  else
    {
      remapp_date(r->due_date, buf, size);
    }

  remwords_join(buf, size, r->has_due_time ?
                remapp_clock(r->due_time, at, sizeof(at)) : _("no time"));
  return buf;
}

/* A repeat as a row's detail says it, lower case: "every day", "every 3
 * days", "every week", ...
 */

FAR char *remapp_repeat(FAR const pnut_reminder_t *r, int repeat,
                        FAR char *buf, size_t size)
{
  unsigned long n = r->interval > 1 ? r->interval : 1;

  switch (repeat)
    {
      case PNUT_REMINDER_REPEAT_DAILY:
        if (n == 1)
          {
            strlcpy(buf, _("every day"), size);
          }
        else
          {
            snprintf(buf, size, NG_("every %lu day", "every %lu days", n),
                     n);
          }
        break;

      case PNUT_REMINDER_REPEAT_WEEKLY:
        if (n == 1)
          {
            strlcpy(buf, _("every week"), size);
          }
        else
          {
            snprintf(buf, size, NG_("every %lu week", "every %lu weeks", n),
                     n);
          }
        break;

      case PNUT_REMINDER_REPEAT_MONTHLY:
        if (n == 1)
          {
            strlcpy(buf, _("every month"), size);
          }
        else
          {
            snprintf(buf, size,
                     NG_("every %lu month", "every %lu months", n), n);
          }
        break;

      case PNUT_REMINDER_REPEAT_YEARLY:
        if (n == 1)
          {
            strlcpy(buf, _("every year"), size);
          }
        else
          {
            snprintf(buf, size, NG_("every %lu year", "every %lu years", n),
                     n);
          }
        break;

      default:
        strlcpy(buf, _("never"), size);
        break;
    }

  return buf;
}

/* iCalendar's PRIORITY (Rem-Spec 03): 1-4 high, 0 and 5 normal, 6-9 low */

FAR const char *remapp_priority(uint32_t priority)
{
  if (priority >= 1 && priority <= 4)
    {
      return _("High");
    }

  return priority >= 6 ? _("Low") : _("Normal");
}

/****************************************************************************
 * pnut-os/src/apps/clock/clock_words.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* Clock's words: a time of day, the weekdays an alarm repeats on, an
 * alarm's row as the Alarms list (CL1) shows it.  The clock is 24-hour,
 * as every Welcome says so far.  Weekday names are the app's own until
 * the library has them (U-D).
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "clockapp.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define CLOCK_DOT   " \xc2\xb7 "          /* The middle dot between parts */
#define CLOCK_DASH  "\xe2\x80\x93"        /* A run of days: Mon-Fri */

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* The weekdays, bit 0 Monday to bit 6 Sunday, as a row of an alarm
 * names them
 */

static FAR const char * const g_clock_wdays[7] =
{
  N_("Mon"), N_("Tue"), N_("Wed"), N_("Thu"), N_("Fri"), N_("Sat"),
  N_("Sun"),
};

/* ... and in full, as Repeat's rows name them */

static FAR const char * const g_clock_weekdays[7] =
{
  N_("Monday"), N_("Tuesday"), N_("Wednesday"), N_("Thursday"),
  N_("Friday"), N_("Saturday"), N_("Sunday"),
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* The day of the week shown at place i (0 to 6): its bit */

static int clock_wday_at(bool sunday, int i)
{
  return sunday ? (i + 6) % 7 : i;
}

/* A text appended, cut at a character's start where it does not fit */

static void clock_append(FAR char *buf, size_t size, FAR const char *s)
{
  size_t len = strlen(buf);

  if (len + 1 < size)
    {
      clockapp_cut(s, buf + len, size - len);
    }
}

/* Whether two instants fall on one day in the zone, or the second on the
 * day after the first's
 */

static int clock_days_apart(FAR struct clockapp_s *d, int64_t a, int64_t b)
{
  struct tm ta;
  struct tm tb;

  pnut_tz_local(&d->tz, (time_t)a, &ta, NULL);
  pnut_tz_local(&d->tz, (time_t)b, &tb, NULL);
  if (ta.tm_year == tb.tm_year)
    {
      return tb.tm_yday - ta.tm_yday;
    }

  /* The last day of a year and the first of the next */

  return tb.tm_year == ta.tm_year + 1 && tb.tm_yday == 0 &&
         ta.tm_mon == 11 && ta.tm_mday == 31 ? 1 : 2;
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

void clockapp_hhmm(unsigned int minute, FAR char *buf, size_t size)
{
  snprintf(buf, size, "%02u:%02u", (minute / 60) % 24, minute % 60);
}

void clockapp_days(uint8_t days, bool sunday, FAR char *buf, size_t size)
{
  int i;
  int j;

  buf[0] = '\0';
  days &= 0x7f;
  if (days == 0x7f)
    {
      strlcpy(buf, _("Every day"), size);
      return;
    }

  /* Runs of days in the week's order: three or more joined by a dash,
   * the others each named
   */

  for (i = 0; i < 7; )
    {
      if ((days & (1 << clock_wday_at(sunday, i))) == 0)
        {
          i++;
          continue;
        }

      for (j = i; j + 1 < 7 &&
                  (days & (1 << clock_wday_at(sunday, j + 1))) != 0; j++)
        {
        }

      if (buf[0] != '\0')
        {
          clock_append(buf, size, ", ");
        }

      clock_append(buf, size, _(g_clock_wdays[clock_wday_at(sunday, i)]));
      if (j - i >= 2)
        {
          clock_append(buf, size, CLOCK_DASH);
          clock_append(buf, size,
                       _(g_clock_wdays[clock_wday_at(sunday, j)]));
          i = j + 1;
        }
      else
        {
          i++;
        }
    }
}

void clockapp_repeat(uint8_t days, bool sunday, FAR char *buf,
                     size_t size)
{
  if ((days & 0x7f) == 0)
    {
      strlcpy(buf, _("Once"), size);
      return;
    }

  clockapp_days(days, sunday, buf, size);
}

FAR const char *clockapp_weekday(int wday)
{
  return _(g_clock_weekdays[wday % 7]);
}

void clockapp_snooze(unsigned int minutes, FAR char *buf, size_t size)
{
  if (minutes == 0)
    {
      strlcpy(buf, _("Off"), size);
      return;
    }

  snprintf(buf, size, _("%u min, up to 3 times"), minutes);
}

void clockapp_at(FAR struct clockapp_s *d, int64_t t, FAR char *buf,
                 size_t size)
{
  struct tm tm;

  pnut_tz_local(&d->tz, (time_t)t, &tm, NULL);
  clockapp_hhmm(tm.tm_hour * 60 + tm.tm_min, buf, size);
}

void clockapp_at_seconds(FAR struct clockapp_s *d, int64_t t,
                         FAR char *buf, size_t size)
{
  struct tm tm;

  pnut_tz_local(&d->tz, (time_t)t, &tm, NULL);
  snprintf(buf, size, "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
}

void clockapp_exact(int64_t ms, FAR char *buf, size_t size)
{
  uint64_t tenths = ms > 0 ? (uint64_t)ms / 100 : 0;
  unsigned int t = (unsigned int)(tenths % 10);
  uint64_t s = tenths / 10;

  if (s < 3600)
    {
      snprintf(buf, size, "%u:%02u.%u", (unsigned int)(s / 60),
               (unsigned int)(s % 60), t);
    }
  else
    {
      snprintf(buf, size, "%lu:%02u:%02u.%u", (unsigned long)(s / 3600),
               (unsigned int)(s / 60 % 60), (unsigned int)(s % 60), t);
    }
}

void clockapp_minutes(int64_t ms, FAR char *buf, size_t size)
{
  uint64_t m = ms > 0 ? (uint64_t)ms / 60000 : 0;

  if (m < 60)
    {
      snprintf(buf, size, _("%u min"), (unsigned int)m);
    }
  else
    {
      snprintf(buf, size, _("%lu h %u min"), (unsigned long)(m / 60),
               (unsigned int)(m % 60));
    }
}

void clockapp_detail(FAR struct clockapp_s *d,
                     FAR const struct clockapp_alarm_s *a, int64_t now,
                     FAR char *buf, size_t size)
{
  char at[8];

  /* What it does now, or how it repeats */

  if (a->ringing)
    {
      strlcpy(buf, _("Ringing"), size);
    }
  else if (a->until != 0)
    {
      clockapp_at(d, a->until, at, sizeof(at));
      snprintf(buf, size, _("Snoozed until %s"), at);
    }
  else if (a->days != 0)
    {
      clockapp_days(a->days, d->sunday, buf, size);
    }
  else if (a->on && a->next != 0 && clock_days_apart(d, now, a->next) == 0)
    {
      strlcpy(buf, _("Today only"), size);
    }
  else if (a->on && a->next != 0 && clock_days_apart(d, now, a->next) == 1)
    {
      strlcpy(buf, _("Tomorrow only"), size);
    }
  else
    {
      strlcpy(buf, _("Once"), size);
    }

  if (a->label[0] != '\0')
    {
      clock_append(buf, size, CLOCK_DOT);
      clock_append(buf, size, a->label);
    }
}

void clockapp_cut(FAR const char *text, FAR char *buf, size_t size)
{
  size_t n = strlen(text);

  if (n >= size)
    {
      /* Back to a character's start: a byte that is no continuation */

      n = size - 1;
      while (n > 0 && ((uint8_t)text[n] & 0xc0) == 0x80)
        {
          n--;
        }
    }

  memcpy(buf, text, n);
  buf[n] = '\0';
}

/****************************************************************************
 * pnut-os/src/apps/reminders/remparse.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <errno.h>
#include <string.h>

#include "dates.h"

#include "remparse.h"
#include "remstore.h"

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

#define REMPARSE_TOKENS  32       /* Words read; the rest is the last */
#define REMPARSE_FOLD    16       /* A word folded to match, at most */
#define REMPARSE_TITLE   (sizeof(((FAR pnut_reminder_t *)0)->title) - 1)

/****************************************************************************
 * Private Types
 ****************************************************************************/

struct remparse_tok_s
{
  FAR const char *p;
  size_t len;
  bool used;
};

struct remparse_s
{
  FAR const struct remparse_now_s *now;
  struct remparse_tok_s tok[REMPARSE_TOKENS];
  int n;
};

struct remparse_name_s
{
  FAR const char *name;
  uint8_t value;
};

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* sat and sun are words: only their full names are read */

static const struct remparse_name_s g_weekdays[] =
{
  { "sunday",     0 },
  { "monday",     1 },
  { "mon",        1 },
  { "tuesday",    2 },
  { "tue",        2 },
  { "tues",       2 },
  { "wednesday",  3 },
  { "wed",        3 },
  { "thursday",   4 },
  { "thu",        4 },
  { "thur",       4 },
  { "thurs",      4 },
  { "friday",     5 },
  { "fri",        5 },
  { "saturday",   6 },
};

static const struct remparse_name_s g_months[] =
{
  { "jan",        1 },
  { "january",    1 },
  { "feb",        2 },
  { "february",   2 },
  { "mar",        3 },
  { "march",      3 },
  { "apr",        4 },
  { "april",      4 },
  { "may",        5 },
  { "jun",        6 },
  { "june",       6 },
  { "jul",        7 },
  { "july",       7 },
  { "aug",        8 },
  { "august",     8 },
  { "sep",        9 },
  { "sept",       9 },
  { "september",  9 },
  { "oct",       10 },
  { "october",   10 },
  { "nov",       11 },
  { "november",  11 },
  { "dec",       12 },
  { "december",  12 },
};

/* After a number such as 2.5, a unit: no date */

static const char * const g_units[] =
{
  "kg", "g", "mg", "l", "ml", "cl", "dl", "km", "m", "cm", "mm", "lb",
  "lbs", "oz", "h", "hrs", "min", "%", "x",
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static int remparse_lower(int ch)
{
  return ch >= 'A' && ch <= 'Z' ? ch - 'A' + 'a' : ch;
}

static bool remparse_digit(int ch)
{
  return ch >= '0' && ch <= '9';
}

/* A token, unused, folded to lower case, its trailing commas and the
 * like, and full stops, cut: false for none, or too long a word
 */

static bool remparse_fold(FAR const struct remparse_s *c, int i,
                          FAR char *out)
{
  FAR const struct remparse_tok_s *t;
  size_t len;
  size_t k;

  if (i >= c->n || c->tok[i].used)
    {
      return false;
    }

  t   = &c->tok[i];
  len = t->len;
  while (len > 0 && strchr(",;:.", t->p[len - 1]) != NULL)
    {
      len--;
    }

  if (len == 0 || len >= REMPARSE_FOLD)
    {
      return false;
    }

  for (k = 0; k < len; k++)
    {
      out[k] = (char)remparse_lower((unsigned char)t->p[k]);
    }

  out[len] = '\0';
  return true;
}

static bool remparse_is(FAR const struct remparse_s *c, int i,
                        FAR const char *word)
{
  char fold[REMPARSE_FOLD];

  return remparse_fold(c, i, fold) && strcmp(fold, word) == 0;
}

static int remparse_lookup(FAR const struct remparse_s *c, int i,
                           FAR const struct remparse_name_s *names,
                           size_t n)
{
  char fold[REMPARSE_FOLD];
  size_t k;

  if (!remparse_fold(c, i, fold))
    {
      return -1;
    }

  for (k = 0; k < n; k++)
    {
      if (strcmp(fold, names[k].name) == 0)
        {
          return names[k].value;
        }
    }

  return -1;
}

/* Digits at p, at most max of them: their value, or -1 for none */

static int remparse_number(FAR const char **p, FAR const char *end,
                           int max)
{
  int value = 0;
  int n = 0;

  while (*p < end && remparse_digit((unsigned char)**p) && n < max)
    {
      value = value * 10 + (**p - '0');
      (*p)++;
      n++;
    }

  return n > 0 && (*p == end || !remparse_digit((unsigned char)**p)) ?
         value : -1;
}

/* A token's text, its trailing commas and the like cut */

static FAR const char *remparse_end(FAR const struct remparse_tok_s *t)
{
  FAR const char *end = t->p + t->len;

  while (end > t->p && strchr(",;:", *(end - 1)) != NULL)
    {
      end--;
    }

  return end;
}

/* A day of the month alone: 23, 23rd, 23rd, */

static int remparse_mday(FAR const struct remparse_s *c, int i)
{
  FAR const char *p;
  FAR const char *end;
  int day;

  if (i >= c->n || c->tok[i].used)
    {
      return -1;
    }

  p   = c->tok[i].p;
  end = remparse_end(&c->tok[i]);
  day = remparse_number(&p, end, 2);
  if (end - p == 2)
    {
      if (strchr("snrt", remparse_lower((unsigned char)p[0])) == NULL ||
          strchr("tdh", remparse_lower((unsigned char)p[1])) == NULL)
        {
          return -1;
        }

      p += 2;
    }

  return p == end && day >= 1 && day <= 31 ? day : -1;
}

/* A year alone: 2027 */

static int remparse_year(FAR const struct remparse_s *c, int i)
{
  FAR const char *p;
  FAR const char *end;
  int year;

  if (i >= c->n || c->tok[i].used)
    {
      return -1;
    }

  p    = c->tok[i].p;
  end  = remparse_end(&c->tok[i]);
  if (end > p && *(end - 1) == '.')
    {
      end--;
    }

  year = remparse_number(&p, end, 4);
  return p == end && end - c->tok[i].p == 4 && year >= 1970 ? year : -1;
}

/* A date without a year: the next to come, today included */

static uint32_t remparse_coming(FAR const struct remparse_s *c, int month,
                                int day)
{
  uint32_t date;
  int year = DATES_YEAR(c->now->today);
  int i;

  for (i = 0; i < 9; i++, year++)
    {
      date = dates_make(year, month, day);
      if (date != 0 && date >= c->now->today)
        {
          return date;
        }
    }

  return 0;
}

static uint32_t remparse_dated(FAR const struct remparse_s *c, int year,
                               int month, int day)
{
  if (year < 0)
    {
      return remparse_coming(c, month, day);
    }

  return dates_make(year < 100 ? 2000 + year : year, month, day);
}

/* A date in numbers: 23.9, 23.9., 23.09.2027, 23/9, 23/9/27, 2027-09-23 */

static uint32_t remparse_numeric(FAR const struct remparse_s *c, int i)
{
  FAR const char *p = c->tok[i].p;
  FAR const char *end = remparse_end(&c->tok[i]);
  FAR const char *start;
  char sep;
  int year = -1;
  int a;
  int b;

  a = remparse_number(&p, end, 4);
  if (a < 0 || p == end)
    {
      return 0;
    }

  sep = *p++;
  if (sep == '-' && p - c->tok[i].p == 5)
    {
      year = a;
      a = remparse_number(&p, end, 2);
      if (a < 0 || p == end || *p++ != '-')
        {
          return 0;
        }

      b = remparse_number(&p, end, 2);
      return p == end && b > 0 ? dates_make(year, a, b) : 0;
    }

  if ((sep != '.' && sep != '/') || p - c->tok[i].p > 3)
    {
      return 0;
    }

  b = remparse_number(&p, end, 2);
  if (b < 0)
    {
      return 0;
    }

  if (p < end && *p == sep)
    {
      p++;
      start = p;
      if (p < end)
        {
          year = remparse_number(&p, end, 4);
          if (year < 0 || (p - start != 2 && p - start != 4))
            {
              return 0;
            }
        }
    }

  if (p != end)
    {
      return 0;
    }

  if (sep == '/' && c->now->month_first)
    {
      return remparse_dated(c, year, a, b);
    }

  return remparse_dated(c, year, b, a);
}

static bool remparse_unit(FAR const struct remparse_s *c, int i)
{
  char fold[REMPARSE_FOLD];
  size_t k;

  if (!remparse_fold(c, i, fold))
    {
      return false;
    }

  for (k = 0; k < sizeof(g_units) / sizeof(g_units[0]); k++)
    {
      if (strcmp(fold, g_units[k]) == 0)
        {
          return true;
        }
    }

  return false;
}

/* The next weekday after today, 1 to 7 days on */

static uint32_t remparse_weekday(FAR const struct remparse_s *c, int wday)
{
  int32_t today = dates_days(c->now->today);
  int ahead = (wday - dates_wday(today) + 7) % 7;

  return dates_date(today + (ahead == 0 ? 7 : ahead));
}

/****************************************************************************
 * Name: remparse_date
 *
 * Description:
 *   A date at token i: how many tokens it takes, 0 for none.
 *
 ****************************************************************************/

static int remparse_date(FAR const struct remparse_s *c, int i,
                         FAR uint32_t *date)
{
  uint32_t found;
  int month;
  int year;
  int day;

  if (i >= c->n || c->tok[i].used)
    {
      return 0;
    }

  if (remparse_is(c, i, "today"))
    {
      *date = c->now->today;
      return 1;
    }

  if (remparse_is(c, i, "tomorrow"))
    {
      *date = dates_add(c->now->today, 1);
      return 1;
    }

  if (remparse_is(c, i, "next"))
    {
      if (remparse_is(c, i + 1, "week"))
        {
          *date = remparse_weekday(c, 1);
          return 2;
        }

      day = remparse_lookup(c, i + 1, g_weekdays,
                            sizeof(g_weekdays) / sizeof(g_weekdays[0]));
      if (day >= 0)
        {
          *date = remparse_weekday(c, day);
          return 2;
        }

      return 0;
    }

  day = remparse_lookup(c, i, g_weekdays,
                        sizeof(g_weekdays) / sizeof(g_weekdays[0]));
  if (day >= 0)
    {
      *date = remparse_weekday(c, day);
      return 1;
    }

  /* 23.9, but not 2.5 kg */

  found = remparse_numeric(c, i);
  if (found != 0)
    {
      if (remparse_unit(c, i + 1))
        {
          return 0;
        }

      *date = found;
      return 1;
    }

  /* 23 Sep [2027], Sep 23[,] [2027] */

  day   = remparse_mday(c, i);
  month = remparse_lookup(c, i + 1, g_months,
                          sizeof(g_months) / sizeof(g_months[0]));
  if (day < 0 || month < 0)
    {
      month = remparse_lookup(c, i, g_months,
                              sizeof(g_months) / sizeof(g_months[0]));
      day   = remparse_mday(c, i + 1);
    }

  if (day < 0 || month < 0)
    {
      return 0;
    }

  year  = remparse_year(c, i + 2);
  found = remparse_dated(c, year, month, day);
  if (found == 0)
    {
      return 0;
    }

  *date = found;
  return year < 0 ? 2 : 3;
}

/****************************************************************************
 * Name: remparse_time
 *
 * Description:
 *   A time at token i, in minutes past midnight: how many tokens it
 *   takes, 0 for none.
 *
 ****************************************************************************/

static int remparse_time(FAR const struct remparse_s *c, int i,
                         FAR int *minute)
{
  FAR const char *p;
  FAR const char *end;
  char half = '\0';
  char sep = '\0';
  int used = 1;
  int hour;
  int min = 0;

  if (i >= c->n || c->tok[i].used)
    {
      return 0;
    }

  p    = c->tok[i].p;
  end  = remparse_end(&c->tok[i]);
  hour = remparse_number(&p, end, 2);
  if (hour < 0)
    {
      return 0;
    }

  if (p < end && (*p == ':' || *p == '.'))
    {
      sep = *p++;
      if (end - p < 2 || !remparse_digit((unsigned char)p[0]) ||
          !remparse_digit((unsigned char)p[1]))
        {
          return 0;
        }

      min = (p[0] - '0') * 10 + (p[1] - '0');
      p  += 2;
    }

  /* am or pm, on it or the next word */

  if (end - p == 2 && remparse_lower((unsigned char)p[1]) == 'm' &&
      strchr("ap", remparse_lower((unsigned char)p[0])) != NULL)
    {
      half = (char)remparse_lower((unsigned char)p[0]);
      p   += 2;
    }
  else if (p == end && (remparse_is(c, i + 1, "am") ||
                        remparse_is(c, i + 1, "pm")))
    {
      half = (char)remparse_lower((unsigned char)c->tok[i + 1].p[0]);
      used = 2;
    }

  if (p != end || min > 59)
    {
      return 0;
    }

  if (half != '\0')
    {
      if (hour < 1 || hour > 12)
        {
          return 0;
        }

      *minute = ((hour % 12) + (half == 'p' ? 12 : 0)) * 60 + min;
      return used;
    }

  /* With no am or pm: 18:00 */

  if (sep != ':' || hour > 23)
    {
      return 0;
    }

  *minute = hour * 60 + min;
  return 1;
}

static bool remparse_bang(FAR const struct remparse_tok_s *t)
{
  size_t k;

  for (k = 0; k < t->len; k++)
    {
      if (t->p[k] != '!')
        {
          return false;
        }
    }

  return true;
}

static void remparse_use(FAR struct remparse_s *c, int i, int n)
{
  while (n-- > 0)
    {
      c->tok[i++].used = true;
    }
}

/* The words not read, one space between, cut to the title's bytes at a
 * whole character, and trailing commas and the like cut
 */

static void remparse_title(FAR const struct remparse_s *c, FAR char *title)
{
  size_t len = 0;
  size_t k;
  int i;

  for (i = 0; i < c->n; i++)
    {
      if (c->tok[i].used)
        {
          continue;
        }

      if (len > 0 && len < REMPARSE_TITLE)
        {
          title[len++] = ' ';
        }

      for (k = 0; k < c->tok[i].len && len < REMPARSE_TITLE; k++)
        {
          title[len++] = c->tok[i].p[k];
        }

      /* Cut inside a character: back to its start */

      if (k < c->tok[i].len)
        {
          while (len > 0 &&
                 ((unsigned char)c->tok[i].p[k] & 0xc0) == 0x80)
            {
              len--;
              k--;
            }

          break;
        }
    }

  while (len > 0 && strchr(" ,;:-", title[len - 1]) != NULL)
    {
      len--;
    }

  title[len] = '\0';
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int remparse(FAR const char *line, FAR const struct remparse_now_s *now,
             FAR pnut_reminder_t *r)
{
  struct remparse_s c;
  FAR const char *p = line != NULL ? line : "";
  uint32_t date = 0;
  int minute = -1;
  int read = 0;
  int at;
  int i;
  int k;

  memset(&c, 0, sizeof(c));
  c.now = now;

  /* The words, between spaces; past the last that fits, the rest */

  while (*p != '\0')
    {
      while (*p == ' ' || *p == '\t')
        {
          p++;
        }

      if (*p == '\0')
        {
          break;
        }

      c.tok[c.n].p = p;
      while (*p != '\0' &&
             (c.n == REMPARSE_TOKENS - 1 || (*p != ' ' && *p != '\t')))
        {
          p++;
        }

      c.tok[c.n].len = (size_t)(p - c.tok[c.n].p);
      while (c.tok[c.n].len > 0 &&
             (c.tok[c.n].p[c.tok[c.n].len - 1] == ' ' ||
              c.tok[c.n].p[c.tok[c.n].len - 1] == '\t'))
        {
          c.tok[c.n].len--;
        }

      c.n++;
    }

  for (i = 0; i < c.n; i++)
    {
      if (c.tok[i].used)
        {
          continue;
        }

      if (remparse_bang(&c.tok[i]))
        {
          read |= REMPARSE_PRIORITY;
          remparse_use(&c, i, 1);
          continue;
        }

      /* at, on or by go with the date or time after them */

      at = i;
      if (remparse_is(&c, i, "at") || remparse_is(&c, i, "on") ||
          remparse_is(&c, i, "by"))
        {
          at++;
        }

      if (!(read & REMPARSE_DATE) && (k = remparse_date(&c, at, &date)) > 0)
        {
          remparse_use(&c, i, at - i + k);
          read |= REMPARSE_DATE;
          continue;
        }

      if (!(read & REMPARSE_TIME) &&
          (k = remparse_time(&c, at, &minute)) > 0)
        {
          remparse_use(&c, i, at - i + k);
          read |= REMPARSE_TIME;
        }
    }

  /* A time with no date: today's, or tomorrow's once past */

  if ((read & REMPARSE_TIME) && !(read & REMPARSE_DATE))
    {
      date = minute > now->minute ? now->today : dates_add(now->today, 1);
    }

  remparse_title(&c, r->title);
  r->due_date     = date;
  r->has_due_time = (read & REMPARSE_TIME) != 0;
  r->due_time     = minute >= 0 ? (uint32_t)minute : 0;
  r->priority     = (read & REMPARSE_PRIORITY) ? REMSTORE_HIGH : 0;
  return r->title[0] == '\0' ? -ENODATA : read;
}

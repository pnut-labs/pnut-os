/****************************************************************************
 * pnut-os/src/lib/daynames.c
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

/* The days' and months' names (RFC 0017), moved here from the system UI's
 * describe.c for the apps: each in a context of its form, translated in
 * the library's own domain (pnut/daynames.h), so that a program reads them
 * whatever its own domain is.
 */

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <pnut/compiler.h>        /* First: the configuration, on NuttX */

#include <string.h>

#include <pnut/daynames.h>

#ifdef CONFIG_LIBC_LOCALE_GETTEXT
#  include <libintl.h>
#endif

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* A name kept in a table, in its context: "context\004text", gettext's
 * key; tools/i18n.py finds the marks
 */

#define NC_(c, s)  c "\004" s

/****************************************************************************
 * Private Data
 ****************************************************************************/

/* From Sunday, as struct tm's */

static FAR const char * const g_weekdays_short[7] =
{
  NC_("weekday-short", "Sun"), NC_("weekday-short", "Mon"),
  NC_("weekday-short", "Tue"), NC_("weekday-short", "Wed"),
  NC_("weekday-short", "Thu"), NC_("weekday-short", "Fri"),
  NC_("weekday-short", "Sat")
};

static FAR const char * const g_weekdays_long[7] =
{
  NC_("weekday-long", "Sunday"), NC_("weekday-long", "Monday"),
  NC_("weekday-long", "Tuesday"), NC_("weekday-long", "Wednesday"),
  NC_("weekday-long", "Thursday"), NC_("weekday-long", "Friday"),
  NC_("weekday-long", "Saturday")
};

/* Each its own context: English's initials repeat (T, S), others' may
 * not
 */

static FAR const char * const g_initials[7] =
{
  NC_("initial-sunday", "S"), NC_("initial-monday", "M"),
  NC_("initial-tuesday", "T"), NC_("initial-wednesday", "W"),
  NC_("initial-thursday", "T"), NC_("initial-friday", "F"),
  NC_("initial-saturday", "S")
};

static FAR const char * const g_months_short[12] =
{
  NC_("month-short", "Jan"), NC_("month-short", "Feb"),
  NC_("month-short", "Mar"), NC_("month-short", "Apr"),
  NC_("month-short", "May"), NC_("month-short", "Jun"),
  NC_("month-short", "Jul"), NC_("month-short", "Aug"),
  NC_("month-short", "Sep"), NC_("month-short", "Oct"),
  NC_("month-short", "Nov"), NC_("month-short", "Dec")
};

/* In full, on its own: a calendar's heading (Cat-Date, Cal-Month) */

static FAR const char * const g_months_long[12] =
{
  NC_("month-long", "January"), NC_("month-long", "February"),
  NC_("month-long", "March"), NC_("month-long", "April"),
  NC_("month-long", "May"), NC_("month-long", "June"),
  NC_("month-long", "July"), NC_("month-long", "August"),
  NC_("month-long", "September"), NC_("month-long", "October"),
  NC_("month-long", "November"), NC_("month-long", "December")
};

/* In full, inside a date: "Tuesday 6 October" (Clock-Ringing) */

static FAR const char * const g_months_in_date[12] =
{
  NC_("month-in-date", "January"), NC_("month-in-date", "February"),
  NC_("month-in-date", "March"), NC_("month-in-date", "April"),
  NC_("month-in-date", "May"), NC_("month-in-date", "June"),
  NC_("month-in-date", "July"), NC_("month-in-date", "August"),
  NC_("month-in-date", "September"), NC_("month-in-date", "October"),
  NC_("month-in-date", "November"), NC_("month-in-date", "December")
};

/****************************************************************************
 * Private Functions
 ****************************************************************************/

/* A key's translation, or its text, the English, where gettext gives the
 * key itself back
 */

static FAR const char *daynames_tr(FAR const char *key)
{
  FAR const char *text = strchr(key, '\004') + 1;
#ifdef CONFIG_LIBC_LOCALE_GETTEXT
  FAR const char *t = dgettext(PNUT_DAYNAMES_DOMAIN, key);

  return t == key ? text : t;
#else
  return text;
#endif
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

FAR const char *pnut_weekday_name(int wday, int form)
{
  wday = wday >= 0 && wday < 7 ? wday : 0;
  switch (form)
    {
      case PNUT_DAYNAME_FULL:
      case PNUT_DAYNAME_IN_DATE:
        return daynames_tr(g_weekdays_long[wday]);

      case PNUT_DAYNAME_INITIAL:
        return daynames_tr(g_initials[wday]);

      default:
        return daynames_tr(g_weekdays_short[wday]);
    }
}

FAR const char *pnut_month_name(int mon, int form)
{
  mon = mon >= 0 && mon < 12 ? mon : 0;
  switch (form)
    {
      case PNUT_DAYNAME_FULL:
        return daynames_tr(g_months_long[mon]);

      case PNUT_DAYNAME_IN_DATE:
        return daynames_tr(g_months_in_date[mon]);

      default:
        return daynames_tr(g_months_short[mon]);
    }
}

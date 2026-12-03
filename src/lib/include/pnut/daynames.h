/****************************************************************************
 * pnut-os/src/lib/include/pnut/daynames.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_LIB_PNUT_DAYNAMES_H
#define __PNUT_OS_LIB_PNUT_DAYNAMES_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* The days' and months' names in the owner's language (RFC 0017), for the
 * system UI and the apps alike ("Tue 22 Sep" in Calendar, Reminders,
 * Clock): translated in the library's own catalogue, this domain, which
 * every language pack holds (po/pnut), whatever domain the program's own
 * text is in.  English without a pack, or without gettext.
 */

#define PNUT_DAYNAMES_DOMAIN  "pnut"

/****************************************************************************
 * Public Types
 ****************************************************************************/

/* How a name is written:
 *
 *   SHORT    "Tue", "Sep": in a line ("Tue 22 Sep")
 *   FULL     "Tuesday", "September": on its own (a heading, a row)
 *   INITIAL  "T": a weekday's, over a month's grid (Cat-Date); a month's
 *            is its SHORT
 *   IN_DATE  "September" in "6 September": a month's inside a date, as
 *            some languages decline it (Polish "września"); a weekday's
 *            is its FULL
 */

enum pnut_dayname_e
{
  PNUT_DAYNAME_SHORT = 0,
  PNUT_DAYNAME_FULL,
  PNUT_DAYNAME_INITIAL,
  PNUT_DAYNAME_IN_DATE
};

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

#ifdef __cplusplus
extern "C"
{
#endif

/****************************************************************************
 * Name: pnut_weekday_name, pnut_month_name
 *
 * Description:
 *   A weekday's name, wday 0 Sunday to 6 Saturday, and a month's, mon 0
 *   January to 11 December, as struct tm counts them, written as form
 *   says (enum pnut_dayname_e); one out of range is Sunday's or
 *   January's.  The text is the catalogue's or the English, never freed.
 *
 ****************************************************************************/

FAR const char *pnut_weekday_name(int wday, int form);
FAR const char *pnut_month_name(int mon, int form);

#ifdef __cplusplus
}
#endif

#endif /* __PNUT_OS_LIB_PNUT_DAYNAMES_H */

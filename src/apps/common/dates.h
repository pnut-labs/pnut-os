/****************************************************************************
 * pnut-os/src/apps/common/dates.h
 *
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 Mateusz Pianka
 *
 ****************************************************************************/

#ifndef __PNUT_OS_APPS_COMMON_DATES_H
#define __PNUT_OS_APPS_COMMON_DATES_H

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>

#include <pnut/compiler.h>

/****************************************************************************
 * Pre-processor Definitions
 ****************************************************************************/

/* Dates of the Gregorian calendar, for the apps: a date as the apps'
 * records keep it, YYYYMMDD (20260922), years 1 to 9999; or as days since
 * 1970-01-01, for arithmetic.
 */

#define DATES_YEAR(d)   ((int)((d) / 10000))
#define DATES_MONTH(d)  ((int)((d) / 100 % 100))
#define DATES_DAY(d)    ((int)((d) % 100))

/****************************************************************************
 * Public Function Prototypes
 ****************************************************************************/

/****************************************************************************
 * Name: dates_make, dates_valid
 *
 * Description:
 *   A date from its year, month (1-12) and day, or 0 for none such
 *   (31 Sep); whether a date is one.
 *
 ****************************************************************************/

uint32_t dates_make(int year, int month, int day);
bool dates_valid(uint32_t date);

/****************************************************************************
 * Name: dates_days, dates_date
 *
 * Description:
 *   A valid date's days since 1970-01-01; and the date of such a day
 *   (0 out of years 1 to 9999).
 *
 ****************************************************************************/

int32_t dates_days(uint32_t date);
uint32_t dates_date(int32_t days);

/****************************************************************************
 * Name: dates_wday, dates_mdays, dates_add
 *
 * Description:
 *   A day's weekday, 0 Sunday to 6 Saturday, as struct tm's; the days in
 *   a month; a date n days later (or earlier).
 *
 ****************************************************************************/

int dates_wday(int32_t days);
int dates_mdays(int year, int month);
uint32_t dates_add(uint32_t date, int32_t n);

#endif /* __PNUT_OS_APPS_COMMON_DATES_H */
